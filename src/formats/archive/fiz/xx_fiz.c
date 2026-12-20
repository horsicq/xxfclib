/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Maximus FIZ archives.
 *
 * There is no container header and no central directory: the file IS the
 * member chain, starting at offset 0.
 *
 *   member header, 20 bytes, 4+1+1+2+4+4+2+2 with no slack:
 *     0x00  4 bytes magic, "FIZ" 0x1a
 *     0x04  u8  method: 0 = stored, 1 = LHA -lh5-
 *     0x05  u8  name length, 1..12
 *     0x06  u16 LE CRC-16/ARC over the UNPACKED member
 *     0x08  u32 LE uncompressed size
 *     0x0c  u32 LE compressed size
 *     0x10  u16 LE DOS time
 *     0x12  u16 LE DOS date
 *     0x14  name, exactly nameLen bytes, NOT NUL terminated
 *           payload, exactly compressedSize bytes
 *
 * The magic sits on every member, not only the first, which is what makes a
 * truncated or spliced chain fail closed. The chain has no terminator record:
 * it ends by landing exactly on end-of-file. A short tail is a rejection, not
 * an overlay - no FIZ archive has slack, and accepting one would turn any
 * four-byte prefix match into a hit.
 */

#include "../../xx_archive_reader_common.h"
#include "../../xx_archive_unpack_helpers.h"
#include "../../xx_archive_reader_templates.h"
#include "../../xx_archive_name_policy.h"
#include "../../xx_format_io_helpers.h"
#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/formats/archive/fiz/xx_fiz.h"
#include "../../common/xx_format_options.h"

#include "xxfclib/algo/store/xx_store.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/strings/xx_string.h"
#include "xxfclib/algo/lzh/xx_lzh.h"
#include "xxfclib/algo/crc/xx_crc.h"

#include <stdio.h>
#include "xxfclib/data/xx_data.h"

#define XX_FIZ_COPY_CHUNK (64 * 1024)

typedef struct xx_fiz_member_s {
    char *name;
    int64_t header_offset;
    int64_t header_size;
    int64_t data_offset;
    int64_t compressed_size;
    int64_t uncompressed_size;
    uint32_t method;
    uint16_t crc16; /* header +0x06 */
    uint64_t timestamp;
    bool is_folder;
} xx_fiz_member;

typedef struct xx_fiz_stream_s {
    xx_fiz_member *items;
    size_t count;
    size_t index;
    int64_t archive_size;
} xx_fiz_stream;

static void xx_fiz_vtable_destroy(Abstractformat *self);

/* ------------------------------------------------------------- helpers -- */

static bool xx_fiz_read_at(Abstractformat *self, int64_t offset, uint8_t *buffer, size_t size)
{
    return xx_format_read_exact_abs(self ? self->device : NULL, offset, buffer, size, SIZE_MAX);
}

static bool xx_fiz_range_within(int64_t total, int64_t offset, int64_t size)
{
    return offset >= 0 && size >= 0 && offset <= total && size <= total - offset;
}

/* Refuse anything that would escape the extraction directory. */
static bool xx_fiz_path_safe(const char *name)
{
    return xx_archive_name_policy_ok(name, XX_NAME_LEGACY_SLASH_PARENT);
}

static void xx_fiz_stream_free(void *pointer)
{
    XX_ARCHIVE_STREAM_FREE_BODY(xx_fiz_stream)
}

/* Append a member, taking ownership of @p name. */
static bool xx_fiz_add(xx_fiz_stream *stream, const xx_fiz_member *member)
{
    xx_fiz_member *grown = (xx_fiz_member *)xx_mem_realloc(stream->items, sizeof(*grown) * (stream->count + 1U));

    if (!grown) return false;
    stream->items = grown;
    stream->items[stream->count++] = *member;
    return true;
}

#define XX_FIZ_MAX_MEMBERS 100000
#define XX_FIZ_MIN_LH5_SIZE 2
#define XX_FIZ_HEADER_SIZE 20
#define XX_FIZ_MAX_NAME_SIZE 12
#define XX_FIZ_METHOD_STORED 0U
#define XX_FIZ_METHOD_LH5 1U
#define XX_FIZ_MAX_UNCOMPRESSED ((int64_t)256 * 1024 * 1024)
#define XX_FIZ_MAX_DECODED ((int64_t)256 * 1024 * 1024)

/* Forward declarations: the parse and the decode
 * call into each other's helpers. */
