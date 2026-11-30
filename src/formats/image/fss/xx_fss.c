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
 * SSBOB slideshow: a descriptor table followed by fixed 74-byte records.
 * Payload ranges are stored verbatim and belong to the preceding named
 * record.  Marker strings and executable content are not interpreted.
 */
#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/formats/image/fss/xx_fss.h"
#include "../../common/xx_format_options.h"

#include "xxfclib/algo/store/xx_store.h"
#include "xxfclib/io/xx_io.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/strings/xx_string.h"

#include <stdio.h>
#include "xxfclib/data/xx_data.h"

#ifdef FSS
#define XX_FSS_FILE_TYPE XX_FILE_TYPE_FSS
#else
#define XX_FSS_FILE_TYPE XX_FILE_TYPE_UNKNOWN
#endif

/* The table-fits-in-the-file check is what actually bounds the allocation. */
#define XX_FSS_MAX_SLOTS 1000000U

typedef struct xx_fss_member_s {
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
} xx_fss_member;

typedef struct xx_fss_stream_s {
    xx_fss_member *items;
    size_t count;
    size_t capacity;
    size_t index;
    int64_t archive_size;
} xx_fss_stream;

static void xx_fss_vtable_destroy(Abstractformat *self);

/* ------------------------------------------------------------- helpers -- */

static bool xx_fss_read_at(Abstractformat *self, int64_t offset, uint8_t *buffer, size_t size)
{
    return self && xx_format_read_exact_abs(self->device, offset, buffer, size, SIZE_MAX);
}

/* Refuse anything that would escape the extraction directory. */
static bool xx_fss_path_safe(const char *path)
{
    return xx_archive_name_policy_ok(path, XX_NAME_LEGACY_SLASH_COMPONENTS);
}

/* Build a filesystem-safe name from raw 8-bit bytes.  Backslashes become
 * path separators, everything a filesystem would object to becomes '_'. */
static char *xx_fss_make_name(const uint8_t *raw, size_t size, bool keep_path)
{
    return xx_archive_ascii_member_name(raw, size, keep_path);
}

static void xx_fss_stream_free(void *pointer)
{
    XX_ARCHIVE_STREAM_FREE_BODY(xx_fss_stream)
}

/* Grow the member vector one entry at a time.  The caller has already bounded
 * the member count against the real file size, so this cannot be driven to an
 * unbounded allocation by a small header. */
static bool xx_fss_add(xx_fss_stream *stream, const xx_fss_member *member)
{
    if (!stream || !member) return false;
    if (stream->count == stream->capacity) {
        size_t wanted = stream->capacity ? stream->capacity * 2U : 16U;
        xx_fss_member *grown;
        if (wanted > SIZE_MAX / sizeof(*grown)) return false;
        grown = (xx_fss_member *)xx_mem_realloc(stream->items, wanted * sizeof(*grown));
        if (!grown) return false;
        stream->items = grown;
        stream->capacity = wanted;
    }
    stream->items[stream->count++] = *member;
    return true;
}

/* Slots carry no names; they are filed under a zero-padded index, the width
 * taken from the slot count the way the reference reader's listing does it. */
static XXFC_MAYBE_UNUSED char *xx_fss_slot_name(uint32_t index, uint32_t width)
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

static XXFC_MAYBE_UNUSED uint32_t xx_fss_digits(uint32_t value)
{
    uint32_t digits = 1U;

    while (value >= 10U) {
        value /= 10U;
        ++digits;
    }
    return digits;
}

/* The header advertises the descriptor count and 74-byte record count.
 * Each nonempty range belongs to the name in the preceding record; a record
 * can simultaneously close one file and name the next.  The terminal offset
 * must equal the physical end of the file. */
