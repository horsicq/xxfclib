/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Delrina WinFax LSZ libraries.
 *
 *   header, 6 bytes at offset 0:
 *     0x00  u32 LE magic, 0xFFFFF037  (bytes 37 F0 FF FF)
 *     0x04  u16 LE version, 0x0300    (bytes 00 03)
 *
 *   record, 51 bytes, one per member, immediately followed by its payload:
 *     0x00  u32 LE tag, either 0xFFFF037F or 0x00000000
 *     0x04  name, 13 bytes, NUL terminated and NUL padded (8.3)
 *     0x11  u16 LE reserved, zero in every known member
 *     0x13  i32 LE uncompressed size
 *     0x17  i32 LE compressed size
 *     0x1b  u32 LE CRC-32 (zlib) of the COMPRESSED payload, or 0 for "none":
 *                  only the zero-tag writer stores it, and only for method 2
 *     0x1f  u16 LE DOS time
 *     0x21  u16 LE DOS date
 *     0x23  u16 LE attributes
 *     0x25  u16 LE method: 1 = stored, 2 = PKWARE DCL implode,
 *                          6 = stored empty file
 *     0x27  12 reserved bytes, zero to the end of the record
 *
 * The tag has two spellings because two writers produced this container: one
 * repeats a byte-rotated form of the container magic, the other leaves the
 * field zero. Both appear inside a single corpus, so both are accepted and
 * nothing else is.
 *
 * There is no member count, no central directory and no terminator. The
 * record chain starts at offset 6 and each member's payload is contiguous
 * with its record, so the next record sits at data_offset + compressed_size.
 * The chain landing exactly on end-of-file is this format's only self-check;
 * slack or overrun there means the records do not describe the payload.
 */

#include "../../xx_archive_reader_common.h"
#include "../../xx_archive_unpack_helpers.h"
#include "../../xx_archive_reader_templates.h"
#include "../../xx_archive_name_policy.h"
#include "../../xx_format_io_helpers.h"
#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/algo/crc/xx_crc.h"
#include "xxfclib/formats/document/lsz/xx_lsz.h"
#include "../../common/xx_format_options.h"

#include "xxfclib/algo/store/xx_store.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/strings/xx_string.h"
#include "xxfclib/algo/dcl/xx_dcl.h"

#include <stdio.h>
#include "xxfclib/data/xx_data.h"

#define XX_LSZ_COPY_CHUNK (64 * 1024)

typedef struct xx_lsz_member_s {
    char *name;
    int64_t header_offset;
    int64_t header_size;
    int64_t data_offset;
    int64_t compressed_size;
    int64_t uncompressed_size;
    uint32_t method;
    uint32_t packed_crc32; /* record +0x1b; 0 = the writer stored none */
    uint64_t timestamp;
    bool is_folder;
} xx_lsz_member;

typedef struct xx_lsz_stream_s {
    xx_lsz_member *items;
    size_t count;
    size_t index;
    int64_t archive_size;
} xx_lsz_stream;

static void xx_lsz_vtable_destroy(Abstractformat *self);

/* ------------------------------------------------------------- helpers -- */

static bool xx_lsz_read_at(Abstractformat *self, int64_t offset, uint8_t *buffer, size_t size)
{
    return xx_format_read_exact_abs(self ? self->device : NULL, offset, buffer, size, SIZE_MAX);
}

static bool xx_lsz_range_within(int64_t total, int64_t offset, int64_t size)
{
    return offset >= 0 && size >= 0 && offset <= total && size <= total - offset;
}

/* Refuse anything that would escape the extraction directory. */
static bool xx_lsz_path_safe(const char *name)
{
    return xx_archive_name_policy_ok(name, XX_NAME_LEGACY_SLASH_PARENT);
}

static void xx_lsz_stream_free(void *pointer)
{
    XX_ARCHIVE_STREAM_FREE_BODY(xx_lsz_stream)
}

/* Append a member, taking ownership of @p name. */
static bool xx_lsz_add(xx_lsz_stream *stream, const xx_lsz_member *member)
{
    xx_lsz_member *grown = (xx_lsz_member *)xx_mem_realloc(stream->items, sizeof(*grown) * (stream->count + 1U));

    if (!grown) return false;
    stream->items = grown;
    stream->items[stream->count++] = *member;
    return true;
}

