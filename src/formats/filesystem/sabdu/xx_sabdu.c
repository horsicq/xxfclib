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
 * SAB Diskette Utility images (".sdu").  Ported from XArchive's
 * FT_SABDU_IMAGE branch in core/xlegacystorearchive.cpp (the geometry gate)
 * together with games/xgamestorearchive_p.cpp (its signature and MIME), and
 * cross-checked against the reference reader's SABDU handler (class nga, VMT 0049e150).
 *
 *   header, 46 bytes at offset 0:
 *     0x00  21  char[21] "SAB Diskette Utility" plus its NUL
 *     0x15   4  char[4]  version, "d.dd" -- digit, '.', digit, digit
 *     0x19   1  u8       NUL terminating the version
 *     0x1a   6           unused
 *     0x1e   2  u16 LE   cylinders
 *     0x20   2  u16 LE   heads
 *     0x22   2  u16 LE   sectors per track
 *     0x24   6           unused
 *     0x2a   2  u16 LE   bytes per sector
 *     0x2c   2  u16 LE   bytes per track
 *
 *   the rest of the file is the raw sector image, stored.
 *
 * The 21-byte signature already identifies the format; what the geometry adds
 * is a consistency net that catches a truncated or padded image.  Every field
 * is range checked (1..255 cylinders, 1..2 heads, 1..64 sectors, a
 * power-of-two sector size of 128..4096), the declared track size must equal
 * sectors * sector size, and the payload must be a whole number of sectors
 * that fits inside the declared geometry.
 *
 * The container holds exactly one member: the image, named "disk.img".
 *
 * All 4 corpus samples in F:\ARC\ARC\SABDU parse.
 */

#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/formats/filesystem/sabdu/xx_sabdu.h"
#include "../../common/xx_format_options.h"

#include "xxfclib/algo/store/xx_store.h"
#include "xxfclib/io/xx_io.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/strings/xx_string.h"

#include <stdio.h>
#include "xxfclib/data/xx_data.h"

#ifdef SABDU
#define XX_SABDU_FILE_TYPE XX_FILE_TYPE_SABDU
#else
#define XX_SABDU_FILE_TYPE XX_FILE_TYPE_UNKNOWN
#endif

#define XX_SABDU_METHOD_STORE 0U
#define XX_SABDU_HEADER_SIZE 46
#define XX_SABDU_SIGNATURE_SIZE 21

typedef struct xx_sabdu_member_s {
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
} xx_sabdu_member;

typedef struct xx_sabdu_stream_s {
    xx_sabdu_member *items;
    size_t count;
    size_t capacity;
    size_t index;
    int64_t archive_size;
} xx_sabdu_stream;

static void xx_sabdu_vtable_destroy(Abstractformat *self);

/* ------------------------------------------------------------- helpers -- */

static bool xx_sabdu_read_at(Abstractformat *self, int64_t offset, uint8_t *buffer, size_t size)
{
    return self && xx_format_read_exact_abs(self->device, offset, buffer, size, SIZE_MAX);
}

/* Refuse anything that would escape the extraction directory. */
static bool xx_sabdu_path_safe(const char *path)
{
    return xx_archive_name_policy_ok(path, XX_NAME_LEGACY_SLASH_COMPONENTS);
}

/* Build a filesystem-safe name from raw 8-bit bytes.  Backslashes become
 * path separators, everything a filesystem would object to becomes '_'. */
static XXFC_MAYBE_UNUSED char *xx_sabdu_make_name(const uint8_t *raw, size_t size, bool keep_path)
{
    return xx_archive_ascii_member_name(raw, size, keep_path);
}

static void xx_sabdu_stream_free(void *pointer)
{
    XX_ARCHIVE_STREAM_FREE_BODY(xx_sabdu_stream)
}

/* Grow the member vector one entry at a time.  The caller has already bounded
 * the member count against the real file size, so this cannot be driven to an
 * unbounded allocation by a small header. */
