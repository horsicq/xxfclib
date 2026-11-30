#include "../../xx_archive_reader_common.h"
#include "../../xx_archive_unpack_helpers.h"
#include "../../xx_archive_reader_templates.h"
#include "../../xx_archive_record_helpers.h"
#include "../../xx_archive_name_policy.h"
#include "../../xx_format_io_helpers.h"
/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * ZFSF archives.
 *
 *   header, 0x1c bytes:
 *     0x00  "ZFSF"
 *     0x04  u32 LE version, must be 1
 *     0x08  u32 LE, must be 0x10
 *     0x0c  i32 LE entries per group
 *     0x10  i32 LE total entries
 *     0x18  u32 LE offset of the first group, must be 0x1c
 *
 *   each group: u32 LE link to the next group, then up to "entries per group"
 *   records of 0x24 bytes:
 *     0x00  name, 0x10 bytes
 *     0x10  u32 LE data offset
 *     0x18  u32 LE data size
 *
 * The last group is partial. Reading a full group's worth of entries out of it
 * would manufacture members from whatever follows, so the walk tracks how many
 * entries remain and reads only that many.
 */

#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/formats/archive/zfsf/xx_zfsf.h"
#include "../../common/xx_format_options.h"

#include "xxfclib/algo/store/xx_store.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/strings/xx_string.h"

#include <stdio.h>
#include "xxfclib/data/xx_data.h"

#define XX_ZFSF_COPY_CHUNK (64 * 1024)

typedef struct xx_zfsf_member_s {
    char *name;
    int64_t header_offset;
    int64_t header_size;
    int64_t data_offset;
    int64_t compressed_size;
    int64_t uncompressed_size;
    uint32_t method;
    uint64_t timestamp;
    bool is_folder;
} xx_zfsf_member;

typedef struct xx_zfsf_stream_s {
    xx_zfsf_member *items;
    size_t count;
    size_t index;
    int64_t archive_size;
} xx_zfsf_stream;

static void xx_zfsf_vtable_destroy(Abstractformat *self);

/* ------------------------------------------------------------- helpers -- */

static bool xx_zfsf_read_at(Abstractformat *self, int64_t offset, uint8_t *buffer, size_t size)
{
    return xx_format_read_exact_abs(self ? self->device : NULL, offset, buffer, size, SIZE_MAX);
}

static bool xx_zfsf_range_within(int64_t total, int64_t offset, int64_t size)
{
    return offset >= 0 && size >= 0 && offset <= total && size <= total - offset;
}

/* Refuse anything that would escape the extraction directory. */
static bool xx_zfsf_path_safe(const char *name)
{
    return xx_archive_name_policy_ok(name, XX_NAME_LEGACY_SLASH_PARENT);
}

static void xx_zfsf_stream_free(void *pointer)
{
    XX_ARCHIVE_STREAM_FREE_BODY(xx_zfsf_stream)
}

/* Append a member, taking ownership of @p name. */
static bool xx_zfsf_add(xx_zfsf_stream *stream, const xx_zfsf_member *member)
{
    xx_zfsf_member *grown = (xx_zfsf_member *)xx_mem_realloc(stream->items, sizeof(*grown) * (stream->count + 1U));

    if (!grown) return false;
    stream->items = grown;
    stream->items[stream->count++] = *member;
    return true;
}

/* Every member is stored verbatim, so extraction is a bounded copy. */
static bool xx_zfsf_decode(Abstractformat *self, const xx_zfsf_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd)
{
    uint8_t *buffer;

    *out = NULL;
    *out_size = 0U;
    if (member->compressed_size < 0 || (uint64_t)member->compressed_size > (uint64_t)SIZE_MAX) {
        return false;
    }
    buffer = (uint8_t *)xx_mem_alloc(member->compressed_size != 0 ? (size_t)member->compressed_size : 1U);
    if (!buffer) return false;
    if (member->compressed_size != 0 && ((pd && xx_pd_is_stopped(pd)) || !xx_zfsf_read_at(self, member->data_offset, buffer, (size_t)member->compressed_size))) {
        xx_mem_free(buffer);
        return false;
    }
    *out = buffer;
    *out_size = (size_t)member->compressed_size;
    return true;
}

#define XX_ZFSF_HEADER_SIZE 0x1c
#define XX_ZFSF_ENTRY_SIZE 0x24
#define XX_ZFSF_NAME_SIZE 0x10
#define XX_ZFSF_FIRST_GROUP 0x1c
#define XX_ZFSF_MAX_GROUPS 100000