#define XX_LSZ_MIN_DCL_SIZE 3
#define XX_LSZ_DCL_MAX_LITERAL_MODE 1U
#define XX_LSZ_DCL_MIN_DICT_BITS 4U
#define XX_LSZ_DCL_MAX_DICT_BITS 6U
#define XX_LSZ_MAX_MEMBERS 65535
#define XX_LSZ_HEADER_SIZE 6
#define XX_LSZ_RECORD_SIZE 51
#define XX_LSZ_NAME_SIZE 13
#define XX_LSZ_MAGIC 0xFFFFF037U
#define XX_LSZ_VERSION 0x0300U
#define XX_LSZ_RECORD_TAG_A 0xFFFF037FU
#define XX_LSZ_RECORD_TAG_B 0x00000000U
#define XX_LSZ_METHOD_STORED 1U
#define XX_LSZ_METHOD_IMPLODE 2U
#define XX_LSZ_METHOD_EMPTY 6U
#define XX_LSZ_MAX_UNCOMPRESSED ((int64_t)512 * 1024 * 1024)
#define XX_LSZ_MAX_DECODED ((int64_t)256 * 1024 * 1024)

/* Forward declarations: the parse and the decode
 * call into each other's helpers. */
static bool xx_lsz_name_field(const uint8_t *field, char **out_name);
static bool xx_lsz_dcl_prelude(const uint8_t *prelude);
static xx_lsz_stream *xx_lsz_parse(Abstractformat *self, xx_pd_struct *pd);
static bool xx_lsz_decode(Abstractformat *self, const xx_lsz_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd);

/* A DCL stream cannot be shorter than its two prelude bytes plus one byte
 * holding the start of the end-of-stream code. */
/* No member count is stored, so this is a runaway guard, not a format limit.
 * The largest reference archive holds 67 members. */

/* The 13-byte field is a fixed, NUL-padded 8.3 buffer. Read the FULL field
 * and stop at the first NUL; a stale byte behind the terminator would mean
 * this is not the buffer the parser assumes, so reject rather than guess. */
static bool xx_lsz_name_field(const uint8_t *field, char **out_name)
{
    char buffer[XX_LSZ_NAME_SIZE + 1];
    size_t terminator = 0U;
    size_t start;
    size_t end;
    size_t index;
    size_t length;
    uint8_t character;
    char *name;

    *out_name = NULL;
    while (terminator < (size_t)XX_LSZ_NAME_SIZE && field[terminator] != 0U) {
        ++terminator;
    }
    /* The terminator must be inside the field and must not be byte zero: a
     * field with no NUL, or one starting with NUL, is not a name. */
    if (terminator == 0U || terminator >= (size_t)XX_LSZ_NAME_SIZE) {
        return false;
    }
    for (index = terminator; index < (size_t)XX_LSZ_NAME_SIZE; ++index) {
        if (field[index] != 0U) return false;
    }
    for (index = 0U; index < terminator; ++index) {
        character = field[index];
        /* 8.3 names are plain ASCII here; the format grants no exemption. */
        if (character < 0x20U || character > 0x7EU) return false;
        if (character == '/' || character == '\\' || character == ':' || character == '*' || character == '?' || character == '"' || character == '<' ||
            character == '>' || character == '|') {
            return false;
        }
    }

    /* Trailing pad spaces are common; a name that is nothing but spaces is
     * not. */
    start = 0U;
    end = terminator;
    while (start < end && field[start] == 0x20U) ++start;
    while (end > start && field[end - 1U] == 0x20U) --end;
    length = end - start;
    if (length == 0U) return false;
    for (index = 0U; index < length; ++index) {
        buffer[index] = (char)field[start + index];
    }
    buffer[length] = '\0';
    if (length == 1U && buffer[0] == '.') return false;
    if (length == 2U && buffer[0] == '.' && buffer[1] == '.') return false;

    name = xx_str_dup(buffer);
    if (!name) return false;
    *out_name = name;
    return true;
}

/* The two bytes a DCL stream opens with. Cheap, and the only content check
 * available for a method 2 payload at parse time. */
static bool xx_lsz_dcl_prelude(const uint8_t *prelude)
{
    return prelude[0] <= XX_LSZ_DCL_MAX_LITERAL_MODE && prelude[1] >= XX_LSZ_DCL_MIN_DICT_BITS && prelude[1] <= XX_LSZ_DCL_MAX_DICT_BITS;
}

