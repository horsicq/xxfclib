/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Teacy archives (".DAT").  Ported from XArchive's
 * games/xteacyarchive.cpp and cross-checked against the reference reader's Teacy handler
 * (class xbb, VMT 0060f3c8).
 *
 *   header, 2 bytes at offset 0:
 *     0x00   2  u16 LE   member count
 *
 *   directory, 24 bytes per member, starting at 2:
 *     +0x00  3  bytes    always zero
 *     +0x03 13  char[13] name, NUL terminated inside the field
 *     +0x10  4  u32 LE   payload size
 *     +0x14  4  u32 LE   absolute payload offset
 *
 *   payloads are stored; the container compresses nothing.
 *
 * The format is headerless -- there is nothing to scan for -- so recognition
 * is structural and has three parts: the three leading zero bytes of EVERY
 * directory record stand in for a magic, the first payload must begin exactly
 * where the directory ends, and the second must begin exactly where the first
 * ends.  Those are the reference detector's invariants.  Beyond them the
 * payloads are not required to be ordered, because the directory is free to
 * point anywhere inside the file.
 *
 * Every declared extent is bounded against the real file size before it is
 * recorded, and the directory itself is bounded before it is allocated.
 *
 * All 5 corpus samples in F:\ARC\ARC\TEACY parse, for 785 members.
 */

#include "../../xx_archive_reader_common.h"
#include "../../xx_archive_unpack_helpers.h"
#include "../../xx_archive_reader_templates.h"
#include "../../xx_archive_record_helpers.h"
#include "../../xx_archive_names.h"
#include "../../xx_archive_name_policy.h"
#include "../../xx_archive_unique_names.h"
#include "../../xx_format_io_helpers.h"
#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/formats/game/teacy/xx_teacy.h"
#include "../../common/xx_format_options.h"

#include "xxfclib/algo/store/xx_store.h"
#include "xxfclib/io/xx_io.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/strings/xx_string.h"

#include <stdio.h>
#include "xxfclib/data/xx_data.h"

#ifdef TEACY
#define XX_TEACY_FILE_TYPE XX_FILE_TYPE_TEACY
#else
#define XX_TEACY_FILE_TYPE XX_FILE_TYPE_UNKNOWN
#endif

#define XX_TEACY_METHOD_STORE 0U
#define XX_TEACY_HEADER_SIZE 2
#define XX_TEACY_ENTRY_SIZE 0x18
#define XX_TEACY_NAME_OFFSET 3
#define XX_TEACY_NAME_SIZE 13
/* The 16-bit count is its own ceiling; the directory-fits-in-the-file check
 * is what actually bounds the allocation. */
#define XX_TEACY_MAX_MEMBERS 0xffffU

typedef struct xx_teacy_member_s {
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
} xx_teacy_member;

typedef struct xx_teacy_stream_s {
    xx_teacy_member *items;
    size_t count;
    size_t capacity;
    size_t index;
    int64_t archive_size;
} xx_teacy_stream;

static void xx_teacy_vtable_destroy(Abstractformat *self);

/* ------------------------------------------------------------- helpers -- */

static bool xx_teacy_read_at(Abstractformat *self, int64_t offset, uint8_t *buffer, size_t size)
{
    return self && xx_format_read_exact_abs(self->device, offset, buffer, size, SIZE_MAX);
}

/* Refuse anything that would escape the extraction directory. */
static bool xx_teacy_path_safe(const char *path)
{
    return xx_archive_name_policy_ok(path, XX_NAME_LEGACY_SLASH_COMPONENTS);
}

/* Build a filesystem-safe name from raw 8-bit bytes.  Backslashes become
 * path separators, everything a filesystem would object to becomes '_'. */
static char *xx_teacy_make_name(const uint8_t *raw, size_t size, bool keep_path)
{
    return xx_archive_ascii_member_name(raw, size, keep_path);
}

static void xx_teacy_stream_free(void *pointer)
{
    XX_ARCHIVE_STREAM_FREE_BODY(xx_teacy_stream)
}

/* Grow the member vector one entry at a time.  The caller has already bounded
 * the member count against the real file size, so this cannot be driven to an
 * unbounded allocation by a small header. */
static bool xx_teacy_add(xx_teacy_stream *stream, const xx_teacy_member *member)
{
    if (!stream || !member) return false;
    if (stream->count == stream->capacity) {
        size_t wanted = stream->capacity ? stream->capacity * 2U : 16U;
        xx_teacy_member *grown;
        if (wanted > SIZE_MAX / sizeof(*grown)) return false;
        grown = (xx_teacy_member *)xx_mem_realloc(stream->items, wanted * sizeof(*grown));
        if (!grown) return false;
        stream->items = grown;
        stream->capacity = wanted;
    }
    stream->items[stream->count++] = *member;
    return true;
}