static xx_zfsf_stream *xx_zfsf_parse(Abstractformat *self, xx_pd_struct *pd)
{
    xx_zfsf_stream *stream;
    uint8_t header[XX_ZFSF_HEADER_SIZE];
    uint8_t entry[XX_ZFSF_ENTRY_SIZE];
    char name[XX_ZFSF_NAME_SIZE + 1];
    int64_t total;
    int64_t span;
    int64_t group_offset;
    int32_t group_capacity;
    int32_t remaining;
    int32_t groups_seen = 0;

    if (!self || !self->device || self->base_address < 0) return NULL;
    total = xx_io_total_size(self->device);
    if (total < self->base_address) return NULL;
    span = total - self->base_address;
    if (span < XX_ZFSF_HEADER_SIZE) return NULL;
    if (!xx_zfsf_read_at(self, self->base_address, header, sizeof(header)) || header[0] != 'Z' || header[1] != 'F' || header[2] != 'S' || header[3] != 'F' ||
        xx_data_get_u32(header + 4, 4, 0, false) != 1U || xx_data_get_u32(header + 8, 4, 0, false) != 0x10U ||
        xx_data_get_u32(header + 24, 4, 0, false) != (uint32_t)XX_ZFSF_FIRST_GROUP) {
        return NULL;
    }
    group_capacity = (int32_t)xx_data_get_u32(header + 12, 4, 0, false);
    remaining = (int32_t)xx_data_get_u32(header + 16, 4, 0, false);
    if (group_capacity <= 0 || remaining < 0) return NULL;
    /* Every entry is a distinct record in the file, so a count that cannot
     * physically fit is a rejection rather than something to clamp. */
    if ((int64_t)remaining > span / XX_ZFSF_ENTRY_SIZE) return NULL;

    stream = (xx_zfsf_stream *)xx_mem_alloc(sizeof(*stream));
    if (!stream) return NULL;
    xx_mem_zero(stream, sizeof(*stream));

    group_offset = XX_ZFSF_FIRST_GROUP;
    while (remaining > 0) {
        uint8_t link[4];
        int64_t entry_offset;
        int32_t in_group;
        int32_t i;

        if ((pd && xx_pd_is_stopped(pd)) || ++groups_seen > XX_ZFSF_MAX_GROUPS || !xx_zfsf_range_within(span, group_offset, 4) ||
            !xx_zfsf_read_at(self, self->base_address + group_offset, link, sizeof(link))) {
            goto fail;
        }
        entry_offset = group_offset + 4;
        /* The last group is partial: read only what is left. */
        in_group = group_capacity < remaining ? group_capacity : remaining;

        for (i = 0; i < in_group; ++i) {
            xx_zfsf_member member;
            int64_t data_offset;
            int64_t data_size;
            size_t length = 0U;

            if ((pd && xx_pd_is_stopped(pd)) || !xx_zfsf_range_within(span, entry_offset, XX_ZFSF_ENTRY_SIZE) ||
                !xx_zfsf_read_at(self, self->base_address + entry_offset, entry, sizeof(entry))) {
                goto fail;
            }
            data_offset = (int64_t)(int32_t)xx_data_get_u32(entry + 0x10, 4, 0, false);
            data_size = (int64_t)(int32_t)xx_data_get_u32(entry + 0x18, 4, 0, false);
            if (data_offset < 0 || data_size < 0 || !xx_zfsf_range_within(span, data_offset, data_size)) {
                goto fail;
            }
            /* The name field is fixed width and need not be terminated. */
            while (length < XX_ZFSF_NAME_SIZE && entry[length] != 0U) {
                if (entry[length] < 0x20U || entry[length] > 0x7EU) goto fail;
                name[length] = (char)entry[length];
                ++length;
            }
            name[length] = '\0';
            if (length == 0U) goto fail;

            xx_mem_zero(&member, sizeof(member));
            member.name = xx_str_dup(name);
            if (!member.name) goto fail;
            member.header_offset = self->base_address + entry_offset;
            member.header_size = XX_ZFSF_ENTRY_SIZE;
            member.data_offset = self->base_address + data_offset;
            member.compressed_size = data_size;
            member.uncompressed_size = data_size;
            if (!xx_zfsf_add(stream, &member)) {
                xx_str_free(member.name);
                goto fail;
            }
            entry_offset += XX_ZFSF_ENTRY_SIZE;
            --remaining;
        }
        if (remaining > 0) {
            group_offset = (int64_t)xx_data_get_u32(link, 4, 0, false);
            if (group_offset <= 0) goto fail;
        }
    }
    if (stream->count == 0U) goto fail;
    stream->archive_size = span;
    return stream;

fail:
    xx_zfsf_stream_free(stream);
    return NULL;
}

