/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * PackIt archives.
 *
 *   signature, 16 bytes:  "PACKIT by MJP" CR LF SUB
 *
 * then a chain of records, each introduced by a u16 LE tag:
 *
 *   0x00ff  a member:
 *     +0x02  i32 LE size
 *     +0x06  i32 LE size again
 *     +0x0a  u16 LE DOS date
 *     +0x0c  u16 LE DOS time
 *     +0x0e  u32 LE CRC-32 register of the member bytes: zlib polynomial,
 *            start 0xFFFFFFFF, WITHOUT the final complement (so it is the
 *            bitwise NOT of the usual CRC-32). Compared on extraction.
 *     +0x12  u8 name length, then the name and an explicit NUL
 *   0xffff  end of archive
 *
 * The size is stored twice and both copies must agree: that redundancy is the
 * only per-member integrity field available before the data is read, and it is
 * what stops a plausible tag from starting a bogus member.
 *
 * Any tag that is neither of the two is a structural error rather than an end
 * of chain -- ending quietly there would silently truncate an archive whose
 * middle is damaged.
 */

#include "../../xx_archive_reader_common.h"
#include "../../xx_archive_unpack_helpers.h"
#include "../../xx_archive_reader_templates.h"
#include "../../xx_archive_name_policy.h"
#include "../../xx_format_io_helpers.h"
#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/formats/archive/packit/xx_packit.h"
#include "../../common/xx_format_options.h"

#include "xxfclib/algo/store/xx_store.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/strings/xx_string.h"
#include "xxfclib/algo/crc/xx_crc.h"

#include <stdio.h>
#include "xxfclib/data/xx_data.h"

#define XX_PACKIT_COPY_CHUNK (64 * 1024)

typedef struct xx_packit_member_s {
    char *name;
    int64_t header_offset;
    int64_t header_size;
    int64_t data_offset;
    int64_t compressed_size;
    int64_t uncompressed_size;
    uint32_t method;
    uint32_t crc32_register; /* header +0x0e */
    bool truncated;          /* payload cut off by end of file */
    uint64_t timestamp;
    bool is_folder;
} xx_packit_member;

typedef struct xx_packit_stream_s {
    xx_packit_member *items;
    size_t count;
    size_t index;
    int64_t archive_size;
} xx_packit_stream;

static void xx_packit_vtable_destroy(Abstractformat *self);

/* ------------------------------------------------------------- helpers -- */

static bool xx_packit_read_at(Abstractformat *self, int64_t offset, uint8_t *buffer, size_t size)
{
    return xx_format_read_exact_abs(self ? self->device : NULL, offset, buffer, size, SIZE_MAX);
}

static XXFC_MAYBE_UNUSED bool xx_packit_range_within(int64_t total, int64_t offset, int64_t size)
{
    return offset >= 0 && size >= 0 && offset <= total && size <= total - offset;
}

/* Refuse anything that would escape the extraction directory. */
static bool xx_packit_path_safe(const char *name)
{
    return xx_archive_name_policy_ok(name, XX_NAME_LEGACY_SLASH_PARENT);
}

static void xx_packit_stream_free(void *pointer)
{
    XX_ARCHIVE_STREAM_FREE_BODY(xx_packit_stream)
}

/* Append a member, taking ownership of @p name. */
static bool xx_packit_add(xx_packit_stream *stream, const xx_packit_member *member)
{
    xx_packit_member *grown = (xx_packit_member *)xx_mem_realloc(stream->items, sizeof(*grown) * (stream->count + 1U));

    if (!grown) return false;
    stream->items = grown;
    stream->items[stream->count++] = *member;
    return true;
}

