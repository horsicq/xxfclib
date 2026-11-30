#include "../../xx_archive_reader_common.h"
#include "../../xx_archive_unpack_helpers.h"
#include "../../xx_archive_reader_templates.h"
#include "../../xx_archive_record_helpers.h"
#include "../../xx_archive_names.h"
#include "../../xx_archive_name_policy.h"
#include "../../xx_format_io_helpers.h"
/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Visioneer / ScanSoft PaperPort desktop files ("~DESKTOP.nnn", ".max").
 * Ported from XArchive's documents/xpaperport.cpp and cross-checked against
 * the reference reader's PaperPort handler (class jlb, VMT 006c20c8).
 *
 *   file header, 200 bytes at offset 0:
 *     0x00   3  char[3]  "ViG"
 *     0x03   1  u8       variant letter, 'C' 'D' 'E' or 'F'
 *     0x05   1  u8       0x1a
 *     0xa4   4  i32 LE   offset of the root object
 *
 *   every object is a 32-byte chunk header plus its payload:
 *     +0x00  2  char[2]  "VZ"
 *     +0x02  4  i32 LE   payload size, counted past this header
 *     +0x1a  2  u16 LE   chunk type: 0x8000 root, 0x4000 item, 0x1000 image
 *
 *   the root payload opens with 22 bytes whose u16 at +0 and u16 at +10 are
 *   both the page count, then one 12-byte entry per page whose i32 at +4
 *   points at that page's item object.  An item payload is 62 bytes whose
 *   i32 at +34 points at the page's image object.
 *
 * Recognition walks that whole tree: "ViG" plus the variant letter plus the
 * 0x1a, then the root chunk's type, then the duplicated page count (the two
 * copies must agree -- that is what makes a six-byte signature safe), then
 * for every page the item chunk's type and the image chunk's type.  A file
 * that reaches the end of that walk is a PaperPort desktop.
 *
 * Each page becomes one member: the raw image object payload, named
 * "<page>.ppobj".
 *
 * RENDERING IS NOT IMPLEMENTED.  A PaperPort image object is a tiled raster
 * whose 1-bpp tiles use a CCITT-style run-length codec and whose 8/24-bpp
 * tiles are JPEG; the reference implementation turns that into a BMP.  This
 * reader stops at the container and hands out the object bytes verbatim,
 * which is exactly what the file holds and is lossless; it does not claim to
 * produce a page image.
 *
 * All 4 corpus samples in F:\ARC\ARC\PAPERPORT parse.
 */

#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/formats/document/paperport/xx_paperport.h"
#include "../../common/xx_format_options.h"

#include "xxfclib/algo/store/xx_store.h"
#include "xxfclib/io/xx_io.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/strings/xx_string.h"

#include <stdio.h>
#include "xxfclib/data/xx_data.h"

#ifdef PAPERPORT
#define XX_PAPERPORT_FILE_TYPE XX_FILE_TYPE_PAPERPORT
#else
#define XX_PAPERPORT_FILE_TYPE XX_FILE_TYPE_UNKNOWN
#endif

#define XX_PAPERPORT_METHOD_STORE 0U
#define XX_PAPERPORT_FILE_HEADER_SIZE 200
#define XX_PAPERPORT_ROOT_POINTER_OFFSET 164
#define XX_PAPERPORT_CHUNK_HEADER_SIZE 32
#define XX_PAPERPORT_ROOT_PREFIX_SIZE 22
#define XX_PAPERPORT_ROOT_ENTRY_SIZE 12
#define XX_PAPERPORT_ITEM_RECORD_SIZE 62
#define XX_PAPERPORT_OBJECT_HEADER_SIZE 0x88
#define XX_PAPERPORT_CHUNK_ROOT 0x8000U
#define XX_PAPERPORT_CHUNK_ITEM 0x4000U
#define XX_PAPERPORT_CHUNK_IMAGE 0x1000U
/* The root payload must be bigger than 0x35 for the count block to fit. */
#define XX_PAPERPORT_MIN_ROOT_PAYLOAD 0x36
/* The page count is a u16, so it is its own ceiling. */
#define XX_PAPERPORT_MAX_PAGES 0xffffU

typedef struct xx_paperport_member_s {
    char *name;
    int64_t header_offset;
    int64_t header_size;
    int64_t data_offset;
    int64_t packed_size;
    uint64_t unpacked_size;
    uint32_t crc32;
    uint32_t method;
    bool has_crc;
    bool is_folder;
} xx_paperport_member;

typedef struct xx_paperport_stream_s {
    xx_paperport_member *items;
    size_t count;
    size_t capacity;
    size_t index;
    int64_t archive_size;
} xx_paperport_stream;

