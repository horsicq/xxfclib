/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * MARC archives.
 *
 *   header, 12 bytes:  "MARC" | u32 LE version (3) | i32 LE entry count
 *   directory:         entry count records of 0x44 bytes each
 *     0x00  name, 56 bytes, NUL terminated
 *     0x38  i32 LE size
 *     0x3c  u32 LE CRC-32 (zlib) of the member bytes; 0 for an empty member
 *     0x40  i32 LE offset
 *
 * Every member is stored verbatim. Two rules do the identification work
 * together: a name is never empty, and the 56-byte field must contain its own
 * terminator. Without both, four magic bytes and a plausible count would be
 * enough for a stray "MARC" to parse as a directory.
 */

#include "../../xx_archive_reader_common.h"
#include "../../xx_archive_unpack_helpers.h"
#include "../../xx_archive_reader_templates.h"
#include "../../xx_archive_record_helpers.h"
#include "../../xx_archive_name_policy.h"
#include "../../xx_format_io_helpers.h"
#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/algo/crc/xx_crc.h"
#include "xxfclib/formats/archive/marc/xx_marc.h"
#include "../../common/xx_format_options.h"

#include "xxfclib/algo/store/xx_store.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/strings/xx_string.h"

#include <stdio.h>
#include "xxfclib/data/xx_data.h"

#define XX_MARC_COPY_CHUNK (64 * 1024)

typedef struct xx_marc_member_s {
    char *name;
    int64_t header_offset;
    int64_t header_size;
    int64_t data_offset;
    int64_t compressed_size;
    int64_t uncompressed_size;
    uint32_t method;
    uint32_t crc32; /* directory entry +0x3c */
    uint64_t timestamp;
    bool is_folder;
} xx_marc_member;

typedef struct xx_marc_stream_s {
    xx_marc_member *items;
    size_t count;
    size_t index;
    int64_t archive_size;
} xx_marc_stream;

static void xx_marc_vtable_destroy(Abstractformat *self);

/* ------------------------------------------------------------- helpers -- */

static bool xx_marc_read_at(Abstractformat *self, int64_t offset, uint8_t *buffer, size_t size)
{
    return xx_format_read_exact_abs(self ? self->device : NULL, offset, buffer, size, SIZE_MAX);
}

static bool xx_marc_range_within(int64_t total, int64_t offset, int64_t size)
{
    return offset >= 0 && size >= 0 && offset <= total && size <= total - offset;
}

/* Refuse anything that would escape the extraction directory. */
static bool xx_marc_path_safe(const char *name)
{
    return xx_archive_name_policy_ok(name, XX_NAME_LEGACY_SLASH_PARENT);
}

static void xx_marc_stream_free(void *pointer)
{
    XX_ARCHIVE_STREAM_FREE_BODY(xx_marc_stream)
}

/* Append a member, taking ownership of @p name. */
static bool xx_marc_add(xx_marc_stream *stream, const xx_marc_member *member)
{
    xx_marc_member *grown = (xx_marc_member *)xx_mem_realloc(stream->items, sizeof(*grown) * (stream->count + 1U));

    if (!grown) return false;
    stream->items = grown;
    stream->items[stream->count++] = *member;
    return true;
}

/* Every member is stored verbatim, so extraction is a bounded copy. */
static bool xx_marc_decode(Abstractformat *self, const xx_marc_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd)
{
    uint8_t *buffer;

    *out = NULL;
    *out_size = 0U;
    if (member->compressed_size < 0 || (uint64_t)member->compressed_size > (uint64_t)SIZE_MAX) {
        return false;
    }
    buffer = (uint8_t *)xx_mem_alloc(member->compressed_size != 0 ? (size_t)member->compressed_size : 1U);
    if (!buffer) return false;
    if (member->compressed_size != 0 && ((pd && xx_pd_is_stopped(pd)) || !xx_marc_read_at(self, member->data_offset, buffer, (size_t)member->compressed_size))) {
        xx_mem_free(buffer);
        return false;
    }
    /* Directory entry +0x3c: the zlib CRC-32 (start 0) of the member bytes.
     * Measured: 1441 of 1441 members of the corpus match, the 23 empty ones
     * with a stored 0, which is also what the CRC of no bytes is. */
    if (xx_crc32_calc(0U, buffer, (size_t)member->compressed_size) != member->crc32) {
        xx_mem_free(buffer);
        xx_pd_set_error(pd, XXFC_ERR_INVALID_ARG, "MARC member CRC-32 mismatch");
        return false;
    }
    *out = buffer;
    *out_size = (size_t)member->compressed_size;
    return true;
}

#define XX_MARC_HEADER_SIZE 12
#define XX_MARC_ENTRY_SIZE 0x44
#define XX_MARC_NAME_SIZE 56
#define XX_MARC_VERSION 3U
#define XX_MARC_MAX_ENTRIES 1000000