static bool xx_sabdu_add(xx_sabdu_stream *stream, const xx_sabdu_member *member)
{
    if (!stream || !member) return false;
    if (stream->count == stream->capacity) {
        size_t wanted = stream->capacity ? stream->capacity * 2U : 16U;
        xx_sabdu_member *grown;
        if (wanted > SIZE_MAX / sizeof(*grown)) return false;
        grown = (xx_sabdu_member *)xx_mem_realloc(stream->items, wanted * sizeof(*grown));
        if (!grown) return false;
        stream->items = grown;
        stream->capacity = wanted;
    }
    stream->items[stream->count++] = *member;
    return true;
}

/* --------------------------------------------------------------- parse -- */

static xx_sabdu_stream *xx_sabdu_parse(Abstractformat *self, xx_pd_struct *pd)
{
    xx_sabdu_stream *stream = NULL;
    uint8_t head[XX_SABDU_HEADER_SIZE];
    xx_sabdu_member member;
    int64_t total;
    int64_t span;
    int64_t payload;
    int64_t cylinders;
    int64_t heads;
    int64_t sectors;
    int64_t sector_size;
    int64_t track_size;

    if (!self || !self->device || self->base_address < 0) return NULL;
    if (pd && xx_pd_is_stopped(pd)) return NULL;
    total = xx_io_total_size(self->device);
    if (total < self->base_address) return NULL;
    span = total - self->base_address;
    if (span <= XX_SABDU_HEADER_SIZE) return NULL;
    if (!xx_sabdu_read_at(self, self->base_address, head, sizeof(head))) {
        return NULL;
    }
    if (xx_rt_memcmp(head, "SAB Diskette Utility\0", XX_SABDU_SIGNATURE_SIZE) != 0) {
        return NULL;
    }
    /* The version is a NUL terminated "d.dd"; checking its shape costs
     * nothing and rejects a file that merely carries the banner. */
    if (head[25] != 0x00U || head[22] != '.' || head[21] < '0' || head[21] > '9' || head[23] < '0' || head[23] > '9' || head[24] < '0' || head[24] > '9') {
        return NULL;
    }

    cylinders = (int64_t)xx_data_get_u16(head + 30, 2, 0, false);
    heads = (int64_t)xx_data_get_u16(head + 32, 2, 0, false);
    sectors = (int64_t)xx_data_get_u16(head + 34, 2, 0, false);
    sector_size = (int64_t)xx_data_get_u16(head + 42, 2, 0, false);
    track_size = (int64_t)xx_data_get_u16(head + 44, 2, 0, false);
    payload = span - XX_SABDU_HEADER_SIZE;
    /* The geometry is the consistency net that catches a truncated or padded
     * image: every field is range checked, the declared track size must equal
     * sectors * sector size, and the payload must be a whole number of
     * sectors that fits in the declared geometry. */
    if (cylinders < 1 || cylinders > 255 || heads < 1 || heads > 2 || sectors < 1 || sectors > 64 || sector_size < 128 || sector_size > 4096 ||
        (sector_size & (sector_size - 1)) != 0 || track_size != sectors * sector_size || (payload % sector_size) != 0 || payload > cylinders * heads * track_size) {
        return NULL;
    }

    stream = (xx_sabdu_stream *)xx_mem_alloc(sizeof(*stream));
    if (!stream) return NULL;
    xx_mem_zero(stream, sizeof(*stream));

    xx_mem_zero(&member, sizeof(member));
    member.name = xx_str_dup("disk.img");
    if (!member.name) goto fail;
    member.header_offset = self->base_address;
    member.header_size = XX_SABDU_HEADER_SIZE;
    member.data_offset = self->base_address + XX_SABDU_HEADER_SIZE;
    member.packed_size = payload;
    member.unpacked_size = (uint64_t)payload;
    member.method = XX_SABDU_METHOD_STORE;
    if (!xx_sabdu_add(stream, &member)) {
        xx_str_free(member.name);
        goto fail;
    }

    stream->archive_size = span;
    return stream;

fail:
    xx_sabdu_stream_free(stream);
    return NULL;
}