/* Every member is stored verbatim, so extraction is a bounded copy. */
static bool xx_packit_decode(Abstractformat *self, const xx_packit_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd)
{
    uint8_t *buffer;

    *out = NULL;
    *out_size = 0U;
    if (member->compressed_size < 0 || (uint64_t)member->compressed_size > (uint64_t)SIZE_MAX) {
        return false;
    }
    buffer = (uint8_t *)xx_mem_alloc(member->compressed_size != 0 ? (size_t)member->compressed_size : 1U);
    if (!buffer) return false;
    if (member->compressed_size != 0 && ((pd && xx_pd_is_stopped(pd)) || !xx_packit_read_at(self, member->data_offset, buffer, (size_t)member->compressed_size))) {
        xx_mem_free(buffer);
        return false;
    }
    /* The stored value is the CRC-32 register before the final complement.
     * Measured: every complete member of the corpus matches; only a member
     * cut off by the end of the file does not, and that one is exempt. */
    if (!member->truncated && (xx_crc32_calc(0U, buffer, (size_t)member->compressed_size) ^ 0xFFFFFFFFU) != member->crc32_register) {
        xx_mem_free(buffer);
        xx_pd_set_error(pd, XXFC_ERR_INVALID_ARG, "PackIt member CRC-32 mismatch");
        return false;
    }
    *out = buffer;
    *out_size = (size_t)member->compressed_size;
    return true;
}

#define XX_PACKIT_SIGNATURE_SIZE 16
#define XX_PACKIT_FIXED_HEADER_SIZE 19
#define XX_PACKIT_TAG_MEMBER 0x00FFU
#define XX_PACKIT_TAG_END 0xFFFFU
#define XX_PACKIT_MAX_MEMBERS 65536

static const uint8_t XX_PACKIT_SIGNATURE[XX_PACKIT_SIGNATURE_SIZE] = {'P', 'A', 'C', 'K', 'I', 'T', ' ', 'b', 'y', ' ', 'M', 'J', 'P', 0x0DU, 0x0AU, 0x1AU};