/* ---------------------------------------------------------- lifecycle --- */

void xx_zfsf_init(xx_zfsf *archive, xx_io_device *device, int64_t base_address)
XX_ARCHIVE_INIT_BODY(archive, device, base_address, XX_ENDIAN_LITTLE, XX_FILE_TYPE_ZFSF,
    "application/x-zfsf", "zfsf", xx_zfsf, archive->format.destroy = xx_zfsf_vtable_destroy;)

xx_zfsf *xx_zfsf_create(xx_io_device *device, int64_t base_address)
{
    xx_zfsf *archive = (xx_zfsf *)xx_mem_alloc(sizeof(*archive));

    if (!archive) return NULL;
    xx_zfsf_init(archive, device, base_address);
    return archive;
}

void xx_zfsf_destroy(xx_zfsf *archive)
XX_ARCHIVE_DESTROY_BODY(archive)

void xx_zfsf_free(xx_zfsf *archive)
XX_ARCHIVE_FREE_BODY(archive, xx_zfsf_destroy)

static void xx_zfsf_vtable_destroy(Abstractformat *self)
{
    xx_zfsf_destroy((xx_zfsf *)self);
}

/* -------------------------------------------------------------- format -- */

bool xx_zfsf_check_is_valid(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_VALID_BODY(xx_zfsf_stream, xx_zfsf_parse, xx_zfsf_stream_free)
}

bool xx_zfsf_handle_base_info(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_HANDLE_BASE_BODY(xx_zfsf, xx_zfsf_stream, xx_zfsf_parse, xx_zfsf_stream_free)
}

int64_t xx_zfsf_get_format_size(Abstractformat *self, xx_pd_struct *pd)
{
    return xx_archive_size_cached(self, pd, 0, true);
}

uint64_t xx_zfsf_get_number_of_archive_records(Abstractformat *self, xx_pd_struct *pd)
{
    if (!self || (!self->base_info_handled && !xx_format_handle_base_info(self, pd))) {
        return 0U;
    }
    return self->is_valid ? ((xx_zfsf *)self)->number_of_records : 0U;
}

/* ------------------------------------------------------------- records -- */

static bool xx_zfsf_set_record(xx_archive_record *record, const xx_zfsf_member *member)
{
    const xx_archive_record_fields fields = {
        member->name,
        member->header_offset, member->header_size, member->data_offset,
        member->compressed_size,
        (uint64_t)member->uncompressed_size,
        member->method,
        member->timestamp, 0U, member->is_folder, false
    };
    return xx_archive_record_from_fields(record, &fields, XX_RECORD_TIMESTAMP);
}

xx_archive_record_state *xx_zfsf_create_archive_records_reading(Abstractformat *self, const xx_list_s *options, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_CREATE_BODY(xx_zfsf_stream, xx_zfsf_parse, xx_zfsf_stream_free, xx_zfsf_set_record)
}

const xx_archive_record *xx_zfsf_get_current_archive_record(Abstractformat *self, xx_archive_record_state *state)
{
    return self && state && state->format == self && state->has_record ? &state->current_record : NULL;
}

bool xx_zfsf_archive_record_move_to_next(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_NEXT_BODY(xx_zfsf_stream, xx_zfsf_set_record)
}

XX_ARCHIVE_DEFINE_DECODED_UNPACK_ADAPTERS(xx_zfsf_unpack_current_archive_record_b14, xx_zfsf_stream, xx_zfsf_member, xx_zfsf_decode, xx_zfsf_path_safe)
bool xx_zfsf_unpack_current_archive_record(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    return xx_archive_unpack_decoded_legacy(self, state, &xx_zfsf_unpack_current_archive_record_b14_ops, pd);
}

void xx_zfsf_free_archive_records_reading(Abstractformat *self, xx_archive_record_state *state)
{
    (void)self;
    xx_archive_record_state_free(state);
}