/* A record whose name field is empty still has to extract somewhere, so it is
 * filed under its directory index the way the reference implementation does
 * it. */
static char *xx_teacy_fallback_name(uint32_t index)
{
    char text[32];
    size_t length = 0U;
    uint32_t scale = 1U;
    const char *prefix = "teacy";

    while (prefix[length]) {
        text[length] = prefix[length];
        ++length;
    }
    while (index / scale >= 10U && scale <= 100000000U) scale *= 10U;
    for (; scale != 0U; scale /= 10U) {
        text[length++] = (char)('0' + ((index / scale) % 10U));
    }
    text[length] = 0;
    return xx_str_dup(text);
}

/* --------------------------------------------------------------- parse -- */

static xx_teacy_stream *xx_teacy_parse(Abstractformat *self, xx_pd_struct *pd)
{
    xx_teacy_stream *stream = NULL;
    uint8_t head[XX_TEACY_HEADER_SIZE];
    uint8_t *table = NULL;
    int64_t total;
    int64_t span;
    int64_t directory_size;
    int64_t directory_end;
    int64_t archive_end;
    uint32_t count;
    uint32_t index;

    if (!self || !self->device || self->base_address < 0) return NULL;
    if (pd && xx_pd_is_stopped(pd)) return NULL;
    total = xx_io_total_size(self->device);
    if (total < self->base_address) return NULL;
    span = total - self->base_address;
    if (span < XX_TEACY_HEADER_SIZE + 2 * XX_TEACY_ENTRY_SIZE) return NULL;
    if (!xx_teacy_read_at(self, self->base_address, head, sizeof(head))) {
        return NULL;
    }

    /* Two members are what the identifying arithmetic below needs. */
    count = xx_data_get_u16(head, 2, 0, false);
    if (count < 2U || count > XX_TEACY_MAX_MEMBERS) return NULL;
    /* Bound the directory against the real file before allocating it. */
    directory_size = (int64_t)count * XX_TEACY_ENTRY_SIZE;
    if (directory_size > span - XX_TEACY_HEADER_SIZE) return NULL;
    directory_end = XX_TEACY_HEADER_SIZE + directory_size;

    table = (uint8_t *)xx_mem_alloc((size_t)directory_size);
    if (!table) return NULL;
    if (!xx_teacy_read_at(self, self->base_address + XX_TEACY_HEADER_SIZE, table, (size_t)directory_size)) {
        goto fail;
    }

    stream = (xx_teacy_stream *)xx_mem_alloc(sizeof(*stream));
    if (!stream) goto fail;
    xx_mem_zero(stream, sizeof(*stream));
    archive_end = directory_end;

    for (index = 0U; index < count; ++index) {
        const uint8_t *entry = table + (size_t)index * XX_TEACY_ENTRY_SIZE;
        int64_t size = (int64_t)(int32_t)xx_data_get_u32(entry + 0x10, 4, 0, false);
        int64_t offset = (int64_t)(int32_t)xx_data_get_u32(entry + 0x14, 4, 0, false);
        const uint8_t *raw = entry + XX_TEACY_NAME_OFFSET;
        size_t name_size = 0U;
        xx_teacy_member member;

        if (pd && xx_pd_is_stopped(pd)) goto fail;
        /* The three leading zero bytes are the only fixed content the format
         * has; they stand in for a magic on every record, not just the
         * first. */
        if (entry[0] != 0x00U || entry[1] != 0x00U || entry[2] != 0x00U) {
            goto fail;
        }
        /* Bound the payload against the real file before it is recorded. */
        if (size < 0 || offset < XX_TEACY_NAME_OFFSET || offset > span || size > span - offset) {
            goto fail;
        }
        while (name_size < XX_TEACY_NAME_SIZE && raw[name_size] != 0x00U) {
            ++name_size;
        }

        xx_mem_zero(&member, sizeof(member));
        member.name = name_size != 0U ? xx_teacy_make_name(raw, name_size, false) : xx_teacy_fallback_name(index);
        if (!member.name) goto fail;
        member.header_offset = self->base_address + XX_TEACY_HEADER_SIZE + (int64_t)index * XX_TEACY_ENTRY_SIZE;
        member.header_size = XX_TEACY_ENTRY_SIZE;
        member.data_offset = self->base_address + offset;
        member.packed_size = size;
        member.unpacked_size = (uint64_t)size;
        member.method = XX_TEACY_METHOD_STORE;
        if (!xx_teacy_add(stream, &member)) {
            xx_str_free(member.name);
            goto fail;
        }
        if (offset + size > archive_end) archive_end = offset + size;
    }

    /* The reference detector's structural invariants: the payload area opens
     * right behind the directory and the first two members are consecutive.
     * Without them a two-byte count and a field of zeroes would be far too
     * weak a test for a format that has no magic at all. */
    if ((int64_t)(stream->items[0].data_offset - self->base_address) != directory_end ||
        stream->items[1].data_offset != stream->items[0].data_offset + stream->items[0].packed_size) {
        goto fail;
    }
    /* The directory does not keep names apart: one name can be recorded
     * twice.  The later record becomes "NAME_2.EXT" instead of replacing the
     * earlier one in the output folder. */
    if (!xx_archive_unique_names(stream->items, stream->count, sizeof(stream->items[0]), offsetof(xx_teacy_member, name))) goto fail;

    xx_mem_free(table);
    stream->archive_size = archive_end < span ? archive_end : span;
    return stream;

fail:
    if (table) xx_mem_free(table);
    xx_teacy_stream_free(stream);
    return NULL;
}

