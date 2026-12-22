/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * EA BIGF and BIG4 archives.
 *
 *   0..3    "BIGF" or "BIG4"
 *   4..7    total size (little endian), unused here
 *   8..11   u32 BE member count
 *   12..15  header size, unused here
 *
 * then one entry per member:
 *
 *   u32 BE data offset | u32 BE data size | NUL-terminated name
 *
 * Entries are variable length because the name is inline, so the directory is
 * walked in order rather than indexed.
 *
 * Some writers emit a final entry whose offset and size are both 0xCDCDCDCD --
 * uninitialised-memory filler that stands in for a member rather than being
 * one. It is recognised and stops the walk; treating it as a member would
 * invent a 3.4 GB entry out of padding.
 *
 * EA's APT user-interface packages (FIFA "screens"/"components" .big files)
 * end with a wildcard entry such as "*.wav" whose size is 0xFFFFFFFF and whose
 * offset is the end of the archive. It is skipped the same way.
 */

#include "../../xx_archive_reader_common.h"
#include "../../xx_archive_unpack_helpers.h"
#include "../../xx_archive_reader_templates.h"
#include "../../xx_archive_name_policy.h"
#include "../../xx_format_io_helpers.h"
#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/formats/game/bigf/xx_bigf.h"
#include "../../common/xx_format_options.h"

#include "xxfclib/algo/store/xx_store.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/strings/xx_string.h"

#include <stdio.h>
#include "xxfclib/data/xx_data.h"

#define XX_BIGF_COPY_CHUNK (64 * 1024)

typedef struct xx_bigf_member_s {
    char *name;
    char *stored_name;
    int64_t header_offset;
    int64_t header_size;
    int64_t data_offset;
    int64_t compressed_size;
    int64_t uncompressed_size;
    uint32_t method;
    uint64_t timestamp;
    bool is_folder;
} xx_bigf_member;

typedef struct xx_bigf_stream_s {
    xx_bigf_member *items;
    size_t count;
    size_t index;
    int64_t archive_size;
} xx_bigf_stream;

static void xx_bigf_vtable_destroy(Abstractformat *self);

/* ------------------------------------------------------------- helpers -- */

static bool xx_bigf_read_at(Abstractformat *self, int64_t offset, uint8_t *buffer, size_t size)
{
    return xx_format_read_exact_abs(self ? self->device : NULL, offset, buffer, size, SIZE_MAX);
}

static bool xx_bigf_range_within(int64_t total, int64_t offset, int64_t size)
{
    return offset >= 0 && size >= 0 && offset <= total && size <= total - offset;
}

/* Refuse anything that would escape the extraction directory. */
static bool xx_bigf_path_safe(const char *name)
{
    return xx_archive_name_policy_ok(name, XX_NAME_LEGACY_SLASH_PARENT);
}

static void xx_bigf_stream_free(void *pointer)
{
    xx_bigf_stream *stream = (xx_bigf_stream *)pointer;
    size_t index;

    if (!stream) return;
    for (index = 0U; index < stream->count; ++index) {
        xx_str_free(stream->items[index].name);
        if (stream->items[index].stored_name) xx_str_free(stream->items[index].stored_name);
    }
    xx_mem_free(stream->items);
    xx_mem_free(stream);
}

/* Append a member, taking ownership of @p name. */
static bool xx_bigf_add(xx_bigf_stream *stream, const xx_bigf_member *member)
{
    xx_bigf_member *grown = (xx_bigf_member *)xx_mem_realloc(stream->items, sizeof(*grown) * (stream->count + 1U));

    if (!grown) return false;
    stream->items = grown;
    stream->items[stream->count++] = *member;
    return true;
}

/* Every member is stored verbatim, so extraction is a bounded copy. */
static bool xx_bigf_decode(Abstractformat *self, const xx_bigf_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd)
{
    uint8_t *buffer;

    *out = NULL;
    *out_size = 0U;
    if (member->compressed_size < 0 || (uint64_t)member->compressed_size > (uint64_t)SIZE_MAX) {
        return false;
    }
    buffer = (uint8_t *)xx_mem_alloc(member->compressed_size != 0 ? (size_t)member->compressed_size : 1U);
    if (!buffer) return false;
    if (member->compressed_size != 0 && ((pd && xx_pd_is_stopped(pd)) || !xx_bigf_read_at(self, member->data_offset, buffer, (size_t)member->compressed_size))) {
        xx_mem_free(buffer);
        return false;
    }
    *out = buffer;
    *out_size = (size_t)member->compressed_size;
    return true;
}

#define XX_BIGF_HEADER_SIZE 16
#define XX_BIGF_ENTRY_FIXED 8
#define XX_BIGF_SENTINEL 0xCDCDCDCDU
#define XX_BIGF_PLACEHOLDER_SIZE 0xFFFFFFFFU
#define XX_BIGF_MAX_MEMBERS 100000
#define XX_BIGF_MAX_NAME 4096