static xx_lsz_stream *xx_lsz_parse(Abstractformat *self, xx_pd_struct *pd)
{
    xx_lsz_stream *stream;
    uint8_t header[XX_LSZ_HEADER_SIZE];
    uint8_t record[XX_LSZ_RECORD_SIZE];
    uint8_t prelude[2];
    int64_t total;
    int64_t span;
    int64_t offset;
    int64_t count = 0;

    if (!self || !self->device || self->base_address < 0) return NULL;
    total = xx_io_total_size(self->device);
    if (total < self->base_address) return NULL;
    span = total - self->base_address;
    /* A header with no room for even one record describes nothing. */
    if (span < XX_LSZ_HEADER_SIZE + XX_LSZ_RECORD_SIZE) return NULL;
    if (!xx_lsz_read_at(self, self->base_address, header, sizeof(header))) {
        return NULL;
    }
    /* Six bytes of magic and version are weak on their own; what actually
     * keeps a stray 37 F0 FF FF 00 03 out is the record chain below. */
    if (xx_data_get_u32(header, 4, 0, false) != XX_LSZ_MAGIC || xx_data_get_u16(header + 4, 2, 0, false) != XX_LSZ_VERSION) {
        return NULL;
    }

    stream = (xx_lsz_stream *)xx_mem_alloc(sizeof(*stream));
    if (!stream) return NULL;
    xx_mem_zero(stream, sizeof(*stream));

    offset = XX_LSZ_HEADER_SIZE;
    while (offset < span) {
        xx_lsz_member member;
        char *name;
        uint32_t tag;
        uint16_t method;
        int64_t uncompressed_size;
        int64_t compressed_size;
        int64_t data_offset;
        size_t index;

        if (pd && xx_pd_is_stopped(pd)) goto fail;
        if (count >= XX_LSZ_MAX_MEMBERS) goto fail;
        if (XX_LSZ_RECORD_SIZE > span - offset) goto fail;
        if (!xx_lsz_read_at(self, self->base_address + offset, record, sizeof(record))) {
            goto fail;
        }

        tag = xx_data_get_u32(record, 4, 0, false);
        if (tag != XX_LSZ_RECORD_TAG_A && tag != XX_LSZ_RECORD_TAG_B) {
            goto fail;
        }
        /* Reserved fields are zero in every member of the reference corpus;
         * together with the tag they are the cheapest way to keep a random
         * six-byte header hit from walking into a bogus record chain. */
        if (xx_data_get_u16(record + 0x11, 2, 0, false) != 0U) goto fail;
        for (index = 0x27U; index < (size_t)XX_LSZ_RECORD_SIZE; ++index) {
            if (record[index] != 0U) goto fail;
        }

        /* Signed on purpose: a size with the top bit set is a corrupt field,
         * not a four-gigabyte member. */
        uncompressed_size = (int64_t)(int32_t)xx_data_get_u32(record + 0x13, 4, 0, false);
        compressed_size = (int64_t)(int32_t)xx_data_get_u32(record + 0x17, 4, 0, false);
        if (uncompressed_size < 0 || compressed_size < 0) goto fail;
        method = xx_data_get_u16(record + 0x25, 2, 0, false);

        if (method == (uint16_t)XX_LSZ_METHOD_STORED) {
            /* Stored means the two sizes are the same number twice. */
            if (compressed_size != uncompressed_size) goto fail;
        } else if (method == (uint16_t)XX_LSZ_METHOD_IMPLODE) {
            if (compressed_size < XX_LSZ_MIN_DCL_SIZE || uncompressed_size < 1 || uncompressed_size > XX_LSZ_MAX_UNCOMPRESSED) {
                goto fail;
            }
        } else if (method == (uint16_t)XX_LSZ_METHOD_EMPTY) {
            /* Directory-only archives are built entirely out of these; both
             * sizes must be zero or this is not a method 6 record. */
            if (compressed_size != 0 || uncompressed_size != 0) goto fail;
        } else {
            goto fail;
        }

        data_offset = offset + XX_LSZ_RECORD_SIZE;
        /* A member extending past EOF is a rejection, not a short read. */
        if (!xx_lsz_range_within(span, data_offset, compressed_size)) {
            goto fail;
        }

        if (method == (uint16_t)XX_LSZ_METHOD_IMPLODE) {
            if (!xx_lsz_read_at(self, self->base_address + data_offset, prelude, sizeof(prelude))) {
                goto fail;
            }
            if (!xx_lsz_dcl_prelude(prelude)) goto fail;
        }

        if (!xx_lsz_name_field(record + 4, &name)) goto fail;
        if (!xx_lsz_path_safe(name)) {
            xx_str_free(name);
            goto fail;
        }

        xx_mem_zero(&member, sizeof(member));
        member.name = name;
        member.header_offset = self->base_address + offset;
        member.header_size = XX_LSZ_RECORD_SIZE;
        member.data_offset = self->base_address + data_offset;
        member.compressed_size = compressed_size;
        member.uncompressed_size = uncompressed_size;
        /* The container's own method number, unchanged, so a listing shows
         * what the archive actually says. */
        member.method = (uint32_t)method;
        /* DOS date/time, packed date-high / time-low. The record stores the
         * time word first and the date word second, the reverse of the
         * obvious order; swapping them yields plausible nonsense rather than
         * an error. */
        member.timestamp = ((uint64_t)xx_data_get_u16(record + 0x21, 2, 0, false) << 16) | (uint64_t)xx_data_get_u16(record + 0x1f, 2, 0, false);
        /* The format has no directory entries: method 6 is an empty file. */
        member.is_folder = false;
        /* The word at 0x1b. Measured over the whole corpus (1828 members):
         * it is non-zero on exactly the 289 imploded (method 2) members
         * written by the zero-tag writer, and there it is the zlib CRC-32 of
         * the compressed payload, 289 of 289. Stored and empty members, and
         * every member of the 0xFFFF037F-tag writer, carry 0. So 0 means "no
         * checksum" and any other value is compared in xx_lsz_decode. */
        member.packed_crc32 = xx_data_get_u32(record + 0x1b, 4, 0, false);

        if (!xx_lsz_add(stream, &member)) {
            xx_str_free(name);
            goto fail;
        }
        ++count;
        offset = data_offset + compressed_size;
    }

    /* No count, no directory, no terminator: the chain landing exactly on
     * end-of-file is this format's only self-check, and slack there means the
     * records do not describe the payload. This is the check a later reader
     * will be tempted to loosen, and loosening it makes the format match
     * almost anything that starts with the six magic bytes. */
    if (offset != span) goto fail;
    if (stream->count == 0U) goto fail;
    stream->archive_size = span;
    return stream;

fail:
    xx_lsz_stream_free(stream);
    return NULL;
}

