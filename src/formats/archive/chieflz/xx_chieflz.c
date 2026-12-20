/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * ChiefLZ "Single" archives.
 *
 *   header, 0x101 bytes at offset 0:
 *     0x00  u8       8, the length of the magic that follows
 *     0x01  8 bytes  "aChiefM#"
 *     0x09  2 bytes  unconstrained
 *     0x0b  u32 LE   uncompressed size of the member
 *     0x0f  4 bytes  unconstrained
 *     0x13  u16 LE   DOS date
 *     0x15  u16 LE   DOS time
 *     0x17  4 bytes  unconstrained
 *     0x1b  u32 LE   CRC-32 (zlib) of the decoded bytes; compared after decode
 *     0x28  u8       name length, then that many name bytes
 *     0xad  u8       compression method; only 4 is defined
 *     ...   padding to 0x101
 *
 *   payload: 0x101 to end-of-file, one ChiefLZ method 4 stream
 *     (MSB-first adaptive Huffman over a 629 symbol alphabet plus LZ77).
 *
 * The container holds exactly one member and stores no compressed length:
 * the payload simply runs to end-of-file. The plaintext length in the header
 * is therefore the only figure the decoder can be held to, which is why
 * decode insists the codec produce exactly that many bytes.
 */

#include "../../xx_archive_reader_common.h"
#include "../../xx_archive_unpack_helpers.h"
#include "../../xx_archive_reader_templates.h"
#include "../../xx_archive_name_policy.h"
#include "../../xx_format_io_helpers.h"
#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/formats/archive/chieflz/xx_chieflz.h"
#include "../../common/xx_format_options.h"

#include "xxfclib/algo/store/xx_store.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/strings/xx_string.h"
#include "xxfclib/algo/chieflz/xx_chieflz.h"
#include "xxfclib/algo/crc/xx_crc.h"

#include <stdio.h>
#include "xxfclib/data/xx_data.h"

#define XX_CHIEFLZ_COPY_CHUNK (64 * 1024)

typedef struct xx_chieflz_member_s {
    char *name;
    int64_t header_offset;
    int64_t header_size;
    int64_t data_offset;
    int64_t compressed_size;
    int64_t uncompressed_size;
    uint32_t method;
    uint32_t crc32; /* header +0x1b */
    uint64_t timestamp;
    bool is_folder;
} xx_chieflz_member;

typedef struct xx_chieflz_stream_s {
    xx_chieflz_member *items;
    size_t count;
    size_t index;
    int64_t archive_size;
} xx_chieflz_stream;

static void xx_chieflz_vtable_destroy(Abstractformat *self);

/* ------------------------------------------------------------- helpers -- */

static bool xx_chieflz_read_at(Abstractformat *self, int64_t offset, uint8_t *buffer, size_t size)
{
    return xx_format_read_exact_abs(self ? self->device : NULL, offset, buffer, size, SIZE_MAX);
}

static bool xx_chieflz_range_within(int64_t total, int64_t offset, int64_t size)
{
    return offset >= 0 && size >= 0 && offset <= total && size <= total - offset;
}

/* Refuse anything that would escape the extraction directory. */
static bool xx_chieflz_path_safe(const char *name)
{
    return xx_archive_name_policy_ok(name, XX_NAME_LEGACY_SLASH_PARENT);
}

static void xx_chieflz_stream_free(void *pointer)
{
    XX_ARCHIVE_STREAM_FREE_BODY(xx_chieflz_stream)
}

/* Append a member, taking ownership of @p name. */
static bool xx_chieflz_add(xx_chieflz_stream *stream, const xx_chieflz_member *member)
{
    xx_chieflz_member *grown = (xx_chieflz_member *)xx_mem_realloc(stream->items, sizeof(*grown) * (stream->count + 1U));

    if (!grown) return false;
    stream->items = grown;
    stream->items[stream->count++] = *member;
    return true;
}