/* Members are stored verbatim, so "decoding" is a bounded read; the length
 * comes from offsets parse already proved lie inside the file. */
static bool xx_teacy_decode(Abstractformat *self, const xx_teacy_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd)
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
        if (!xx_teacy_read_at(self, member->data_offset, output, (size_t)member->packed_size)) {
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

void xx_teacy_init(xx_teacy *archive, xx_io_device *device, int64_t base_address)
XX_ARCHIVE_INIT_BODY(archive, device, base_address, XX_ENDIAN_LITTLE, XX_TEACY_FILE_TYPE,
    "application/x-teacy", "dat", xx_teacy, archive->format.destroy = xx_teacy_vtable_destroy;)

xx_teacy *xx_teacy_create(xx_io_device *device, int64_t base_address)
XX_ARCHIVE_CREATE_EARLY_BODY(xx_teacy, archive, xx_teacy_init, device, base_address)

void xx_teacy_destroy(xx_teacy *archive)
XX_ARCHIVE_DESTROY_BODY(archive)

void xx_teacy_free(xx_teacy *archive)
{
    if (!archive) return;
    xx_teacy_destroy(archive);
    xx_mem_free(archive);
}

static void xx_teacy_vtable_destroy(Abstractformat *self)
{
    xx_teacy_destroy((xx_teacy *)self);
}

/* -------------------------------------------------------------- format -- */

bool xx_teacy_check_is_valid(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_VALID_BODY(xx_teacy_stream, xx_teacy_parse, xx_teacy_stream_free)
}

bool xx_teacy_handle_base_info(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_HANDLE_BASE_BODY(xx_teacy, xx_teacy_stream, xx_teacy_parse, xx_teacy_stream_free)
}

int64_t xx_teacy_get_format_size(Abstractformat *self, xx_pd_struct *pd)
{
    return xx_archive_size_cached(self, pd, 0, true);
}

uint64_t xx_teacy_get_number_of_archive_records(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_COUNT_CACHED_BODY(self, pd, ((xx_teacy *)self)->number_of_records, true)
}

/* ------------------------------------------------------------- records -- */

static bool xx_teacy_set_record(xx_archive_record *record, const xx_teacy_member *member)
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

xx_archive_record_state *xx_teacy_create_archive_records_reading(Abstractformat *self, const xx_list_s *options, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_CREATE_BODY(xx_teacy_stream, xx_teacy_parse, xx_teacy_stream_free, xx_teacy_set_record)
}

const xx_archive_record *xx_teacy_get_current_archive_record(Abstractformat *self, xx_archive_record_state *state)
{
    return self && state && state->format == self && state->has_record ? &state->current_record : NULL;
}

bool xx_teacy_archive_record_move_to_next(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_NEXT_BODY(xx_teacy_stream, xx_teacy_set_record)
}

XX_ARCHIVE_DEFINE_DECODED_UNPACK_ADAPTERS(xx_teacy_unpack, xx_teacy_stream, xx_teacy_member, xx_teacy_decode, xx_teacy_path_safe)
bool xx_teacy_unpack_current_archive_record(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    return xx_archive_unpack_decoded_legacy(self, state, &xx_teacy_unpack_ops, pd);
}

void xx_teacy_free_archive_records_reading(Abstractformat *self, xx_archive_record_state *state)
{
    (void)self;
    xx_archive_record_state_free(state);
}