static void xx_paperport_vtable_destroy(Abstractformat *self);

/* ------------------------------------------------------------- helpers -- */

static bool xx_paperport_read_at(Abstractformat *self, int64_t offset, uint8_t *buffer, size_t size)
{
    return self && xx_format_read_exact_abs(self->device, offset, buffer, size, SIZE_MAX);
}

/* Refuse anything that would escape the extraction directory. */
static bool xx_paperport_path_safe(const char *path)
{
    return xx_archive_name_policy_ok(path, XX_NAME_LEGACY_SLASH_COMPONENTS);
}

/* Build a filesystem-safe name from raw 8-bit bytes.  Backslashes become
 * path separators, everything a filesystem would object to becomes '_'. */
static XXFC_MAYBE_UNUSED char *xx_paperport_make_name(const uint8_t *raw, size_t size, bool keep_path)
{
    return xx_archive_ascii_member_name(raw, size, keep_path);
}

static void xx_paperport_stream_free(void *pointer)
{
    XX_ARCHIVE_STREAM_FREE_BODY(xx_paperport_stream)
}

/* Grow the member vector one entry at a time.  The caller has already bounded
 * the member count against the real file size, so this cannot be driven to an
 * unbounded allocation by a small header. */
static bool xx_paperport_add(xx_paperport_stream *stream, const xx_paperport_member *member)
{
    if (!stream || !member) return false;
    if (stream->count == stream->capacity) {
        size_t wanted = stream->capacity ? stream->capacity * 2U : 16U;
        xx_paperport_member *grown;
        if (wanted > SIZE_MAX / sizeof(*grown)) return false;
        grown = (xx_paperport_member *)xx_mem_realloc(stream->items, wanted * sizeof(*grown));
        if (!grown) return false;
        stream->items = grown;
        stream->capacity = wanted;
    }
    stream->items[stream->count++] = *member;
    return true;
}

/* Read one "VZ" chunk header and report its payload size and type.  Every
 * read is bounded against the real file before it happens. */
static bool xx_paperport_chunk(Abstractformat *self, int64_t span, int64_t offset, int64_t *size, uint32_t *type)
{
    uint8_t head[XX_PAPERPORT_CHUNK_HEADER_SIZE];
    int64_t payload;

    if (offset < 0 || offset > span || span - offset < XX_PAPERPORT_CHUNK_HEADER_SIZE) {
        return false;
    }
    if (!xx_paperport_read_at(self, self->base_address + offset, head, sizeof(head))) {
        return false;
    }
    if (head[0] != 'V' || head[1] != 'Z') return false;
    payload = (int64_t)(int32_t)xx_data_get_u32(head + 2, 4, 0, false);
    if (payload < XX_PAPERPORT_CHUNK_HEADER_SIZE) return false;
    *size = payload;
    *type = xx_data_get_u16(head + 26, 2, 0, false);
    return true;
}

/* Pages are anonymous; they are filed under their one-based page number. */
static char *xx_paperport_page_name(uint32_t page)
{
    char text[32];
    size_t length = 0U;
    uint32_t scale = 1U;
    const char *suffix = ".ppobj";
    size_t at = 0U;

    while (page / scale >= 10U && scale <= 100000000U) scale *= 10U;
    for (; scale != 0U; scale /= 10U) {
        text[length++] = (char)('0' + ((page / scale) % 10U));
    }
    while (suffix[at]) text[length++] = suffix[at++];
    text[length] = 0;
    return xx_str_dup(text);
}

/* --------------------------------------------------------------- parse -- */

