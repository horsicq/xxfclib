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
 * The Bat! MSB mailbox.  Each live record stores a metadata prefix followed
 * by an RFC 822 message.  The executable/mail program is never invoked.
 */
#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/formats/document/thebat_msb/xx_thebat_msb.h"
#include "../../common/xx_format_options.h"

#include "xxfclib/algo/store/xx_store.h"
#include "xxfclib/io/xx_io.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/strings/xx_string.h"

#include <stdio.h>
#include "xxfclib/data/xx_data.h"

#ifdef THEBAT_MSB
#define XX_THEBAT_MSB_FILE_TYPE XX_FILE_TYPE_THEBAT_MSB
#else
#define XX_THEBAT_MSB_FILE_TYPE XX_FILE_TYPE_UNKNOWN
#endif

/* The table-fits-in-the-file check is what actually bounds the allocation. */
#define XX_THEBAT_MSB_MAX_SLOTS 1000000U

typedef struct xx_thebat_msb_member_s {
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
} xx_thebat_msb_member;

typedef struct xx_thebat_msb_stream_s {
    xx_thebat_msb_member *items;
    size_t count;
    size_t capacity;
    size_t index;
    int64_t archive_size;
} xx_thebat_msb_stream;

static void xx_thebat_msb_vtable_destroy(Abstractformat *self);

/* ------------------------------------------------------------- helpers -- */

static bool xx_thebat_msb_read_at(Abstractformat *self, int64_t offset, uint8_t *buffer, size_t size)
{
    return self && xx_format_read_exact_abs(self->device, offset, buffer, size, SIZE_MAX);
}

/* Refuse anything that would escape the extraction directory. */
static bool xx_thebat_msb_path_safe(const char *path)
{
    return xx_archive_name_policy_ok(path, XX_NAME_LEGACY_SLASH_COMPONENTS);
}

/* Build a filesystem-safe name from raw 8-bit bytes.  Backslashes become
 * path separators, everything a filesystem would object to becomes '_'. */
static XXFC_MAYBE_UNUSED char *xx_thebat_msb_make_name(const uint8_t *raw, size_t size, bool keep_path)
{
    return xx_archive_ascii_member_name(raw, size, keep_path);
}

static void xx_thebat_msb_stream_free(void *pointer)
{
    XX_ARCHIVE_STREAM_FREE_BODY(xx_thebat_msb_stream)
}

/* Grow the member vector one entry at a time.  The caller has already bounded
 * the member count against the real file size, so this cannot be driven to an
 * unbounded allocation by a small header. */
static bool xx_thebat_msb_add(xx_thebat_msb_stream *stream, const xx_thebat_msb_member *member)
{
    if (!stream || !member) return false;
    if (stream->count == stream->capacity) {
        size_t wanted = stream->capacity ? stream->capacity * 2U : 16U;
        xx_thebat_msb_member *grown;
        if (wanted > SIZE_MAX / sizeof(*grown)) return false;
        grown = (xx_thebat_msb_member *)xx_mem_realloc(stream->items, wanted * sizeof(*grown));
        if (!grown) return false;
        stream->items = grown;
        stream->capacity = wanted;
    }
    stream->items[stream->count++] = *member;
    return true;
}

/* Mailbox messages carry no filesystem name; use a stable sequence number. */
static char *xx_thebat_msb_slot_name(uint32_t index, uint32_t width)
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
    text[length++] = 'e';
    text[length++] = 'm';
    text[length++] = 'l';
    text[length] = 0;
    return xx_str_dup(text);
}

static XXFC_MAYBE_UNUSED uint32_t xx_thebat_msb_digits(uint32_t value)
{
    uint32_t digits = 1U;

    while (value >= 10U) {
        value /= 10U;
        ++digits;
    }
    return digits;
}

/* The 80-byte mailbox header is followed by 13-byte per-message headers.
 * The two lengths at +0 and +4 delimit metadata and the stored email. */
static xx_thebat_msb_stream *xx_thebat_msb_parse(Abstractformat *self, xx_pd_struct *pd)
{
    xx_thebat_msb_stream *stream = NULL;
    uint8_t head[80], entry[13], message_start[5];
    int64_t span, total, cursor;
    uint32_t count = 0U;
    if (!self || !self->device || self->base_address < 0 || (pd && xx_pd_is_stopped(pd))) return NULL;
    total = xx_io_total_size(self->device);
    if (total < self->base_address) return NULL;
    span = total - self->base_address;
    if (span < 94 || span > 256 * 1024 * 1024 || !xx_thebat_msb_read_at(self, self->base_address, head, sizeof(head)) || xx_data_get_u32(head, 4, 0, false) != 64U ||
        xx_data_get_u32(head + 4, 4, 0, false) != 64U || xx_data_get_u32(head + 8, 4, 0, false) != UINT32_MAX)
        return NULL;
    stream = (xx_thebat_msb_stream *)xx_mem_calloc(1U, sizeof(*stream));
    if (!stream) return NULL;
    cursor = 80;
    while (cursor < span) {
        xx_thebat_msb_member member;
        int64_t record_size, metadata_size, offset, size;
        if ((pd && xx_pd_is_stopped(pd)) || count >= 65536U || span - cursor < 13 || !xx_thebat_msb_read_at(self, self->base_address + cursor, entry, sizeof(entry)))
            goto fail;
        record_size = (int64_t)xx_data_get_u32(entry, 4, 0, false);
        metadata_size = (int64_t)xx_data_get_u32(entry + 4, 4, 0, false);
        if (record_size <= metadata_size || metadata_size < 0 || record_size > span - cursor - 13 || xx_data_get_u32(entry + 8, 4, 0, false) != 0U || entry[12] != 0U)
            goto fail;
        offset = cursor + 13 + metadata_size;
        size = record_size - metadata_size;
        if (size < 5 || !xx_thebat_msb_read_at(self, self->base_address + offset, message_start, sizeof(message_start)) || xx_rt_memcmp(message_start, "From:", 5U))
            goto fail;
        xx_mem_zero(&member, sizeof(member));
        member.name = xx_thebat_msb_slot_name(count, 8U);
        if (!member.name || !xx_thebat_msb_path_safe(member.name)) {
            xx_str_free(member.name);
            goto fail;
        }
        member.header_offset = self->base_address + cursor;
        member.header_size = 13 + metadata_size;
        member.data_offset = self->base_address + offset;
        member.packed_size = size;
        member.unpacked_size = (uint64_t)size;
        if (!xx_thebat_msb_add(stream, &member)) {
            xx_str_free(member.name);
            goto fail;
        }
        cursor += 13 + record_size;
        ++count;
    }
    if (!count || cursor != span) goto fail;
    stream->archive_size = span;
    return stream;
fail:
    xx_thebat_msb_stream_free(stream);
    return NULL;
}