static xx_bigf_stream *xx_bigf_parse(Abstractformat *self, xx_pd_struct *pd)
{
    xx_bigf_stream *stream;
    uint8_t header[XX_BIGF_HEADER_SIZE];
    uint8_t entry[XX_BIGF_ENTRY_FIXED];
    int64_t total;
    int64_t span;
    int64_t offset;
    int64_t count;
    int64_t index;
    bool unnamed = false;

    if (!self || !self->device || self->base_address < 0) return NULL;
    total = xx_io_total_size(self->device);
    if (total < self->base_address) return NULL;
    span = total - self->base_address;
    if (span < XX_BIGF_HEADER_SIZE) return NULL;
    if (!xx_bigf_read_at(self, self->base_address, header, sizeof(header)) || header[0] != 'B' || header[1] != 'I' || header[2] != 'G' ||
        (header[3] != 'F' && header[3] != '4')) {
        return NULL;
    }
    count = (int64_t)(int32_t)xx_data_get_u32(header + 8, 4, 0, true);
    if (count <= 0 || count > XX_BIGF_MAX_MEMBERS) return NULL;

    stream = (xx_bigf_stream *)xx_mem_alloc(sizeof(*stream));
    if (!stream) return NULL;
    xx_mem_zero(stream, sizeof(*stream));

    offset = XX_BIGF_HEADER_SIZE;
    for (index = 0; index < count; ++index) {
        xx_bigf_member member;
        char *name;
        size_t name_length = 0U;
        int64_t data_offset;
        int64_t data_size;
        int64_t entry_offset = offset;
        bool placeholder;

        if (pd && xx_pd_is_stopped(pd)) goto fail;
        if (!xx_bigf_range_within(span, offset, XX_BIGF_ENTRY_FIXED) || !xx_bigf_read_at(self, self->base_address + offset, entry, sizeof(entry))) {
            goto fail;
        }
        offset += XX_BIGF_ENTRY_FIXED;

        /* Uninitialised-memory filler standing in for the last entry. */
        if (index == count - 1 && xx_data_get_u32(entry, 4, 0, false) == XX_BIGF_SENTINEL && xx_data_get_u32(entry + 4, 4, 0, false) == XX_BIGF_SENTINEL) {
            break;
        }

        data_offset = (int64_t)(int32_t)xx_data_get_u32(entry, 4, 0, true);
        data_size = (int64_t)(int32_t)xx_data_get_u32(entry + 4, 4, 0, true);
        /* EA APT UI packages end the directory with a wildcard entry ("*.wav")
         * whose size is 0xFFFFFFFF and whose offset is the archive end: a
         * placeholder for streamed audio, not a member. */
        placeholder = index == count - 1 && xx_data_get_u32(entry + 4, 4, 0, true) == XX_BIGF_PLACEHOLDER_SIZE &&
                      (int64_t)xx_data_get_u32(entry, 4, 0, true) == span;
        if (!placeholder && (data_offset < 0 || data_size < 0)) goto fail;

        /* The name is inline and NUL terminated, so its length is only known
         * by reading it. */
        name = (char *)xx_mem_alloc(XX_BIGF_MAX_NAME + 1U);
        if (!name) goto fail;
        for (;;) {
            uint8_t byte;
            if (name_length > XX_BIGF_MAX_NAME || offset >= span || !xx_bigf_read_at(self, self->base_address + offset, &byte, 1U)) {
                xx_str_free(name);
                goto fail;
            }
            ++offset;
            if (byte == 0U) break;
            if (byte < 0x20U || byte > 0x7EU) {
                xx_str_free(name);
                goto fail;
            }
            name[name_length++] = (char)byte;
        }
        name[name_length] = '\0';
        if (placeholder) {
            xx_str_free(name);
            break;
        }
        if (!xx_bigf_range_within(span, data_offset, data_size)) {
            xx_str_free(name);
            goto fail;
        }

        xx_mem_zero(&member, sizeof(member));
        member.name = name;
        member.header_offset = self->base_address + entry_offset;
        member.header_size = offset - entry_offset;
        member.data_offset = self->base_address + data_offset;
        member.compressed_size = data_size;
        member.uncompressed_size = data_size;
        if (!xx_bigf_add(stream, &member)) {
            xx_str_free(name);
            goto fail;
        }
        if (name_length == 0U) unnamed = true;
    }
    if (stream->count == 0U) goto fail;
    if (unnamed) {
        uint32_t first_data = xx_data_get_u32(header + 12, 4, 0, true);
        /* Nameless mask libraries use the same directory grammar. Keep all
         * payloads beyond the full directory. The archive length field is
         * informational: some writers leave the final member's size there. */
        if ((uint64_t)span > UINT32_MAX || first_data < (uint64_t)offset || first_data > (uint64_t)span) goto fail;
        for (index = 0; index < (int64_t)stream->count; ++index) {
            xx_bigf_member *member = &stream->items[index];
            char prefix[24];
            if (member->compressed_size && member->data_offset - self->base_address < first_data) goto fail;
            xx_rt_snprintf(prefix, sizeof(prefix), "%06u-", (unsigned int)index);
            member->stored_name = member->name;
            member->name = xx_str_concat(prefix, member->stored_name[0] ? member->stored_name : "member.bin");
            if (!member->name) goto fail;
        }
    }
    stream->archive_size = span;
    return stream;

fail:
    xx_bigf_stream_free(stream);
    return NULL;
}