static xx_paperport_stream *xx_paperport_parse(Abstractformat *self, xx_pd_struct *pd)
{
    xx_paperport_stream *stream = NULL;
    uint8_t head[XX_PAPERPORT_FILE_HEADER_SIZE];
    uint8_t prefix[XX_PAPERPORT_ROOT_PREFIX_SIZE];
    uint8_t entry[XX_PAPERPORT_ROOT_ENTRY_SIZE];
    uint8_t item[XX_PAPERPORT_ITEM_RECORD_SIZE];
    int64_t total;
    int64_t span;
    int64_t root_offset;
    int64_t root_size = 0;
    int64_t root_base;
    int64_t cursor;
    uint32_t root_type = 0U;
    uint32_t count;
    uint32_t index;

    if (!self || !self->device || self->base_address < 0) return NULL;
    if (pd && xx_pd_is_stopped(pd)) return NULL;
    total = xx_io_total_size(self->device);
    if (total < self->base_address) return NULL;
    span = total - self->base_address;
    if (span < XX_PAPERPORT_FILE_HEADER_SIZE + XX_PAPERPORT_CHUNK_HEADER_SIZE) {
        return NULL;
    }
    if (!xx_paperport_read_at(self, self->base_address, head, sizeof(head))) {
        return NULL;
    }
    if (head[0] != 'V' || head[1] != 'i' || head[2] != 'G' || (head[3] != 'C' && head[3] != 'D' && head[3] != 'E' && head[3] != 'F') || head[5] != 0x1aU) {
        return NULL;
    }

    root_offset = (int64_t)(int32_t)xx_data_get_u32(head + XX_PAPERPORT_ROOT_POINTER_OFFSET, 4, 0, false);
    if (!xx_paperport_chunk(self, span, root_offset, &root_size, &root_type) || root_type != XX_PAPERPORT_CHUNK_ROOT || root_size < XX_PAPERPORT_MIN_ROOT_PAYLOAD) {
        return NULL;
    }
    root_base = root_offset + XX_PAPERPORT_CHUNK_HEADER_SIZE;
    if (root_base > span || span - root_base < XX_PAPERPORT_ROOT_PREFIX_SIZE) {
        return NULL;
    }
    if (!xx_paperport_read_at(self, self->base_address + root_base, prefix, sizeof(prefix))) {
        return NULL;
    }
    /* The page count is stored twice; the two copies must agree.  That is
     * what makes a six-byte signature safe to detect on. */
    count = xx_data_get_u16(prefix, 2, 0, false);
    if (count < 1U || count > XX_PAPERPORT_MAX_PAGES || xx_data_get_u16(prefix + 10, 2, 0, false) != count) {
        return NULL;
    }

    stream = (xx_paperport_stream *)xx_mem_alloc(sizeof(*stream));
    if (!stream) return NULL;
    xx_mem_zero(stream, sizeof(*stream));

    cursor = root_base + XX_PAPERPORT_ROOT_PREFIX_SIZE;
    for (index = 0U; index < count; ++index) {
        xx_paperport_member member;
        int64_t item_offset;
        int64_t item_size = 0;
        int64_t item_base;
        int64_t image_offset;
        int64_t image_size = 0;
        int64_t object_offset;
        uint32_t item_type = 0U;
        uint32_t image_type = 0U;

        if (pd && xx_pd_is_stopped(pd)) goto fail;
        if (cursor > span || span - cursor < XX_PAPERPORT_ROOT_ENTRY_SIZE) {
            goto fail;
        }
        if (!xx_paperport_read_at(self, self->base_address + cursor, entry, sizeof(entry))) {
            goto fail;
        }
        cursor += XX_PAPERPORT_ROOT_ENTRY_SIZE;

        item_offset = (int64_t)(int32_t)xx_data_get_u32(entry + 4, 4, 0, false);
        if (!xx_paperport_chunk(self, span, item_offset, &item_size, &item_type) || item_type != XX_PAPERPORT_CHUNK_ITEM) {
            goto fail;
        }
        item_base = item_offset + XX_PAPERPORT_CHUNK_HEADER_SIZE;
        if (item_base > span || span - item_base < XX_PAPERPORT_ITEM_RECORD_SIZE) {
            goto fail;
        }
        if (!xx_paperport_read_at(self, self->base_address + item_base, item, sizeof(item))) {
            goto fail;
        }

        image_offset = (int64_t)(int32_t)xx_data_get_u32(item + 34, 4, 0, false);
        if (!xx_paperport_chunk(self, span, image_offset, &image_size, &image_type) || image_type != XX_PAPERPORT_CHUNK_IMAGE ||
            image_size < XX_PAPERPORT_OBJECT_HEADER_SIZE) {
            goto fail;
        }
        object_offset = image_offset + XX_PAPERPORT_CHUNK_HEADER_SIZE;
        /* The object payload is bounded against the real file before it is
         * recorded. */
        if (object_offset > span || image_size > span - object_offset) {
            goto fail;
        }

        xx_mem_zero(&member, sizeof(member));
        member.name = xx_paperport_page_name(index + 1U);
        if (!member.name) goto fail;
        member.header_offset = self->base_address + image_offset;
        member.header_size = XX_PAPERPORT_CHUNK_HEADER_SIZE;
        member.data_offset = self->base_address + object_offset;
        member.packed_size = image_size;
        member.unpacked_size = (uint64_t)image_size;
        member.method = XX_PAPERPORT_METHOD_STORE;
        if (!xx_paperport_add(stream, &member)) {
            xx_str_free(member.name);
            goto fail;
        }
    }

    if (stream->count == 0U) goto fail;
    stream->archive_size = span;
    return stream;

fail:
    xx_paperport_stream_free(stream);
    return NULL;
}