static xx_fss_stream *xx_fss_parse(Abstractformat *self, xx_pd_struct *pd)
{
    xx_fss_stream *stream = NULL;
    uint8_t head[16], previous[74], entry[74], sentinel[8];
    int64_t span, total, table_start, data_start, running;
    uint32_t descriptors, count, i;
    if (!self || !self->device || self->base_address < 0 || (pd && xx_pd_is_stopped(pd))) return NULL;
    total = xx_io_total_size(self->device);
    if (total < self->base_address) return NULL;
    span = total - self->base_address;
    if (span < 98 || span > 256 * 1024 * 1024 || !xx_fss_read_at(self, self->base_address, head, sizeof(head)) || xx_rt_memcmp(head, "SSBOB", 5U) || head[5] != 1U ||
        head[6] || head[7] != 1U || head[9] || head[11] || head[12] || head[13] || head[14] != 0xffU || head[15] != 0xffU)
        return NULL;
    descriptors = head[8];
    count = head[10];
    if (descriptors < 2U || descriptors > 128U || count < 2U || count > 128U) return NULL;
    table_start = 16 + (int64_t)(descriptors - 1U) * 12;
    data_start = table_start + (int64_t)count * 74 + 8;
    if (data_start >= span || !xx_fss_read_at(self, self->base_address + data_start - 8, sentinel, sizeof(sentinel)) ||
        xx_data_get_u32(sentinel, 4, 0, false) != (uint32_t)span || xx_data_get_u32(sentinel + 4, 4, 0, false) != 0U ||
        !xx_fss_read_at(self, self->base_address + table_start, previous, sizeof(previous)))
        return NULL;
    stream = (xx_fss_stream *)xx_mem_calloc(1U, sizeof(*stream));
    if (!stream) return NULL;
    running = data_start;
    for (i = 1U; i < count; ++i) {
        xx_fss_member member;
        int64_t offset, size, prev_offset, prev_size;
        size_t start = 9U, length = 0U;
        if ((pd && xx_pd_is_stopped(pd)) || !xx_fss_read_at(self, self->base_address + table_start + (int64_t)i * 74, entry, sizeof(entry))) goto fail;
        offset = (int64_t)xx_data_get_u32(entry, 4, 0, false);
        size = (int64_t)xx_data_get_u32(entry + 4, 4, 0, false);
        prev_offset = (int64_t)xx_data_get_u32(previous, 4, 0, false);
        prev_size = (int64_t)xx_data_get_u32(previous + 4, 4, 0, false);
        if (size && (previous[8] != 0x10U || offset != running || offset != prev_offset + prev_size || offset < data_start || offset > span || size > span - offset))
            goto fail;
        if (size) {
            while (start < 73U && previous[start] && previous[start] != '\\' && previous[start] != '/') ++start;
            while (start < 73U && previous[start]) {
                if (previous[start] == '\\' || previous[start] == '/') length = start + 1U;
                ++start;
            }
            start = length ? length : 9U;
            length = 0U;
            while (start + length < 73U && previous[start + length]) ++length;
            if (!length || start + length == 73U) goto fail;
            xx_mem_zero(&member, sizeof(member));
            member.name = xx_fss_make_name(previous + start, length, false);
            if (!member.name || !xx_fss_path_safe(member.name)) {
                xx_str_free(member.name);
                goto fail;
            }
            member.header_offset = self->base_address + table_start + (int64_t)(i - 1U) * 74;
            member.header_size = 74;
            member.data_offset = self->base_address + offset;
            member.packed_size = size;
            member.unpacked_size = (uint64_t)size;
            if (!xx_fss_add(stream, &member)) {
                xx_str_free(member.name);
                goto fail;
            }
            running = offset + size;
        }
        xx_mem_copy(previous, entry, sizeof(entry));
    }
    if (!stream->count || running != span) goto fail;
    stream->archive_size = span;
    return stream;
fail:
    xx_fss_stream_free(stream);
    return NULL;
}