/* ---------------------------------------------------------- lifecycle --- */

void xx_bigf_init(xx_bigf *archive, xx_io_device *device, int64_t base_address)
XX_ARCHIVE_INIT_BODY(archive, device, base_address, XX_ENDIAN_BIG, XX_FILE_TYPE_BIGF,
    "application/x-ea-big", "big", xx_bigf, archive->format.destroy = xx_bigf_vtable_destroy;)

xx_bigf *xx_bigf_create(xx_io_device *device, int64_t base_address)
XX_ARCHIVE_CREATE_EARLY_BODY(xx_bigf, archive, xx_bigf_init, device, base_address)

void xx_bigf_destroy(xx_bigf *archive)
XX_ARCHIVE_DESTROY_BODY(archive)

void xx_bigf_free(xx_bigf *archive)
{
    if (!archive) return;
    xx_bigf_destroy(archive);
    xx_mem_free(archive);
}

static void xx_bigf_vtable_destroy(Abstractformat *self)
{
    xx_bigf_destroy((xx_bigf *)self);
}

/* -------------------------------------------------------------- format -- */

bool xx_bigf_check_is_valid(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_VALID_BODY(xx_bigf_stream, xx_bigf_parse, xx_bigf_stream_free)
}

bool xx_bigf_handle_base_info(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_HANDLE_BASE_BODY(xx_bigf, xx_bigf_stream, xx_bigf_parse, xx_bigf_stream_free)
}

int64_t xx_bigf_get_format_size(Abstractformat *self, xx_pd_struct *pd)
{
    return xx_archive_size_cached(self, pd, 0, true);
}

uint64_t xx_bigf_get_number_of_archive_records(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_COUNT_CACHED_BODY(self, pd, ((xx_bigf *)self)->number_of_records, true)
}

/* ------------------------------------------------------------- records -- */

static bool xx_bigf_set_record(xx_archive_record *record, const xx_bigf_member *member)
{
    xx_archive_record_cleanup(record);
    xx_archive_record_init(record);
    record->header_offset = member->header_offset;
    record->header_size = member->header_size;
    record->data_offset = member->data_offset;
    record->compressed_size = member->compressed_size;
    return xx_archive_record_set_original_name(record, member->name) &&
           (!member->stored_name || xx_archive_record_set_meta_str(record, XX_META_ID_COMMENT, member->stored_name[0] ? member->stored_name : "Unnamed BIGF member")) &&
           xx_archive_record_set_meta_u64(record, XX_META_ID_COMPRESSED_SIZE, (uint64_t)member->compressed_size) &&
           xx_archive_record_set_meta_u64(record, XX_META_ID_UNCOMPRESSED_SIZE, (uint64_t)member->uncompressed_size) &&
           xx_archive_record_set_meta_u64(record, XX_META_ID_COMPRESSION_METHOD, member->method) &&
           xx_archive_record_set_meta_u64(record, XX_META_ID_TIMESTAMP, member->timestamp) &&
           xx_archive_record_set_meta_bool(record, XX_META_ID_IS_FOLDER, member->is_folder) && xx_archive_record_set_meta_bool(record, XX_META_ID_IS_ENCRYPTED, false);
}

xx_archive_record_state *xx_bigf_create_archive_records_reading(Abstractformat *self, const xx_list_s *options, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_CREATE_BODY(xx_bigf_stream, xx_bigf_parse, xx_bigf_stream_free, xx_bigf_set_record)
}

const xx_archive_record *xx_bigf_get_current_archive_record(Abstractformat *self, xx_archive_record_state *state)
{
    return self && state && state->format == self && state->has_record ? &state->current_record : NULL;
}

bool xx_bigf_archive_record_move_to_next(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_NEXT_BODY(xx_bigf_stream, xx_bigf_set_record)
}

XX_ARCHIVE_DEFINE_DECODED_UNPACK_ADAPTERS(xx_bigf_unpack, xx_bigf_stream, xx_bigf_member, xx_bigf_decode, xx_bigf_path_safe)
bool xx_bigf_unpack_current_archive_record(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    return xx_archive_unpack_decoded_legacy(self, state, &xx_bigf_unpack_ops, pd);
}

void xx_bigf_free_archive_records_reading(Abstractformat *self, xx_archive_record_state *state)
{
    (void)self;
    xx_archive_record_state_free(state);
}