#define XX_CHIEFLZ_FALLBACK_NAME "data"
#define XX_CHIEFLZ_HEADER_SIZE 0x101
#define XX_CHIEFLZ_NAME_OFFSET 0x28
#define XX_CHIEFLZ_METHOD_OFFSET 0xad
#define XX_CHIEFLZ_MAX_MEMBERS 1
#define XX_CHIEFLZ_METHOD_LZ 4U
#define XX_CHIEFLZ_MAX_DECODED ((int64_t)0x10000000)

/* Forward declarations: the parse and the decode
 * call into each other's helpers. */
static xx_chieflz_stream *xx_chieflz_parse(Abstractformat *self, xx_pd_struct *pd);
static bool xx_chieflz_decode(Abstractformat *self, const xx_chieflz_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd);

/* Used when the header carries no name; the container has no other place to
 * keep one, so a fixed placeholder is the honest answer. */

static xx_chieflz_stream *xx_chieflz_parse(Abstractformat *self, xx_pd_struct *pd)
{
    static const uint8_t magic[9] = {8U, (uint8_t)'a', (uint8_t)'C', (uint8_t)'h', (uint8_t)'i', (uint8_t)'e', (uint8_t)'f', (uint8_t)'M', (uint8_t)'#'};
    xx_chieflz_stream *stream;
    xx_chieflz_member member;
    uint8_t header[XX_CHIEFLZ_HEADER_SIZE];
    int64_t total;
    int64_t span;
    int64_t compressed_size;
    int64_t uncompressed_size;
    uint32_t raw_size;
    uint32_t name_length;
    uint32_t index;
    uint16_t dos_date;
    uint16_t dos_time;
    char *name = NULL;

    if (!self || !self->device || self->base_address < 0) return NULL;
    total = xx_io_total_size(self->device);
    if (total < self->base_address) return NULL;
    span = total - self->base_address;
    /* The payload runs to EOF, so a file that is only the header carries no
     * member at all. */
    if (span <= (int64_t)XX_CHIEFLZ_HEADER_SIZE) return NULL;
    if (pd && xx_pd_is_stopped(pd)) return NULL;
    if (!xx_chieflz_read_at(self, self->base_address, header, sizeof(header))) {
        return NULL;
    }

    /* The nine-byte length-prefixed magic is the format's primary defence:
     * the leading 8 is the length of "aChiefM#" and both halves must agree.
     * Testing only the eight text bytes would match any container that
     * happens to embed that string at offset 1. */
    if (xx_rt_memcmp(header, magic, sizeof(magic)) != 0) return NULL;

    /* Second defence, and the one most likely to be loosened later: method 4
     * is the sole method the format defines. A header whose method byte says
     * anything else is not a ChiefLZ Single archive, and accepting it would
     * publish a member the decoder cannot produce. */
    if (header[XX_CHIEFLZ_METHOD_OFFSET] != (uint8_t)XX_CHIEFLZ_METHOD_LZ) {
        return NULL;
    }

    /* The size is written as a 32-bit word but the reference treats it as
     * signed and rejects negatives, so the top bit set is a rejection here
     * too rather than a four-gigabyte member. */
    raw_size = xx_data_get_u32(header + 0x0b, 4, 0, false);
    if (raw_size > 0x7fffffffU) return NULL;
    uncompressed_size = (int64_t)raw_size;
    if (uncompressed_size <= 0) return NULL;
    if (uncompressed_size > XX_CHIEFLZ_MAX_DECODED) return NULL;

    dos_date = xx_data_get_u16(header + 0x13, 2, 0, false);
    dos_time = xx_data_get_u16(header + 0x15, 2, 0, false);

    /* The name is length-prefixed, not NUL terminated, and the prefix must
     * leave the text inside the fixed header. */
    name_length = (uint32_t)header[XX_CHIEFLZ_NAME_OFFSET];
    if ((int64_t)XX_CHIEFLZ_NAME_OFFSET + 1 + (int64_t)name_length > (int64_t)XX_CHIEFLZ_HEADER_SIZE) {
        name_length = 0U;
    }
    for (index = 0U; index < name_length; ++index) {
        /* Control bytes are a rejection, not a trim: a header that reaches
         * this point with a control byte in the name field is structurally
         * wrong, not merely oddly named. Bytes above 0x7e are accepted
         * because the format stores DOS OEM names, where accented characters
         * are ordinary and common. */
        if (header[XX_CHIEFLZ_NAME_OFFSET + 1U + index] < 0x20U) return NULL;
    }

    compressed_size = span - (int64_t)XX_CHIEFLZ_HEADER_SIZE;

    stream = (xx_chieflz_stream *)xx_mem_alloc(sizeof(*stream));
    if (!stream) return NULL;
    xx_mem_zero(stream, sizeof(*stream));

    if (!xx_chieflz_range_within(span, (int64_t)XX_CHIEFLZ_HEADER_SIZE, compressed_size)) {
        goto fail;
    }
    if (stream->count >= (size_t)XX_CHIEFLZ_MAX_MEMBERS) goto fail;

    if (name_length > 0U) {
        name = (char *)xx_mem_alloc((size_t)name_length + 1U);
        if (!name) goto fail;
        xx_rt_memcpy(name, header + XX_CHIEFLZ_NAME_OFFSET + 1, (size_t)name_length);
        name[name_length] = '\0';
    } else {
        name = xx_str_dup(XX_CHIEFLZ_FALLBACK_NAME);
        if (!name) goto fail;
    }

    xx_mem_zero(&member, sizeof(member));
    member.name = name;
    member.header_offset = self->base_address;
    member.header_size = (int64_t)XX_CHIEFLZ_HEADER_SIZE;
    member.data_offset = self->base_address + (int64_t)XX_CHIEFLZ_HEADER_SIZE;
    member.compressed_size = compressed_size;
    member.uncompressed_size = uncompressed_size;
    member.method = XX_CHIEFLZ_METHOD_LZ;
    member.crc32 = xx_data_get_u32(header + 0x1b, 4, 0, false);
    member.timestamp = ((uint64_t)dos_date << 16) | (uint64_t)dos_time;
    member.is_folder = false;

    if (!xx_chieflz_add(stream, &member)) goto fail;
    name = NULL;

    stream->archive_size = span;
    return stream;

fail:
    if (name) xx_str_free(name);
    xx_chieflz_stream_free(stream);
    return NULL;
}