static xx_marc_stream *xx_marc_parse(Abstractformat *self, xx_pd_struct *pd)
{
    xx_marc_stream *stream;
    uint8_t header[XX_MARC_HEADER_SIZE];
    uint8_t *directory = NULL;
    int64_t total;
    int64_t span;
    int64_t directory_size;
    int64_t data_start;
    int32_t count;
    int32_t index;

    if (!self || !self->device || self->base_address < 0) return NULL;
    total = xx_io_total_size(self->device);
    if (total < self->base_address) return NULL;
    span = total - self->base_address;
    if (span < XX_MARC_HEADER_SIZE + XX_MARC_ENTRY_SIZE) return NULL;
    if (!xx_marc_read_at(self, self->base_address, header, sizeof(header)) || header[0] != 'M' || header[1] != 'A' || header[2] != 'R' || header[3] != 'C' ||
        xx_data_get_u32(header + 4, 4, 0, false) != XX_MARC_VERSION) {
        return NULL;
    }
    count = (int32_t)xx_data_get_u32(header + 8, 4, 0, false);
    if (count < 1 || count > XX_MARC_MAX_ENTRIES) return NULL;
    directory_size = (int64_t)count * XX_MARC_ENTRY_SIZE;
    if (XX_MARC_HEADER_SIZE + directory_size > span) return NULL;

    directory = (uint8_t *)xx_mem_alloc((size_t)directory_size);
    if (!directory || !xx_marc_read_at(self, self->base_address + XX_MARC_HEADER_SIZE, directory, (size_t)directory_size)) {
        xx_mem_free(directory);
        return NULL;
    }
    stream = (xx_marc_stream *)xx_mem_alloc(sizeof(*stream));
    if (!stream) {
        xx_mem_free(directory);
        return NULL;
    }
    xx_mem_zero(stream, sizeof(*stream));
    data_start = XX_MARC_HEADER_SIZE + directory_size;

    for (index = 0; index < count; ++index) {
        const uint8_t *entry = directory + ((size_t)index * XX_MARC_ENTRY_SIZE);
        xx_marc_member member;
        int64_t size;
        int64_t offset;
        size_t length = 0U;
        bool terminated = false;

        if (pd && xx_pd_is_stopped(pd)) goto fail;
        /* A name is never empty, and must terminate inside its own field. */
        if (entry[0] == 0U) goto fail;
        while (length < XX_MARC_NAME_SIZE) {
            if (entry[length] == 0U) {
                terminated = true;
                break;
            }
            ++length;
        }
        if (!terminated) goto fail;

        size = (int64_t)(int32_t)xx_data_get_u32(entry + 0x38, 4, 0, false);
        offset = (int64_t)(int32_t)xx_data_get_u32(entry + 0x40, 4, 0, false);
        if (size < 0 || offset < data_start || !xx_marc_range_within(span, offset, size)) {
            goto fail;
        }

        xx_mem_zero(&member, sizeof(member));
        member.name = xx_str_dup((const char *)entry);
        if (!member.name) goto fail;
        member.header_offset = self->base_address + XX_MARC_HEADER_SIZE + (int64_t)index * XX_MARC_ENTRY_SIZE;
        member.header_size = XX_MARC_ENTRY_SIZE;
        member.data_offset = self->base_address + offset;
        member.compressed_size = size;
        member.uncompressed_size = size;
        member.crc32 = xx_data_get_u32(entry + 0x3c, 4, 0, false);
        if (!xx_marc_add(stream, &member)) {
            xx_str_free(member.name);
            goto fail;
        }
    }
    xx_mem_free(directory);
    stream->archive_size = span;
    return stream;

fail:
    xx_mem_free(directory);
    xx_marc_stream_free(stream);
    return NULL;
}

/* ---------------------------------------------------------- lifecycle --- */

void xx_marc_init(xx_marc *archive, xx_io_device *device, int64_t base_address)
XX_ARCHIVE_INIT_BODY(archive, device, base_address, XX_ENDIAN_LITTLE, XX_FILE_TYPE_MARC,
    "application/x-marc", "marc", xx_marc, archive->format.destroy = xx_marc_vtable_destroy;)

xx_marc *xx_marc_create(xx_io_device *device, int64_t base_address)
XX_ARCHIVE_CREATE_EARLY_BODY(xx_marc, archive, xx_marc_init, device, base_address)

void xx_marc_destroy(xx_marc *archive)
XX_ARCHIVE_DESTROY_BODY(archive)

void xx_marc_free(xx_marc *archive)
XX_ARCHIVE_FREE_BODY(archive, xx_marc_destroy)

static void xx_marc_vtable_destroy(Abstractformat *self)
{
    xx_marc_destroy((xx_marc *)self);
}

/* -------------------------------------------------------------- format -- */

bool xx_marc_check_is_valid(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_VALID_BODY(xx_marc_stream, xx_marc_parse, xx_marc_stream_free)
}

bool xx_marc_handle_base_info(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_HANDLE_BASE_BODY(xx_marc, xx_marc_stream, xx_marc_parse, xx_marc_stream_free)
}

int64_t xx_marc_get_format_size(Abstractformat *self, xx_pd_struct *pd)
{
    return xx_archive_size_cached(self, pd, 0, true);
}

uint64_t xx_marc_get_number_of_archive_records(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_COUNT_CACHED_BODY(self, pd, ((xx_marc *)self)->number_of_records, true)
}

/* ------------------------------------------------------------- records -- */

static bool xx_marc_set_record(xx_archive_record *record, const xx_marc_member *member)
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

xx_archive_record_state *xx_marc_create_archive_records_reading(Abstractformat *self, const xx_list_s *options, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_CREATE_BODY(xx_marc_stream, xx_marc_parse, xx_marc_stream_free, xx_marc_set_record)
}

const xx_archive_record *xx_marc_get_current_archive_record(Abstractformat *self, xx_archive_record_state *state)
{
    return self && state && state->format == self && state->has_record ? &state->current_record : NULL;
}

bool xx_marc_archive_record_move_to_next(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_NEXT_BODY(xx_marc_stream, xx_marc_set_record)
}

XX_ARCHIVE_DEFINE_DECODED_UNPACK_ADAPTERS(xx_marc_unpack, xx_marc_stream, xx_marc_member, xx_marc_decode, xx_marc_path_safe)
bool xx_marc_unpack_current_archive_record(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    return xx_archive_unpack_decoded_legacy(self, state, &xx_marc_unpack_ops, pd);
}

void xx_marc_free_archive_records_reading(Abstractformat *self, xx_archive_record_state *state)
{
    (void)self;
    xx_archive_record_state_free(state);
}