static bool xx_fss_decode(Abstractformat *self, const xx_fss_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd)
{
    uint8_t *bytes;
    size_t size;
    if (!self || !member || !out || !out_size || member->packed_size < 0 || (uint64_t)member->packed_size > SIZE_MAX || member->packed_size > 256 * 1024 * 1024 ||
        (pd && xx_pd_is_stopped(pd)))
        return false;
    size = (size_t)member->packed_size;
    bytes = (uint8_t *)xx_mem_alloc(size ? size : 1U);
    if (!bytes) return false;
    if (size && !xx_fss_read_at(self, member->data_offset, bytes, size)) {
        xx_mem_free(bytes);
        return false;
    }
    *out = bytes;
    *out_size = size;
    return true;
}

/* ---------------------------------------------------------- lifecycle --- */

void xx_fss_init(xx_fss *archive, xx_io_device *device, int64_t base_address)
XX_ARCHIVE_INIT_BODY(archive, device, base_address, XX_ENDIAN_LITTLE, XX_FSS_FILE_TYPE,
    "application/x-fss", "fss", xx_fss, archive->format.destroy = xx_fss_vtable_destroy;)

xx_fss *xx_fss_create(xx_io_device *device, int64_t base_address)
{
    xx_fss *archive = (xx_fss *)xx_mem_alloc(sizeof(*archive));

    if (!archive) return NULL;
    xx_fss_init(archive, device, base_address);
    return archive;
}

void xx_fss_destroy(xx_fss *archive)
XX_ARCHIVE_DESTROY_BODY(archive)

void xx_fss_free(xx_fss *archive)
{
    if (!archive) return;
    xx_fss_destroy(archive);
    xx_mem_free(archive);
}

static void xx_fss_vtable_destroy(Abstractformat *self)
{
    xx_fss_destroy((xx_fss *)self);
}

/* -------------------------------------------------------------- format -- */

bool xx_fss_check_is_valid(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_VALID_BODY(xx_fss_stream, xx_fss_parse, xx_fss_stream_free)
}

bool xx_fss_handle_base_info(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_HANDLE_BASE_BODY(xx_fss, xx_fss_stream, xx_fss_parse, xx_fss_stream_free)
}

int64_t xx_fss_get_format_size(Abstractformat *self, xx_pd_struct *pd)
{
    return xx_archive_size_cached(self, pd, 0, true);
}

uint64_t xx_fss_get_number_of_archive_records(Abstractformat *self, xx_pd_struct *pd)
{
    if (!self || (!self->base_info_handled && !xx_format_handle_base_info(self, pd))) {
        return 0U;
    }
    return self->is_valid ? ((xx_fss *)self)->number_of_records : 0U;
}

/* ------------------------------------------------------------- records -- */

static bool xx_fss_set_record(xx_archive_record *record, const xx_fss_member *member)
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

xx_archive_record_state *xx_fss_create_archive_records_reading(Abstractformat *self, const xx_list_s *options, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_CREATE_BODY(xx_fss_stream, xx_fss_parse, xx_fss_stream_free, xx_fss_set_record)
}

const xx_archive_record *xx_fss_get_current_archive_record(Abstractformat *self, xx_archive_record_state *state)
{
    return self && state && state->format == self && state->has_record ? &state->current_record : NULL;
}

bool xx_fss_archive_record_move_to_next(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_NEXT_BODY(xx_fss_stream, xx_fss_set_record)
}

XX_ARCHIVE_DEFINE_DECODED_UNPACK_ADAPTERS(xx_fss_unpack_current_archive_record_b14, xx_fss_stream, xx_fss_member, xx_fss_decode, xx_fss_path_safe)
bool xx_fss_unpack_current_archive_record(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    return xx_archive_unpack_decoded_legacy(self, state, &xx_fss_unpack_current_archive_record_b14_ops, pd);
}

void xx_fss_free_archive_records_reading(Abstractformat *self, xx_archive_record_state *state)
{
    (void)self;
    xx_archive_record_state_free(state);
}