/* One member, always. The cap the briefing asks for is a constant here. */

/* The container's own method number, published unchanged in member->method.
 * 4 is the only value the format defines and the only one the header check
 * accepts, but decode re-tests it so that a future relaxation of the header
 * check cannot silently route an unknown method through the ChiefLZ codec. */

/* The uncompressed size is attacker-controlled; refuse rather than attempt an
 * allocation that large. */

/* A single ChiefLZ method 4 stream. The codec is output-driven and returns
 * true only when it produced exactly output_size bytes, so a stream that runs
 * dry early is reported as failure rather than as a short buffer. */
static bool xx_chieflz_decode(Abstractformat *self, const xx_chieflz_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd)
{
    uint8_t *input;
    uint8_t *output;
    size_t written = 0U;

    *out = NULL;
    *out_size = 0U;
    if (!self || !member) return false;
    if (pd && xx_pd_is_stopped(pd)) return false;
    /* Anything but method 4 must fail: treating an unimplemented method as
     * stored would hand the caller compressed bytes dressed as plaintext. */
    if (member->method != XX_CHIEFLZ_METHOD_LZ) return false;
    if (member->compressed_size < 1 || member->uncompressed_size < 1) {
        return false;
    }
    if (member->compressed_size > XX_CHIEFLZ_MAX_DECODED || member->uncompressed_size > XX_CHIEFLZ_MAX_DECODED) {
        return false;
    }

    input = (uint8_t *)xx_mem_alloc((size_t)member->compressed_size);
    if (!input) return false;
    if (!xx_chieflz_read_at(self, member->data_offset, input, (size_t)member->compressed_size)) {
        xx_mem_free(input);
        return false;
    }
    if (pd && xx_pd_is_stopped(pd)) {
        xx_mem_free(input);
        return false;
    }

    output = (uint8_t *)xx_mem_alloc((size_t)member->uncompressed_size);
    if (!output) {
        xx_mem_free(input);
        return false;
    }
    if (!xx_chieflz_decode_memory(input, (size_t)member->compressed_size, output, (size_t)member->uncompressed_size, &written) ||
        written != (size_t)member->uncompressed_size) {
        xx_mem_free(output);
        xx_mem_free(input);
        return false;
    }
    xx_mem_free(input);
    /* The header's CRC-32 at +0x1b (zlib polynomial, start 0) covers the
     * decoded member. Measured: it matches on every intact archive of the
     * corpus, with no "none" value. The codec is output-driven, so without
     * this comparison a damaged payload decodes to full-length garbage. */
    if (xx_crc32_calc(0U, output, (size_t)member->uncompressed_size) != member->crc32) {
        xx_mem_free(output);
        xx_pd_set_error(pd, XXFC_ERR_INVALID_ARG, "ChiefLZ member CRC-32 mismatch");
        return false;
    }
    *out = output;
    *out_size = (size_t)member->uncompressed_size;
    return true;
}