/* Two writers, two spellings of the same per-record tag. */

/* The plaintext length of a DCL member is driven by the bitstream, so both
 * the container's claim and this reader's allocation must stay bounded. The
 * container-level limit matches the reference implementation; the decode
 * ceiling is the smaller number this reader is willing to allocate. */

/* Method 1 and method 6 are byte copies; method 2 is a complete DCL stream,
 * prelude bytes included, whose plaintext length the record supplies. */
static bool xx_lsz_decode(Abstractformat *self, const xx_lsz_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd)
{
    uint8_t *input;
    uint8_t *output;
    size_t written = 0U;

    *out = NULL;
    *out_size = 0U;
    if (!self || !member) return false;
    if (pd && xx_pd_is_stopped(pd)) return false;
    if (member->compressed_size < 0 || member->uncompressed_size < 0) {
        return false;
    }
    /* Both sizes are attacker-controlled; refuse rather than attempt the
     * allocation. */
    if (member->compressed_size > XX_LSZ_MAX_DECODED || member->uncompressed_size > XX_LSZ_MAX_DECODED) {
        return false;
    }

    if (member->method == XX_LSZ_METHOD_EMPTY) {
        /* A method 6 member is a real, empty file, not a failure. */
        if (member->compressed_size != 0 || member->uncompressed_size != 0) {
            return false;
        }
        output = (uint8_t *)xx_mem_alloc(1U);
        if (!output) return false;
        *out = output;
        *out_size = 0U;
        return true;
    }
    /* Anything the format defines but this reader does not implement must
     * fail here: treating an unknown method as stored yields garbage that is
     * indistinguishable from data. */
    if (member->method != XX_LSZ_METHOD_STORED && member->method != XX_LSZ_METHOD_IMPLODE) {
        return false;
    }

    input = (uint8_t *)xx_mem_alloc(member->compressed_size != 0 ? (size_t)member->compressed_size : 1U);
    if (!input) return false;
    if (member->compressed_size != 0 && !xx_lsz_read_at(self, member->data_offset, input, (size_t)member->compressed_size)) {
        xx_mem_free(input);
        return false;
    }
    if (pd && xx_pd_is_stopped(pd)) {
        xx_mem_free(input);
        return false;
    }
    /* The checksum covers the payload as stored, so it is settled before
     * decoding; 0 = none (see the measurement note in the parser). */
    if (member->packed_crc32 != 0U && xx_crc32_calc(0U, input, (size_t)member->compressed_size) != member->packed_crc32) {
        xx_mem_free(input);
        xx_pd_set_error(pd, XXFC_ERR_INVALID_ARG, "LSZ member CRC-32 mismatch");
        return false;
    }

    if (member->method == XX_LSZ_METHOD_STORED) {
        if (member->compressed_size != member->uncompressed_size) {
            xx_mem_free(input);
            return false;
        }
        *out = input;
        *out_size = (size_t)member->compressed_size;
        return true;
    }

    if (member->uncompressed_size < 1) {
        xx_mem_free(input);
        return false;
    }
    output = (uint8_t *)xx_mem_alloc((size_t)member->uncompressed_size);
    if (!output) {
        xx_mem_free(input);
        return false;
    }
    /* Exactly the stored plaintext length, or nothing: a short decode
     * reported as success is the one failure the caller cannot detect. */
    if (!xx_dcl_decode_memory(input, (size_t)member->compressed_size, output, (size_t)member->uncompressed_size, &written) ||
        written != (size_t)member->uncompressed_size) {
        xx_mem_free(output);
        xx_mem_free(input);
        return false;
    }
    xx_mem_free(input);
    *out = output;
    *out_size = (size_t)member->uncompressed_size;
    return true;
}

