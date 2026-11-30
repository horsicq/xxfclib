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
 * MLB_FT stored archive: version 6, a u16 member count, 21-byte records,
 * and independently positioned stored payload ranges.
 */
#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/formats/archive/mlb_ft/xx_mlb_ft.h"
#include "../../common/xx_format_options.h"

#include "xxfclib/algo/store/xx_store.h"
#include "xxfclib/io/xx_io.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/strings/xx_string.h"

#include <stdio.h>
#include "xxfclib/data/xx_data.h"

#ifdef MLB_FT
#define XX_MLB_FT_FILE_TYPE XX_FILE_TYPE_MLB_FT
#else
#define XX_MLB_FT_FILE_TYPE XX_FILE_TYPE_UNKNOWN
#endif

/* The table-fits-in-the-file check is what actually bounds the allocation. */
#define XX_MLB_FT_MAX_SLOTS 1000000U

typedef struct xx_mlb_ft_member_s {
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
} xx_mlb_ft_member;

typedef struct xx_mlb_ft_stream_s {
    xx_mlb_ft_member *items;
    size_t count;
    size_t capacity;
    size_t index;
    int64_t archive_size;
} xx_mlb_ft_stream;

static void xx_mlb_ft_vtable_destroy(Abstractformat *self);

/* ------------------------------------------------------------- helpers -- */

static bool xx_mlb_ft_read_at(Abstractformat *self, int64_t offset, uint8_t *buffer, size_t size)
{
    return self && xx_format_read_exact_abs(self->device, offset, buffer, size, SIZE_MAX);
}

/* Refuse anything that would escape the extraction directory. */
static bool xx_mlb_ft_path_safe(const char *path)
{
    return xx_archive_name_policy_ok(path, XX_NAME_LEGACY_SLASH_COMPONENTS);
}

/* Build a filesystem-safe name from raw 8-bit bytes.  Backslashes become
 * path separators, everything a filesystem would object to becomes '_'. */
static char *xx_mlb_ft_make_name(const uint8_t *raw, size_t size, bool keep_path)
{
    return xx_archive_ascii_member_name(raw, size, keep_path);
}

static void xx_mlb_ft_stream_free(void *pointer)
{
    XX_ARCHIVE_STREAM_FREE_BODY(xx_mlb_ft_stream)
}

/* Grow the member vector one entry at a time.  The caller has already bounded
 * the member count against the real file size, so this cannot be driven to an
 * unbounded allocation by a small header. */
static bool xx_mlb_ft_add(xx_mlb_ft_stream *stream, const xx_mlb_ft_member *member)
{
    if (!stream || !member) return false;
    if (stream->count == stream->capacity) {
        size_t wanted = stream->capacity ? stream->capacity * 2U : 16U;
        xx_mlb_ft_member *grown;
        if (wanted > SIZE_MAX / sizeof(*grown)) return false;
        grown = (xx_mlb_ft_member *)xx_mem_realloc(stream->items, wanted * sizeof(*grown));
        if (!grown) return false;
        stream->items = grown;
        stream->capacity = wanted;
    }
    stream->items[stream->count++] = *member;
    return true;
}

/* Slots carry no names; they are filed under a zero-padded index, the width
 * taken from the slot count the way the reference reader's listing does it. */
static XXFC_MAYBE_UNUSED char *xx_mlb_ft_slot_name(uint32_t index, uint32_t width)
{
    char text[32];
    size_t length = 0U;
    uint32_t scale = 1U;
    uint32_t digits = 1U;

    while (digits < width && scale <= 100000000U) {
        scale *= 10U;
        ++digits;
    }
    while (index / scale >= 10U && scale <= 100000000U) scale *= 10U;
    for (; scale != 0U; scale /= 10U) {
        text[length++] = (char)('0' + ((index / scale) % 10U));
    }
    text[length++] = '.';
    text[length++] = 'b';
    text[length++] = 'i';
    text[length++] = 'n';
    text[length] = 0;
    return xx_str_dup(text);
}