static xx_packit_stream *xx_packit_parse(Abstractformat *self, xx_pd_struct *pd)
{
    xx_packit_stream *stream;
    uint8_t signature[XX_PACKIT_SIGNATURE_SIZE];
    uint8_t header[XX_PACKIT_FIXED_HEADER_SIZE];
    uint8_t name[256];
    int64_t total;
    int64_t span;
    int64_t offset;
    int index;
    bool terminated = false;

    if (!self || !self->device || self->base_address < 0) return NULL;
    total = xx_io_total_size(self->device);
    if (total < self->base_address) return NULL;
    span = total - self->base_address;
    if (span < XX_PACKIT_SIGNATURE_SIZE + XX_PACKIT_FIXED_HEADER_SIZE + 2) {
        return NULL;
    }
    if (!xx_packit_read_at(self, self->base_address, signature, sizeof(signature)) || xx_rt_memcmp(signature, XX_PACKIT_SIGNATURE, XX_PACKIT_SIGNATURE_SIZE) != 0) {
        return NULL;
    }

    stream = (xx_packit_stream *)xx_mem_alloc(sizeof(*stream));
    if (!stream) return NULL;
    xx_mem_zero(stream, sizeof(*stream));

    offset = XX_PACKIT_SIGNATURE_SIZE;
    for (index = 0; index < XX_PACKIT_MAX_MEMBERS; ++index) {
        uint8_t tag_bytes[2];
        uint16_t tag;
        xx_packit_member member;
        int64_t size;
        int64_t size_copy;
        int64_t name_offset;
        size_t name_length;
        size_t i;

        if (pd && xx_pd_is_stopped(pd)) goto fail;
        if (offset + 2 > span) break;
        if (!xx_packit_read_at(self, self->base_address + offset, tag_bytes, 2U)) {
            goto fail;
        }
        tag = xx_data_get_u16(tag_bytes, 2, 0, false);
        if (tag == XX_PACKIT_TAG_END) {
            offset += 2;
            terminated = true;
            break;
        }
        /* Not the end, and not a member: the chain is damaged. Stopping
         * quietly here would silently drop everything after it. */
        if (tag != XX_PACKIT_TAG_MEMBER) goto fail;

        if (offset + XX_PACKIT_FIXED_HEADER_SIZE > span) break;
        if (!xx_packit_read_at(self, self->base_address + offset, header, sizeof(header))) {
            goto fail;
        }
        size = (int64_t)(int32_t)xx_data_get_u32(header + 2, 4, 0, false);
        size_copy = (int64_t)(int32_t)xx_data_get_u32(header + 6, 4, 0, false);
        /* Both copies must agree. */
        if (size < 0 || size_copy < 0 || size != size_copy) goto fail;
        name_length = header[18];
        if (name_length == 0U) goto fail;

        name_offset = offset + XX_PACKIT_FIXED_HEADER_SIZE;
        if (name_offset + (int64_t)name_length + 1 > span) break;
        if (!xx_packit_read_at(self, self->base_address + name_offset, name, name_length + 1U)) {
            goto fail;
        }
        /* The name is followed by an explicit NUL; anything else means the
         * record is not laid out as the format says. */
        if (name[name_length] != 0U) goto fail;
        for (i = 0U; i < name_length; ++i) {
            if (name[i] < 0x20U || name[i] > 0x7EU) goto fail;
        }
        name[name_length] = '\0';

        xx_mem_zero(&member, sizeof(member));
        member.name = xx_str_dup((const char *)name);
        if (!member.name) goto fail;
        member.header_offset = self->base_address + offset;
        member.header_size = XX_PACKIT_FIXED_HEADER_SIZE + (int64_t)name_length + 1;
        member.data_offset = self->base_address + name_offset + (int64_t)name_length + 1;
        member.timestamp = (uint64_t)xx_data_get_u16(header + 10, 2, 0, false) | ((uint64_t)xx_data_get_u16(header + 12, 2, 0, false) << 16);
        member.crc32_register = xx_data_get_u32(header + 14, 4, 0, false);

        if (name_offset + (int64_t)name_length + 1 + size > span) {
            /* Cut off by the end of the file. The reference publishes what
             * survives and reports the archive damaged, so the member is
             * clamped to the bytes actually present and the chain stops. Its
             * stored CRC cannot match (measured: the one corpus member whose
             * CRC differs is exactly such a cut-off tail), so the member is
             * marked and the comparison is skipped for it - the published
             * behaviour for a cut-off archive stays what it was. */
            int64_t available = span - (name_offset + (int64_t)name_length + 1);
            if (available <= 0) {
                xx_str_free(member.name);
                break;
            }
            member.compressed_size = available;
            member.uncompressed_size = available;
            member.truncated = true;
            if (!xx_packit_add(stream, &member)) {
                xx_str_free(member.name);
                goto fail;
            }
            offset = span;
            break;
        }
        member.compressed_size = size;
        member.uncompressed_size = size;
        if (!xx_packit_add(stream, &member)) {
            xx_str_free(member.name);
            goto fail;
        }
        offset = name_offset + (int64_t)name_length + 1 + size;
    }
    (void)terminated;
    if (stream->count == 0U) goto fail;
    stream->archive_size = offset < span ? offset : span;
    return stream;

fail:
    xx_packit_stream_free(stream);
    return NULL;
}

/* ---------------------------------------------------------- lifecycle --- */

void xx_packit_init(xx_packit *archive, xx_io_device *device, int64_t base_address)
XX_ARCHIVE_INIT_BODY(archive, device, base_address, XX_ENDIAN_LITTLE, XX_FILE_TYPE_PACKIT,
    "application/x-packit", "pit", xx_packit, archive->format.destroy = xx_packit_vtable_destroy;)

xx_packit *xx_packit_create(xx_io_device *device, int64_t base_address)
XX_ARCHIVE_CREATE_EARLY_BODY(xx_packit, archive, xx_packit_init, device, base_address)