static xx_fiz_stream *xx_fiz_parse(Abstractformat *self, xx_pd_struct *pd);
static bool xx_fiz_decode(Abstractformat *self, const xx_fiz_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd);
static bool xx_fiz_decode_raw(Abstractformat *self, const xx_fiz_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd);

/* No member count is stored anywhere, so this is a runaway guard rather than
 * a format limit; it matches the reference implementation's bound. */
/* An -lh5- stream always carries at least a 16-bit block count, so a
 * non-empty member cannot have a payload shorter than two bytes. */

static xx_fiz_stream *xx_fiz_parse(Abstractformat *self, xx_pd_struct *pd)
{
    xx_fiz_stream *stream;
    uint8_t header[XX_FIZ_HEADER_SIZE];
    uint8_t name_field[XX_FIZ_MAX_NAME_SIZE + 1];
    int64_t total;
    int64_t span;
    int64_t offset;
    int64_t count = 0;

    if (!self || !self->device || self->base_address < 0) return NULL;
    total = xx_io_total_size(self->device);
    if (total < self->base_address) return NULL;
    span = total - self->base_address;
    /* Smallest conceivable member: header + a one-character name + one
     * payload byte. Anything shorter cannot be a chain. */
    if (span < XX_FIZ_HEADER_SIZE + 2) return NULL;

    stream = (xx_fiz_stream *)xx_mem_alloc(sizeof(*stream));
    if (!stream) return NULL;
    xx_mem_zero(stream, sizeof(*stream));

    offset = 0;
    for (;;) {
        xx_fiz_member member;
        char *name;
        uint32_t method;
        int64_t name_size;
        int64_t uncompressed_size;
        int64_t compressed_size;
        int64_t data_offset;
        size_t index;

        if (pd && xx_pd_is_stopped(pd)) goto fail;
        if (count >= XX_FIZ_MAX_MEMBERS) goto fail;
        if (!xx_fiz_range_within(span, offset, XX_FIZ_HEADER_SIZE)) goto fail;
        if (!xx_fiz_read_at(self, self->base_address + offset, header, sizeof(header))) {
            goto fail;
        }

        /* The magic is repeated on EVERY member, not only the first. That
         * repetition, and nothing else, is what makes a truncated or spliced
         * chain fail closed, so it is checked on every iteration. */
        if (header[0] != 'F' || header[1] != 'I' || header[2] != 'Z' || header[3] != 0x1A) {
            goto fail;
        }

        /* Exactly two method values exist; an unknown one is a mis-parse, not
         * a member this reader merely cannot extract. */
        method = (uint32_t)header[4];
        if (method != XX_FIZ_METHOD_STORED && method != XX_FIZ_METHOD_LH5) {
            goto fail;
        }

        name_size = (int64_t)header[5];
        if (name_size < 1 || name_size > XX_FIZ_MAX_NAME_SIZE) goto fail;

        uncompressed_size = (int64_t)xx_data_get_u32(header + 8, 4, 0, false);
        compressed_size = (int64_t)xx_data_get_u32(header + 12, 4, 0, false);
        if (uncompressed_size > XX_FIZ_MAX_UNCOMPRESSED || compressed_size > XX_FIZ_MAX_UNCOMPRESSED) {
            goto fail;
        }

        if (!xx_fiz_range_within(span, offset + XX_FIZ_HEADER_SIZE, name_size)) {
            goto fail;
        }
        /* The name field is exactly name_size bytes and is NOT NUL
         * terminated; read the field, never scan for a terminator. */
        if (!xx_fiz_read_at(self, self->base_address + offset + XX_FIZ_HEADER_SIZE, name_field, (size_t)name_size)) {
            goto fail;
        }
        for (index = 0U; index < (size_t)name_size; ++index) {
            /* DOS 8.3 names are plain printable ASCII here; the format grants
             * no exemption, and a byte outside the range means the parser has
             * walked into payload. */
            if (name_field[index] < 0x20U || name_field[index] > 0x7EU) {
                goto fail;
            }
        }
        name_field[name_size] = 0U;

        data_offset = offset + XX_FIZ_HEADER_SIZE + name_size;
        /* A member extending past EOF is a rejection, not a short read. */
        if (!xx_fiz_range_within(span, data_offset, compressed_size)) {
            goto fail;
        }

        if (method == XX_FIZ_METHOD_STORED) {
            /* The stored members are the structural anchor that keeps the
             * two-value method gate honest: both size fields must agree. */
            if (compressed_size != uncompressed_size) goto fail;
        } else {
            if (uncompressed_size > 0 && compressed_size < XX_FIZ_MIN_LH5_SIZE) {
                goto fail;
            }
            if (uncompressed_size == 0 && compressed_size != 0) goto fail;
        }

        name = xx_str_dup((const char *)name_field);
        if (!name) goto fail;
        if (!xx_fiz_path_safe(name)) {
            xx_str_free(name);
            goto fail;
        }

        xx_mem_zero(&member, sizeof(member));
        member.name = name;
        member.header_offset = self->base_address + offset;
        member.header_size = XX_FIZ_HEADER_SIZE + name_size;
        member.data_offset = self->base_address + data_offset;
        member.compressed_size = compressed_size;
        member.uncompressed_size = uncompressed_size;
        /* The container's own method number, unchanged, so a listing shows
         * what the archive actually says. */
        member.method = method;
        /* DOS date/time. The header stores the TIME word first (0x10) and the
         * date word second (0x12), the reverse of the obvious order; swapping
         * them yields plausible nonsense rather than an error. */
        member.timestamp = ((uint64_t)xx_data_get_u16(header + 0x12, 2, 0, false) << 16) | (uint64_t)xx_data_get_u16(header + 0x10, 2, 0, false);
        /* The format is flat: there are no directory entries. */
        member.is_folder = false;
        /* The CRC-16 at 0x06 covers the UNPACKED member, so verifying it here
         * would decompress the whole archive on every format probe; it is
         * compared in xx_fiz_decode instead. */
        member.crc16 = xx_data_get_u16(header + 6, 2, 0, false);

        if (!xx_fiz_add(stream, &member)) {
            xx_str_free(name);
            goto fail;
        }
        ++count;
        offset = data_offset + compressed_size;

        /* There is no terminator record: the chain ends by landing exactly on
         * end-of-file. A short tail is a reject, not an overlay - no FIZ
         * archive in the corpus has slack, and accepting one would turn any
         * four-byte prefix match into a hit. This is the check a later reader
         * will be tempted to loosen. */
        if (offset == span) break;
        if (offset > span) goto fail;
    }

    if (stream->count == 0U) goto fail;
    stream->archive_size = span;
    return stream;

fail:
    xx_fiz_stream_free(stream);
    return NULL;
}