static XXFC_MAYBE_UNUSED uint32_t xx_mlb_ft_digits(uint32_t value)
{
    uint32_t digits = 1U;

    while (value >= 10U) {
        value /= 10U;
        ++digits;
    }
    return digits;
}

/* Fixed directory: u16 count, u16 version 6, then count 21-byte records.
 * Each record contains absolute u32 offset, u32 byte count and 13-byte name.
 * Stored payloads may appear in a different order than the directory. */
static xx_mlb_ft_stream *xx_mlb_ft_parse(Abstractformat *self, xx_pd_struct *pd)
{
    xx_mlb_ft_stream *stream = NULL;
    uint8_t head[4], entry[21];
    int64_t span, total, table_end;
    uint32_t count, i;
    if (!self || !self->device || self->base_address < 0 || (pd && xx_pd_is_stopped(pd))) return NULL;
    total = xx_io_total_size(self->device);
    if (total < self->base_address) return NULL;
    span = total - self->base_address;
    if (span < 25 || !xx_mlb_ft_read_at(self, self->base_address, head, 4) || head[2] != 6U || head[3] != 0U) return NULL;
    count = (uint32_t)head[0] | ((uint32_t)head[1] << 8U);
    if (!count || count > 8192U || (uint64_t)count * 21U > (uint64_t)(span - 4)) return NULL;
    table_end = 4 + (int64_t)count * 21;
    stream = (xx_mlb_ft_stream *)xx_mem_calloc(1U, sizeof(*stream));
    if (!stream) return NULL;
    for (i = 0U; i < count; ++i) {
        xx_mlb_ft_member member;
        int64_t offset, size;
        size_t length = 0U;
        if ((pd && xx_pd_is_stopped(pd)) || !xx_mlb_ft_read_at(self, self->base_address + 4 + (int64_t)i * 21, entry, 21)) goto fail;
        offset = (int64_t)xx_data_get_u32(entry, 4, 0, false);
        size = (int64_t)xx_data_get_u32(entry + 4, 4, 0, false);
        if (offset < table_end || offset > span || size > span - offset) goto fail;
        while (length < 13U && entry[8 + length]) ++length;
        if (!length || length == 13U) goto fail;
        xx_mem_zero(&member, sizeof(member));
        member.name = xx_mlb_ft_make_name(entry + 8, length, false);
        if (!member.name || !xx_mlb_ft_path_safe(member.name)) {
            xx_str_free(member.name);
            goto fail;
        }
        member.header_offset = self->base_address + 4 + (int64_t)i * 21;
        member.header_size = 21;
        member.data_offset = self->base_address + offset;
        member.packed_size = size;
        member.unpacked_size = (uint64_t)size;
        if (!xx_mlb_ft_add(stream, &member)) {
            xx_str_free(member.name);
            goto fail;
        }
    }
    /* Reject overlapping payload ranges before any file is written. */
    for (i = 0U; i < count; ++i) {
        uint32_t j;
        int64_t a = stream->items[i].data_offset, b = a + stream->items[i].packed_size;
        for (j = 0U; j < i; ++j) {
            int64_t c = stream->items[j].data_offset, d = c + stream->items[j].packed_size;
            if (a < d && c < b) goto fail;
        }
    }
    stream->archive_size = span;
    return stream;
fail:
    xx_mlb_ft_stream_free(stream);
    return NULL;
}

static bool xx_mlb_ft_decode(Abstractformat *self, const xx_mlb_ft_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd)
{
    uint8_t *bytes;
    size_t size;
    if (!self || !member || !out || !out_size || member->packed_size < 0 || (uint64_t)member->packed_size > SIZE_MAX || member->packed_size > 256 * 1024 * 1024 ||
        (pd && xx_pd_is_stopped(pd)))
        return false;
    size = (size_t)member->packed_size;
    bytes = (uint8_t *)xx_mem_alloc(size ? size : 1U);
    if (!bytes) return false;
    if (size && !xx_mlb_ft_read_at(self, member->data_offset, bytes, size)) {
        xx_mem_free(bytes);
        return false;
    }
    *out = bytes;
    *out_size = size;
    return true;
}