void xx_packit_destroy(xx_packit *archive)
XX_ARCHIVE_DESTROY_BODY(archive)

void xx_packit_free(xx_packit *archive)
XX_ARCHIVE_FREE_BODY(archive, xx_packit_destroy)

static void xx_packit_vtable_destroy(Abstractformat *self)
{
    xx_packit_destroy((xx_packit *)self);
}

/* -------------------------------------------------------------- format -- */

bool xx_packit_check_is_valid(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_VALID_BODY(xx_packit_stream, xx_packit_parse, xx_packit_stream_free)
}

bool xx_packit_handle_base_info(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_HANDLE_BASE_BODY(xx_packit, xx_packit_stream, xx_packit_parse, xx_packit_stream_free)
}

int64_t xx_packit_get_format_size(Abstractformat *self, xx_pd_struct *pd)
{
    return xx_archive_size_cached(self, pd, 0, true);
}

uint64_t xx_packit_get_number_of_archive_records(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_COUNT_CACHED_BODY(self, pd, ((xx_packit *)self)->number_of_records, true)
}

/* ------------------------------------------------------------- records -- */

static bool xx_packit_set_record(xx_archive_record *record, const xx_packit_member *member)
{
    xx_archive_record_cleanup(record);
    xx_archive_record_init(record);
    record->header_offset = member->header_offset;
    record->header_size = member->header_size;
    record->data_offset = member->data_offset;
    record->compressed_size = member->compressed_size;
    return xx_archive_record_set_original_name(record, member->name) &&
           xx_archive_record_set_meta_u64(record, XX_META_ID_COMPRESSED_SIZE, (uint64_t)member->compressed_size) &&
           xx_archive_record_set_meta_u64(record, XX_META_ID_UNCOMPRESSED_SIZE, (uint64_t)member->uncompressed_size) &&
           xx_archive_record_set_meta_u64(record, XX_META_ID_COMPRESSION_METHOD, member->method) &&
           xx_archive_record_set_meta_u64(record, XX_META_ID_TIMESTAMP, member->timestamp) &&
           /* Also the DOS words: the listing reads TIMESTAMP as Unix seconds. On real
            * samples this stamp holds the TIME in the high half and the DATE in the
            * low half (the reverse of the usual packing), so they are taken that way. */
           xx_archive_record_set_meta_u64(record, XX_META_ID_LAST_MOD_DATE, member->timestamp & 0xFFFFU) &&
           xx_archive_record_set_meta_u64(record, XX_META_ID_LAST_MOD_TIME, (member->timestamp >> 16) & 0xFFFFU) &&
           xx_archive_record_set_meta_bool(record, XX_META_ID_IS_FOLDER, member->is_folder) && xx_archive_record_set_meta_bool(record, XX_META_ID_IS_ENCRYPTED, false);
}

xx_archive_record_state *xx_packit_create_archive_records_reading(Abstractformat *self, const xx_list_s *options, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_CREATE_BODY(xx_packit_stream, xx_packit_parse, xx_packit_stream_free, xx_packit_set_record)
}

const xx_archive_record *xx_packit_get_current_archive_record(Abstractformat *self, xx_archive_record_state *state)
{
    return self && state && state->format == self && state->has_record ? &state->current_record : NULL;
}

bool xx_packit_archive_record_move_to_next(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_NEXT_BODY(xx_packit_stream, xx_packit_set_record)
}

XX_ARCHIVE_DEFINE_DECODED_UNPACK_ADAPTERS(xx_packit_unpack, xx_packit_stream, xx_packit_member, xx_packit_decode, xx_packit_path_safe)
bool xx_packit_unpack_current_archive_record(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    return xx_archive_unpack_decoded_legacy(self, state, &xx_packit_unpack_ops, pd);
}

void xx_packit_free_archive_records_reading(Abstractformat *self, xx_archive_record_state *state)
{
    (void)self;
    xx_archive_record_state_free(state);
}