/* Members are stored verbatim, so "decoding" is a bounded read; the length
 * comes from offsets parse already proved lie inside the file. */
static bool xx_sabdu_decode(Abstractformat *self, const xx_sabdu_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd)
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
        if (!xx_sabdu_read_at(self, member->data_offset, output, (size_t)member->packed_size)) {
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

void xx_sabdu_init(xx_sabdu *archive, xx_io_device *device, int64_t base_address)
XX_ARCHIVE_INIT_BODY(archive, device, base_address, XX_ENDIAN_LITTLE, XX_SABDU_FILE_TYPE,
    "application/x-sabdu-image", "sdu", xx_sabdu, archive->format.destroy = xx_sabdu_vtable_destroy;)

xx_sabdu *xx_sabdu_create(xx_io_device *device, int64_t base_address)
{
    xx_sabdu *archive = (xx_sabdu *)xx_mem_alloc(sizeof(*archive));

    if (!archive) return NULL;
    xx_sabdu_init(archive, device, base_address);
    return archive;
}

void xx_sabdu_destroy(xx_sabdu *archive)
XX_ARCHIVE_DESTROY_BODY(archive)

void xx_sabdu_free(xx_sabdu *archive)
{
    if (!archive) return;
    xx_sabdu_destroy(archive);
    xx_mem_free(archive);
}

static void xx_sabdu_vtable_destroy(Abstractformat *self)
{
    xx_sabdu_destroy((xx_sabdu *)self);
}

/* -------------------------------------------------------------- format -- */

bool xx_sabdu_check_is_valid(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_VALID_BODY(xx_sabdu_stream, xx_sabdu_parse, xx_sabdu_stream_free)
}

bool xx_sabdu_handle_base_info(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_HANDLE_BASE_BODY(xx_sabdu, xx_sabdu_stream, xx_sabdu_parse, xx_sabdu_stream_free)
}

int64_t xx_sabdu_get_format_size(Abstractformat *self, xx_pd_struct *pd)
{
    return xx_archive_size_cached(self, pd, 0, true);
}

uint64_t xx_sabdu_get_number_of_archive_records(Abstractformat *self, xx_pd_struct *pd)
{
    if (!self || (!self->base_info_handled && !xx_format_handle_base_info(self, pd))) {
        return 0U;
    }
    return self->is_valid ? ((xx_sabdu *)self)->number_of_records : 0U;
}

/* ------------------------------------------------------------- records -- */

static bool xx_sabdu_set_record(xx_archive_record *record, const xx_sabdu_member *member)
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

xx_archive_record_state *xx_sabdu_create_archive_records_reading(Abstractformat *self, const xx_list_s *options, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_CREATE_BODY(xx_sabdu_stream, xx_sabdu_parse, xx_sabdu_stream_free, xx_sabdu_set_record)
}

const xx_archive_record *xx_sabdu_get_current_archive_record(Abstractformat *self, xx_archive_record_state *state)
{
    return self && state && state->format == self && state->has_record ? &state->current_record : NULL;
}

bool xx_sabdu_archive_record_move_to_next(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_NEXT_BODY(xx_sabdu_stream, xx_sabdu_set_record)
}

XX_ARCHIVE_DEFINE_DECODED_UNPACK_ADAPTERS(xx_sabdu_unpack_current_archive_record_b14, xx_sabdu_stream, xx_sabdu_member, xx_sabdu_decode, xx_sabdu_path_safe)
bool xx_sabdu_unpack_current_archive_record(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    return xx_archive_unpack_decoded_legacy(self, state, &xx_sabdu_unpack_current_archive_record_b14_ops, pd);
}

void xx_sabdu_free_archive_records_reading(Abstractformat *self, xx_archive_record_state *state)
{
    (void)self;
    xx_archive_record_state_free(state);
}