/* ---------------------------------------------------------- lifecycle --- */

void xx_mlb_ft_init(xx_mlb_ft *archive, xx_io_device *device, int64_t base_address)
XX_ARCHIVE_INIT_BODY(archive, device, base_address, XX_ENDIAN_LITTLE, XX_MLB_FT_FILE_TYPE,
    "application/x-mlb-ft", "mlb", xx_mlb_ft, archive->format.destroy = xx_mlb_ft_vtable_destroy;)

xx_mlb_ft *xx_mlb_ft_create(xx_io_device *device, int64_t base_address)
{
    xx_mlb_ft *archive = (xx_mlb_ft *)xx_mem_alloc(sizeof(*archive));

    if (!archive) return NULL;
    xx_mlb_ft_init(archive, device, base_address);
    return archive;
}

void xx_mlb_ft_destroy(xx_mlb_ft *archive)
XX_ARCHIVE_DESTROY_BODY(archive)

void xx_mlb_ft_free(xx_mlb_ft *archive)
XX_ARCHIVE_FREE_BODY(archive, xx_mlb_ft_destroy)

static void xx_mlb_ft_vtable_destroy(Abstractformat *self)
{
    xx_mlb_ft_destroy((xx_mlb_ft *)self);
}

/* -------------------------------------------------------------- format -- */

bool xx_mlb_ft_check_is_valid(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_VALID_BODY(xx_mlb_ft_stream, xx_mlb_ft_parse, xx_mlb_ft_stream_free)
}

bool xx_mlb_ft_handle_base_info(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_HANDLE_BASE_BODY(xx_mlb_ft, xx_mlb_ft_stream, xx_mlb_ft_parse, xx_mlb_ft_stream_free)
}

int64_t xx_mlb_ft_get_format_size(Abstractformat *self, xx_pd_struct *pd)
{
    return xx_archive_size_cached(self, pd, 0, true);
}

uint64_t xx_mlb_ft_get_number_of_archive_records(Abstractformat *self, xx_pd_struct *pd)
{
    if (!self || (!self->base_info_handled && !xx_format_handle_base_info(self, pd))) {
        return 0U;
    }
    return self->is_valid ? ((xx_mlb_ft *)self)->number_of_records : 0U;
}

/* ------------------------------------------------------------- records -- */

static bool xx_mlb_ft_set_record(xx_archive_record *record, const xx_mlb_ft_member *member)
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

xx_archive_record_state *xx_mlb_ft_create_archive_records_reading(Abstractformat *self, const xx_list_s *options, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_CREATE_BODY(xx_mlb_ft_stream, xx_mlb_ft_parse, xx_mlb_ft_stream_free, xx_mlb_ft_set_record)
}

const xx_archive_record *xx_mlb_ft_get_current_archive_record(Abstractformat *self, xx_archive_record_state *state)
{
    return self && state && state->format == self && state->has_record ? &state->current_record : NULL;
}

bool xx_mlb_ft_archive_record_move_to_next(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_NEXT_BODY(xx_mlb_ft_stream, xx_mlb_ft_set_record)
}

XX_ARCHIVE_DEFINE_DECODED_UNPACK_ADAPTERS(xx_mlb_ft_unpack_current_archive_record_b14, xx_mlb_ft_stream, xx_mlb_ft_member, xx_mlb_ft_decode, xx_mlb_ft_path_safe)
bool xx_mlb_ft_unpack_current_archive_record(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    return xx_archive_unpack_decoded_legacy(self, state, &xx_mlb_ft_unpack_current_archive_record_b14_ops, pd);
}

void xx_mlb_ft_free_archive_records_reading(Abstractformat *self, xx_archive_record_state *state)
{
    (void)self;
    xx_archive_record_state_free(state);
}