/* ---------------------------------------------------------- lifecycle --- */

void xx_chieflz_init(xx_chieflz *archive, xx_io_device *device, int64_t base_address)
XX_ARCHIVE_INIT_BODY(archive, device, base_address, XX_ENDIAN_LITTLE, XX_FILE_TYPE_CHIEFLZ,
    "application/x-chieflz", "pk_", xx_chieflz, archive->format.destroy = xx_chieflz_vtable_destroy;)

xx_chieflz *xx_chieflz_create(xx_io_device *device, int64_t base_address)
XX_ARCHIVE_CREATE_EARLY_BODY(xx_chieflz, archive, xx_chieflz_init, device, base_address)

void xx_chieflz_destroy(xx_chieflz *archive)
XX_ARCHIVE_DESTROY_BODY(archive)

void xx_chieflz_free(xx_chieflz *archive)
XX_ARCHIVE_FREE_BODY(archive, xx_chieflz_destroy)

static void xx_chieflz_vtable_destroy(Abstractformat *self)
{
    xx_chieflz_destroy((xx_chieflz *)self);
}

/* -------------------------------------------------------------- format -- */

bool xx_chieflz_check_is_valid(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_VALID_BODY(xx_chieflz_stream, xx_chieflz_parse, xx_chieflz_stream_free)
}

bool xx_chieflz_handle_base_info(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_HANDLE_BASE_BODY(xx_chieflz, xx_chieflz_stream, xx_chieflz_parse, xx_chieflz_stream_free)
}

int64_t xx_chieflz_get_format_size(Abstractformat *self, xx_pd_struct *pd)
{
    return xx_archive_size_cached(self, pd, 0, true);
}

uint64_t xx_chieflz_get_number_of_archive_records(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_COUNT_CACHED_BODY(self, pd, ((xx_chieflz *)self)->number_of_records, true)
}

/* ------------------------------------------------------------- records -- */

static bool xx_chieflz_set_record(xx_archive_record *record, const xx_chieflz_member *member)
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

xx_archive_record_state *xx_chieflz_create_archive_records_reading(Abstractformat *self, const xx_list_s *options, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_CREATE_BODY(xx_chieflz_stream, xx_chieflz_parse, xx_chieflz_stream_free, xx_chieflz_set_record)
}

const xx_archive_record *xx_chieflz_get_current_archive_record(Abstractformat *self, xx_archive_record_state *state)
{
    return self && state && state->format == self && state->has_record ? &state->current_record : NULL;
}

bool xx_chieflz_archive_record_move_to_next(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_NEXT_BODY(xx_chieflz_stream, xx_chieflz_set_record)
}

XX_ARCHIVE_DEFINE_DECODED_UNPACK_ADAPTERS(xx_chieflz_unpack, xx_chieflz_stream, xx_chieflz_member, xx_chieflz_decode, xx_chieflz_path_safe)
bool xx_chieflz_unpack_current_archive_record(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    return xx_archive_unpack_decoded_legacy(self, state, &xx_chieflz_unpack_ops, pd);
}

void xx_chieflz_free_archive_records_reading(Abstractformat *self, xx_archive_record_state *state)
{
    (void)self;
    xx_archive_record_state_free(state);
}