/* Members are stored verbatim, so "decoding" is a bounded read; the length
 * comes from offsets parse already proved lie inside the file. */
static bool xx_paperport_decode(Abstractformat *self, const xx_paperport_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd)
{
    {
        uint8_t *output;

        *out = NULL;
        *out_size = 0U;
        if (!self || !member || member->packed_size < 0) return false;
        if (pd && xx_pd_is_stopped(pd)) return false;
        if (member->packed_size == 0) return true;
        if ((uint64_t)member->packed_size > (uint64_t)SIZE_MAX) return false;
        output = (uint8_t *)xx_mem_alloc((size_t)member->packed_size);
        if (!output) return false;
        if (!xx_paperport_read_at(self, member->data_offset, output, (size_t)member->packed_size)) {
            {
                xx_mem_free(output);
                return false;
            }
        }
        *out = output;
        *out_size = (size_t)member->packed_size;
        return true;
    }
}

/* ---------------------------------------------------------- lifecycle --- */

void xx_paperport_init(xx_paperport *archive, xx_io_device *device, int64_t base_address)
XX_ARCHIVE_INIT_BODY(archive, device, base_address, XX_ENDIAN_LITTLE, XX_PAPERPORT_FILE_TYPE,
    "application/x-paperport", "max", xx_paperport, archive->format.destroy = xx_paperport_vtable_destroy;)

xx_paperport *xx_paperport_create(xx_io_device *device, int64_t base_address)
{
    xx_paperport *archive = (xx_paperport *)xx_mem_alloc(sizeof(*archive));

    if (!archive) return NULL;
    xx_paperport_init(archive, device, base_address);
    return archive;
}

void xx_paperport_destroy(xx_paperport *archive)
XX_ARCHIVE_DESTROY_BODY(archive)

void xx_paperport_free(xx_paperport *archive)
{
    if (!archive) return;
    xx_paperport_destroy(archive);
    xx_mem_free(archive);
}

static void xx_paperport_vtable_destroy(Abstractformat *self)
{
    xx_paperport_destroy((xx_paperport *)self);
}

/* -------------------------------------------------------------- format -- */

bool xx_paperport_check_is_valid(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_VALID_BODY(xx_paperport_stream, xx_paperport_parse, xx_paperport_stream_free)
}

bool xx_paperport_handle_base_info(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_HANDLE_BASE_BODY(xx_paperport, xx_paperport_stream, xx_paperport_parse, xx_paperport_stream_free)
}

int64_t xx_paperport_get_format_size(Abstractformat *self, xx_pd_struct *pd)
{
    return xx_archive_size_cached(self, pd, 0, true);
}

uint64_t xx_paperport_get_number_of_archive_records(Abstractformat *self, xx_pd_struct *pd)
{
    if (!self || (!self->base_info_handled && !xx_format_handle_base_info(self, pd))) {
        return 0U;
    }
    return self->is_valid ? ((xx_paperport *)self)->number_of_records : 0U;
}

/* ------------------------------------------------------------- records -- */

static bool xx_paperport_set_record(xx_archive_record *record, const xx_paperport_member *member)
{
    const xx_archive_record_fields fields = {
        member->name,
        member->header_offset, member->header_size, member->data_offset,
        member->packed_size,
        member->unpacked_size,
        member->method,
        0U, member->crc32, member->is_folder, member->has_crc
    };
    return xx_archive_record_from_fields(record, &fields, XX_RECORD_CRC);
}

xx_archive_record_state *xx_paperport_create_archive_records_reading(Abstractformat *self, const xx_list_s *options, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_CREATE_BODY(xx_paperport_stream, xx_paperport_parse, xx_paperport_stream_free, xx_paperport_set_record)
}

const xx_archive_record *xx_paperport_get_current_archive_record(Abstractformat *self, xx_archive_record_state *state)
{
    return self && state && state->format == self && state->has_record ? &state->current_record : NULL;
}

bool xx_paperport_archive_record_move_to_next(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_NEXT_BODY(xx_paperport_stream, xx_paperport_set_record)
}

XX_ARCHIVE_DEFINE_DECODED_UNPACK_ADAPTERS(xx_paperport_unpack_current_archive_record_b14, xx_paperport_stream, xx_paperport_member, xx_paperport_decode, xx_paperport_path_safe)
bool xx_paperport_unpack_current_archive_record(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    return xx_archive_unpack_decoded_legacy(self, state, &xx_paperport_unpack_current_archive_record_b14_ops, pd);
}

void xx_paperport_free_archive_records_reading(Abstractformat *self, xx_archive_record_state *state)
{
    (void)self;
    xx_archive_record_state_free(state);
}