/* ---------------------------------------------------------- lifecycle --- */

void xx_lsz_init(xx_lsz *archive, xx_io_device *device, int64_t base_address)
XX_ARCHIVE_INIT_BODY(archive, device, base_address, XX_ENDIAN_LITTLE, XX_FILE_TYPE_LSZ,
    "application/x-winfax-lsz", "lsz", xx_lsz, archive->format.destroy = xx_lsz_vtable_destroy;)

xx_lsz *xx_lsz_create(xx_io_device *device, int64_t base_address)
XX_ARCHIVE_CREATE_EARLY_BODY(xx_lsz, archive, xx_lsz_init, device, base_address)

void xx_lsz_destroy(xx_lsz *archive)
XX_ARCHIVE_DESTROY_BODY(archive)

void xx_lsz_free(xx_lsz *archive)
{
    if (!archive) return;
    xx_lsz_destroy(archive);
    xx_mem_free(archive);
}

static void xx_lsz_vtable_destroy(Abstractformat *self)
{
    xx_lsz_destroy((xx_lsz *)self);
}

/* -------------------------------------------------------------- format -- */

bool xx_lsz_check_is_valid(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_VALID_BODY(xx_lsz_stream, xx_lsz_parse, xx_lsz_stream_free)
}

bool xx_lsz_handle_base_info(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_HANDLE_BASE_BODY(xx_lsz, xx_lsz_stream, xx_lsz_parse, xx_lsz_stream_free)
}

int64_t xx_lsz_get_format_size(Abstractformat *self, xx_pd_struct *pd)
{
    return xx_archive_size_cached(self, pd, 0, true);
}

uint64_t xx_lsz_get_number_of_archive_records(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_COUNT_CACHED_BODY(self, pd, ((xx_lsz *)self)->number_of_records, true)
}

/* ------------------------------------------------------------- records -- */

static bool xx_lsz_set_record(xx_archive_record *record, const xx_lsz_member *member)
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

xx_archive_record_state *xx_lsz_create_archive_records_reading(Abstractformat *self, const xx_list_s *options, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_CREATE_BODY(xx_lsz_stream, xx_lsz_parse, xx_lsz_stream_free, xx_lsz_set_record)
}

const xx_archive_record *xx_lsz_get_current_archive_record(Abstractformat *self, xx_archive_record_state *state)
{
    return self && state && state->format == self && state->has_record ? &state->current_record : NULL;
}

bool xx_lsz_archive_record_move_to_next(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_NEXT_BODY(xx_lsz_stream, xx_lsz_set_record)
}

XX_ARCHIVE_DEFINE_DECODED_UNPACK_ADAPTERS(xx_lsz_unpack, xx_lsz_stream, xx_lsz_member, xx_lsz_decode, xx_lsz_path_safe)
bool xx_lsz_unpack_current_archive_record(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    return xx_archive_unpack_decoded_legacy(self, state, &xx_lsz_unpack_ops, pd);
}

void xx_lsz_free_archive_records_reading(Abstractformat *self, xx_archive_record_state *state)
{
    (void)self;
    xx_archive_record_state_free(state);
}