static bool xx_thebat_msb_decode(Abstractformat *self, const xx_thebat_msb_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd)
{
    uint8_t *bytes;
    size_t size;
    if (!self || !member || !out || !out_size || member->packed_size < 0 || (uint64_t)member->packed_size > SIZE_MAX || member->packed_size > 256 * 1024 * 1024 ||
        (pd && xx_pd_is_stopped(pd)))
        return false;
    size = (size_t)member->packed_size;
    bytes = (uint8_t *)xx_mem_alloc(size ? size : 1U);
    if (!bytes) return false;
    if (size && !xx_thebat_msb_read_at(self, member->data_offset, bytes, size)) {
        xx_mem_free(bytes);
        return false;
    }
    *out = bytes;
    *out_size = size;
    return true;
}

/* ---------------------------------------------------------- lifecycle --- */

void xx_thebat_msb_init(xx_thebat_msb *archive, xx_io_device *device, int64_t base_address)
XX_ARCHIVE_INIT_BODY(archive, device, base_address, XX_ENDIAN_LITTLE, XX_THEBAT_MSB_FILE_TYPE,
    "application/x-thebat-msb", "msb", xx_thebat_msb, archive->format.destroy = xx_thebat_msb_vtable_destroy;)

xx_thebat_msb *xx_thebat_msb_create(xx_io_device *device, int64_t base_address)
{
    xx_thebat_msb *archive = (xx_thebat_msb *)xx_mem_alloc(sizeof(*archive));

    if (!archive) return NULL;
    xx_thebat_msb_init(archive, device, base_address);
    return archive;
}

void xx_thebat_msb_destroy(xx_thebat_msb *archive)
XX_ARCHIVE_DESTROY_BODY(archive)

void xx_thebat_msb_free(xx_thebat_msb *archive)
{
    if (!archive) return;
    xx_thebat_msb_destroy(archive);
    xx_mem_free(archive);
}

static void xx_thebat_msb_vtable_destroy(Abstractformat *self)
{
    xx_thebat_msb_destroy((xx_thebat_msb *)self);
}

/* -------------------------------------------------------------- format -- */

bool xx_thebat_msb_check_is_valid(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_VALID_BODY(xx_thebat_msb_stream, xx_thebat_msb_parse, xx_thebat_msb_stream_free)
}

bool xx_thebat_msb_handle_base_info(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_HANDLE_BASE_BODY(xx_thebat_msb, xx_thebat_msb_stream, xx_thebat_msb_parse, xx_thebat_msb_stream_free)
}

int64_t xx_thebat_msb_get_format_size(Abstractformat *self, xx_pd_struct *pd)
{
    return xx_archive_size_cached(self, pd, 0, true);
}

uint64_t xx_thebat_msb_get_number_of_archive_records(Abstractformat *self, xx_pd_struct *pd)
{
    if (!self || (!self->base_info_handled && !xx_format_handle_base_info(self, pd))) {
        return 0U;
    }
    return self->is_valid ? ((xx_thebat_msb *)self)->number_of_records : 0U;
}

/* ------------------------------------------------------------- records -- */

static bool xx_thebat_msb_set_record(xx_archive_record *record, const xx_thebat_msb_member *member)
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

xx_archive_record_state *xx_thebat_msb_create_archive_records_reading(Abstractformat *self, const xx_list_s *options, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_CREATE_BODY(xx_thebat_msb_stream, xx_thebat_msb_parse, xx_thebat_msb_stream_free, xx_thebat_msb_set_record)
}

const xx_archive_record *xx_thebat_msb_get_current_archive_record(Abstractformat *self, xx_archive_record_state *state)
{
    return self && state && state->format == self && state->has_record ? &state->current_record : NULL;
}

bool xx_thebat_msb_archive_record_move_to_next(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_NEXT_BODY(xx_thebat_msb_stream, xx_thebat_msb_set_record)
}

XX_ARCHIVE_DEFINE_DECODED_UNPACK_ADAPTERS(xx_thebat_msb_unpack_current_archive_record_b14, xx_thebat_msb_stream, xx_thebat_msb_member, xx_thebat_msb_decode, xx_thebat_msb_path_safe)
bool xx_thebat_msb_unpack_current_archive_record(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    return xx_archive_unpack_decoded_legacy(self, state, &xx_thebat_msb_unpack_current_archive_record_b14_ops, pd);
}

void xx_thebat_msb_free_archive_records_reading(Abstractformat *self, xx_archive_record_state *state)
{
    (void)self;
    xx_archive_record_state_free(state);
}