/* The writer only ever emits 8.3 names, and the reference detector rejects a
 * length byte outside 1..12 (it tests bit nameLen of the mask 0x1ffe). */

/* The container states the plaintext length, and it is attacker-controlled:
 * refuse rather than attempt the allocation. The reference implementation
 * rejects a size field with the sign bit set; the same limit falls out of
 * this 256 MiB cap. */

/* Method 1 is a bare -lh5- bitstream: no LHA header, no level byte, just the
 * blocks. Verified against the reference decompressor, which drives the
 * shared LHA engine with dicbit 13 / np 14 / pbit 4 and NC 510, i.e. plain
 * -lh5- - hence the literal 5 handed to xx_lzh5_decode_memory below. Passing
 * 4, 6 or 7 there would select a different window size and decode to
 * plausible garbage instead of failing. */
static bool xx_fiz_decode_raw(Abstractformat *self, const xx_fiz_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd)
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
    if (member->compressed_size > XX_FIZ_MAX_DECODED || member->uncompressed_size > XX_FIZ_MAX_DECODED) {
        return false;
    }
    /* A method the format defines but this reader does not implement must
     * fail here: silently treating it as stored produces garbage that looks
     * like data. */
    if (member->method != XX_FIZ_METHOD_STORED && member->method != XX_FIZ_METHOD_LH5) {
        return false;
    }

    if (member->uncompressed_size == 0) {
        /* An empty member is a real, empty file; parse already required the
         * payload to be empty too. */
        if (member->compressed_size != 0) return false;
        output = (uint8_t *)xx_mem_alloc(1U);
        if (!output) return false;
        *out = output;
        *out_size = 0U;
        return true;
    }

    input = (uint8_t *)xx_mem_alloc((size_t)member->compressed_size);
    if (!input) return false;
    if (!xx_fiz_read_at(self, member->data_offset, input, (size_t)member->compressed_size)) {
        xx_mem_free(input);
        return false;
    }
    if (pd && xx_pd_is_stopped(pd)) {
        xx_mem_free(input);
        return false;
    }

    if (member->method == XX_FIZ_METHOD_STORED) {
        if (member->compressed_size != member->uncompressed_size) {
            xx_mem_free(input);
            return false;
        }
        *out = input;
        *out_size = (size_t)member->compressed_size;
        return true;
    }

    output = (uint8_t *)xx_mem_alloc((size_t)member->uncompressed_size);
    if (!output) {
        xx_mem_free(input);
        return false;
    }
    /* Exactly the stored plaintext length, or nothing: a short decode
     * reported as success is the one failure the caller cannot detect. */
    if (!xx_lzh5_decode_memory(input, (size_t)member->compressed_size, output, (size_t)member->uncompressed_size, 5, &written) ||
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

/* Decode, then hold the result to the CRC-16/ARC (start 0, no final XOR) the
 * header stores at +0x06 over the unpacked member. Measured on the corpus:
 * the field matches on every member of every intact archive, stored and
 * -lh5- alike, including empty members (CRC 0), so there is no "none" value
 * and no exception. A mismatch fails this member only. */
static bool xx_fiz_decode(Abstractformat *self, const xx_fiz_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd)
{
    if (!xx_fiz_decode_raw(self, member, out, out_size, pd)) return false;
    if (xx_crc16_arc_calc(0U, *out, *out_size) != member->crc16) {
        xx_mem_free(*out);
        *out = NULL;
        *out_size = 0U;
        xx_pd_set_error(pd, XXFC_ERR_INVALID_ARG, "FIZ member CRC-16 mismatch");
        return false;
    }
    return true;
}

/* ---------------------------------------------------------- lifecycle --- */

void xx_fiz_init(xx_fiz *archive, xx_io_device *device, int64_t base_address)
XX_ARCHIVE_INIT_BODY(archive, device, base_address, XX_ENDIAN_LITTLE, XX_FILE_TYPE_FIZ,
    "application/x-fiz", "fiz", xx_fiz, archive->format.destroy = xx_fiz_vtable_destroy;)

xx_fiz *xx_fiz_create(xx_io_device *device, int64_t base_address)
XX_ARCHIVE_CREATE_EARLY_BODY(xx_fiz, archive, xx_fiz_init, device, base_address)

void xx_fiz_destroy(xx_fiz *archive)
XX_ARCHIVE_DESTROY_BODY(archive)

void xx_fiz_free(xx_fiz *archive)
XX_ARCHIVE_FREE_BODY(archive, xx_fiz_destroy)

static void xx_fiz_vtable_destroy(Abstractformat *self)
{
    xx_fiz_destroy((xx_fiz *)self);
}

/* -------------------------------------------------------------- format -- */

bool xx_fiz_check_is_valid(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_VALID_BODY(xx_fiz_stream, xx_fiz_parse, xx_fiz_stream_free)
}

bool xx_fiz_handle_base_info(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_HANDLE_BASE_BODY(xx_fiz, xx_fiz_stream, xx_fiz_parse, xx_fiz_stream_free)
}

int64_t xx_fiz_get_format_size(Abstractformat *self, xx_pd_struct *pd)
{
    return xx_archive_size_cached(self, pd, 0, true);
}

uint64_t xx_fiz_get_number_of_archive_records(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_COUNT_CACHED_BODY(self, pd, ((xx_fiz *)self)->number_of_records, true)
}

/* ------------------------------------------------------------- records -- */

static bool xx_fiz_set_record(xx_archive_record *record, const xx_fiz_member *member)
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

xx_archive_record_state *xx_fiz_create_archive_records_reading(Abstractformat *self, const xx_list_s *options, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_CREATE_BODY(xx_fiz_stream, xx_fiz_parse, xx_fiz_stream_free, xx_fiz_set_record)
}

const xx_archive_record *xx_fiz_get_current_archive_record(Abstractformat *self, xx_archive_record_state *state)
{
    return self && state && state->format == self && state->has_record ? &state->current_record : NULL;
}

bool xx_fiz_archive_record_move_to_next(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_NEXT_BODY(xx_fiz_stream, xx_fiz_set_record)
}

XX_ARCHIVE_DEFINE_DECODED_UNPACK_ADAPTERS(xx_fiz_unpack, xx_fiz_stream, xx_fiz_member, xx_fiz_decode, xx_fiz_path_safe)
bool xx_fiz_unpack_current_archive_record(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    return xx_archive_unpack_decoded_legacy(self, state, &xx_fiz_unpack_ops, pd);
}

void xx_fiz_free_archive_records_reading(Abstractformat *self, xx_archive_record_state *state)
{
    (void)self;
    xx_archive_record_state_free(state);
}
