/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Coktel Vision STK / ITK / LTK / JTK archives.
 *
 * Two unrelated layouts ship under the same extensions. All fields are
 * LITTLE-endian in both.
 *
 * CLASSIC (no signature at all -- the directory itself is the evidence):
 *
 *     0x00  u16  member count, 1..20000
 *     0x02  directory, 22 bytes per member:
 *             +0x00  13 bytes  DOS name, NUL-terminated if shorter
 *             +0x0d  u32       stored size
 *             +0x11  u32       absolute offset of the member's chunk
 *             +0x15  u8        0 = stored, 1 = Coktel LZSS
 *     members follow the directory, addressed by their offset field rather
 *     than laid out in order.
 *
 * STK2 ("STK2." plus a version digit at offset 0):
 *
 *     0x00  6 bytes  "STK2." + version digit
 *     0x06  14 bytes timestamp text
 *     0x14  8 bytes  creator
 *     0x1c  u32      directory offset
 *     member data starts at 0x20 and runs back to back up to the directory.
 *
 *     directory:
 *       +0x00  u32   member count, 1..65535
 *       +0x04  u32   metadata offset
 *       +0x08  packed run of NUL-terminated names, up to the metadata offset
 *       metadata, 61 bytes per member:
 *         +0x00  u32  absolute file offset of this member's name
 *         +0x28  u32  stored size
 *         +0x2c  u32  plaintext size
 *
 * A compressed chunk in either generation is a u32 plaintext size followed by
 * a classic Okumura LZSS stream (4096-byte window preset to spaces, first
 * write at 4078, unbiased offsets).
 * Classic Geisha .0OT members instead contain independent LZSS chunks with
 * 16-bit lengths, and are exposed as .TOT files.
 */

#include "../../xx_archive_reader_common.h"
#include "../../xx_archive_unpack_helpers.h"
#include "../../xx_archive_reader_templates.h"
#include "../../xx_archive_record_helpers.h"
#include "../../xx_archive_name_policy.h"
#include "../../xx_format_io_helpers.h"
#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/formats/game/stk/xx_stk.h"
#include "../../common/xx_format_options.h"

#include "xxfclib/algo/store/xx_store.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/strings/xx_string.h"
#include "xxfclib/algo/coktellz/xx_coktellz.h"
#include <stdio.h>
#include "xxfclib/data/xx_data.h"

#define XX_STK_COPY_CHUNK (64 * 1024)

typedef struct xx_stk_member_s {
    char *name;
    int64_t header_offset;
    int64_t header_size;
    int64_t data_offset;
    int64_t compressed_size;
    int64_t uncompressed_size;
    uint32_t method;
    uint64_t timestamp;
    bool is_folder;
} xx_stk_member;

typedef struct xx_stk_stream_s {
    xx_stk_member *items;
    size_t count;
    size_t index;
    int64_t archive_size;
} xx_stk_stream;

static void xx_stk_vtable_destroy(Abstractformat *self);

/* ------------------------------------------------------------- helpers -- */

static bool xx_stk_read_at(Abstractformat *self, int64_t offset, uint8_t *buffer, size_t size)
{
    return xx_format_read_exact_abs(self ? self->device : NULL, offset, buffer, size, SIZE_MAX);
}

static bool xx_stk_range_within(int64_t total, int64_t offset, int64_t size)
{
    return offset >= 0 && size >= 0 && offset <= total && size <= total - offset;
}

/* Refuse anything that would escape the extraction directory. */
static bool xx_stk_path_safe(const char *name)
{
    return xx_archive_name_policy_ok(name, XX_NAME_LEGACY_SLASH_PARENT);
}

static void xx_stk_stream_free(void *pointer)
{
    XX_ARCHIVE_STREAM_FREE_BODY(xx_stk_stream)
}

/* Append a member, taking ownership of @p name. */
static bool xx_stk_add(xx_stk_stream *stream, const xx_stk_member *member)
{
    xx_stk_member *grown = (xx_stk_member *)xx_mem_realloc(stream->items, sizeof(*grown) * (stream->count + 1U));

    if (!grown) return false;
    stream->items = grown;
    stream->items[stream->count++] = *member;
    return true;
}

#define XX_STK_MAX_MEMBERS 65535
#define XX_STK_CLASSIC_MAX_MEMBERS 20000
#define XX_STK_ENTRY_SIZE 22
#define XX_STK_NAME_SIZE 13
#define XX_STK2_HEADER_SIZE 32
#define XX_STK2_RECORD_SIZE 61
#define XX_STK_MAX_NAME 255
#define XX_STK_METHOD_STORE 0U
#define XX_STK_METHOD_COKTEL_LZ 1U
#define XX_STK_METHOD_CHUNKS 2U
#define XX_STK_MAX_DECODED ((int64_t)256 * 1024 * 1024)

/* Forward declarations: the parse and the decode
 * call into each other's helpers. */
static bool xx_stk_name_byte_valid(uint8_t value);
static int64_t xx_stk_copy_name(const uint8_t *source, int64_t max_length, uint8_t *target);
static bool xx_stk_publish(xx_stk_stream *stream, const char *name, int64_t header_offset, int64_t header_size, int64_t data_offset, int64_t packed, int64_t plain,
                           uint32_t method);
static xx_stk_stream *xx_stk_parse_classic(Abstractformat *self, int64_t span, xx_pd_struct *pd);
static xx_stk_stream *xx_stk_parse_stk2(Abstractformat *self, int64_t span, xx_pd_struct *pd);
static xx_stk_stream *xx_stk_parse(Abstractformat *self, xx_pd_struct *pd);
static bool xx_stk_decode(Abstractformat *self, const xx_stk_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd);

/* The classic generation stores its count in a u16 but the reference reader
 * refuses anything above 20000: the format has no signature, so a plausible
 * count is part of what identifies it at all. STK2's count is a u32 capped at
 * 65535. The larger of the two is the array cap. */

/* Longest name accepted from STK2's packed name blob. */

/* DOS names only; anything outside printable ASCII in a format that has no
 * signature is far more likely to be a false positive than an exotic name.
 * For the classic generation this is one of only three checks standing
 * between this reader and any file whose first two bytes look like a count. */
static bool xx_stk_name_byte_valid(uint8_t value)
{
    return value >= 0x20U && value <= 0x7EU;
}

/* Copy a NUL-terminated or field-filling DOS name out of a directory entry,
 * rewriting the DOS separator. Returns the length, or 0 to reject. */
static int64_t xx_stk_copy_name(const uint8_t *source, int64_t max_length, uint8_t *target)
{
    int64_t index;

    for (index = 0; index < max_length; ++index) {
        uint8_t value = source[index];
        if (value == 0U) break;
        if (!xx_stk_name_byte_valid(value)) return 0;
        /* Coktel wrote DOS paths; normalise so a listing is portable. */
        target[index] = (value == '\\') ? (uint8_t)'/' : value;
    }
    if (index == 0) return 0;
    target[index] = 0U;
    return index;
}

static bool xx_stk_publish(xx_stk_stream *stream, const char *name, int64_t header_offset, int64_t header_size, int64_t data_offset, int64_t packed, int64_t plain,
                           uint32_t method)
{
    xx_stk_member member;
    char *copy = xx_str_dup(name);

    if (!copy) return false;
    xx_mem_zero(&member, sizeof(member));
    member.name = copy;
    member.header_offset = header_offset;
    member.header_size = header_size;
    member.data_offset = data_offset;
    member.compressed_size = packed;
    member.uncompressed_size = plain;
    member.method = method;
    /* The classic directory has no date field at all, and STK2's timestamp is
     * a single archive-wide text string, not a per-member value. */
    member.timestamp = 0U;
    /* Neither layout records directories; a '/' in a name is part of the
     * name, not a tree. */
    member.is_folder = false;
    if (!xx_stk_add(stream, &member)) {
        xx_str_free(copy);
        return false;
    }
    return true;
}

/* A chunk length counts bytes after its word: a 16-bit output length,
 * two reserved bytes, then LZSS data. FFFF can end the member directly or
 * identify a last chunk whose input is bounded by the directory's size. */
static bool xx_stk_chunks(Abstractformat *self, int64_t at, int64_t left, uint8_t *out,
                          uint8_t *input, int64_t limit, int64_t *decoded, xx_pd_struct *pd)
{
    int64_t total = 0;
    while (left >= 2) {
        uint8_t header[6];
        uint16_t length, plain;
        bool last;
        int64_t span;
        size_t written = 0;
        if ((pd && xx_pd_is_stopped(pd)) || !xx_stk_read_at(self, at, header, 2U)) return false;
        length = xx_data_get_u16(header, 2, 0, false);
        last = length == UINT16_MAX;
        if (last && left == 2) {
            *decoded = total;
            return true;
        }
        span = last ? left : (int64_t)length + 2;
        if (span < 6 || span > left || span - 6 > UINT16_MAX ||
            !xx_stk_read_at(self, at + 2, header + 2, 4U)) return false;
        plain = xx_data_get_u16(header + 2, 2, 0, false);
        if (plain > limit - total || ((span == 6) != (plain == 0U))) return false;
        if (out && plain && (!xx_stk_read_at(self, at + 6, input, (size_t)(span - 6)) ||
            !xx_coktellz_decode_memory(input, (size_t)(span - 6), out + (size_t)total, plain, &written) || written != plain)) return false;
        total += plain;
        if (last) {
            *decoded = total;
            return true;
        }
        at += span;
        left -= span;
    }
    return false;
}

/* Classic generation: u16 count, then count 22-byte entries. */
static xx_stk_stream *xx_stk_parse_classic(Abstractformat *self, int64_t span, xx_pd_struct *pd)
{
    xx_stk_stream *stream = NULL;
    uint8_t entry[XX_STK_ENTRY_SIZE];
    uint8_t count_field[2];
    uint8_t prefix[4];
    uint8_t name[XX_STK_NAME_SIZE + 1];
    int64_t count;
    int64_t directory_end;
    int64_t index;
    int64_t entry_offset, name_length;
    int64_t stored_size;
    int64_t data_offset;
    int64_t stream_size;
    int64_t plain_size;
    uint32_t method;

    if (span < 2 + XX_STK_ENTRY_SIZE) return NULL;
    if (!xx_stk_read_at(self, self->base_address, count_field, sizeof(count_field))) {
        return NULL;
    }
    count = (int64_t)xx_data_get_u16(count_field, 2, 0, false);
    /* A zero count is not an archive, and the upper bound is what stops a
     * file whose first two bytes happen to be large from being walked as a
     * directory. */
    if (count == 0 || count > XX_STK_CLASSIC_MAX_MEMBERS) return NULL;
    directory_end = 2 + count * XX_STK_ENTRY_SIZE;
    if (!xx_stk_range_within(span, 0, directory_end)) return NULL;

    stream = (xx_stk_stream *)xx_mem_alloc(sizeof(*stream));
    if (!stream) return NULL;
    xx_mem_zero(stream, sizeof(*stream));

    for (index = 0; index < count; ++index) {
        if (pd && xx_pd_is_stopped(pd)) goto fail;
        entry_offset = 2 + index * XX_STK_ENTRY_SIZE;
        if (!xx_stk_read_at(self, self->base_address + entry_offset, entry, sizeof(entry))) {
            goto fail;
        }
        name_length = xx_stk_copy_name(entry, XX_STK_NAME_SIZE, name);
        if (name_length <= 0) goto fail;

        stored_size = (int64_t)xx_data_get_u32(entry + 13, 4, 0, false);
        data_offset = (int64_t)xx_data_get_u32(entry + 17, 4, 0, false);
        method = (uint32_t)entry[21];

        /* A member cannot start inside the directory that describes it, and
         * it cannot start past EOF. Together with the printable-name rule and
         * the count bound, this is what makes a signature-less format
         * identifiable at all. */
        if (data_offset < directory_end || data_offset > span) goto fail;

        if (name_length >= 4 && name[name_length - 4] == '.' && name[name_length - 3] == '0' &&
            (name[name_length - 2] == 'O' || name[name_length - 2] == 'o') &&
            (name[name_length - 1] == 'T' || name[name_length - 1] == 't')) {
            if (!xx_stk_range_within(span, data_offset, stored_size) ||
                !xx_stk_chunks(self, self->base_address + data_offset, stored_size,
                               NULL, NULL, XX_STK_MAX_DECODED, &plain_size, pd)) goto fail;
            name[name_length - 3] = 'T';
            name[name_length - 2] = 'O';
            name[name_length - 1] = 'T';
            if (!xx_stk_publish(stream, (const char *)name, self->base_address + entry_offset, XX_STK_ENTRY_SIZE,
                                self->base_address + data_offset, stored_size, plain_size, XX_STK_METHOD_CHUNKS)) goto fail;
            continue;
        }
        /* Classic files without the .0OT marker use only methods 0 and 1. */
        if (method > 1U) goto fail;

        if (method == 0U) {
            if (!xx_stk_range_within(span, data_offset, stored_size)) {
                goto fail;
            }
            if (!xx_stk_publish(stream, (const char *)name, self->base_address + entry_offset, XX_STK_ENTRY_SIZE, self->base_address + data_offset, stored_size,
                                stored_size, 0U)) {
                goto fail;
            }
        } else {
            /* A compressed chunk is a u32 plaintext size then the LZSS
             * stream, so the chunk must hold at least that prefix. */
            if (!xx_stk_range_within(span, data_offset, 4)) goto fail;
            if (!xx_stk_read_at(self, self->base_address + data_offset, prefix, sizeof(prefix))) {
                goto fail;
            }
            plain_size = (int64_t)xx_data_get_u32(prefix, 4, 0, false);
            /* The stored size field of a compressed entry counts the stream
             * plus three, not plus four: the writer charged three bytes of
             * overhead for the four-byte prefix. Matching the reference here
             * matters because the codec stops on output count, so one byte of
             * slack at the end is harmless but a byte short is a failure. */
            stream_size = (stored_size > 3) ? (stored_size - 3) : 0;
            if (stream_size > span - (data_offset + 4)) {
                stream_size = span - (data_offset + 4);
            }
            if (stream_size < 0) stream_size = 0;
            if (!xx_stk_publish(stream, (const char *)name, self->base_address + entry_offset, XX_STK_ENTRY_SIZE, self->base_address + data_offset + 4, stream_size,
                                plain_size, 1U)) {
                goto fail;
            }
        }
    }
    if (stream->count == 0U) goto fail;
    stream->archive_size = span;
    return stream;

fail:
    xx_stk_stream_free(stream);
    return NULL;
}

/* STK2 generation: signed header, directory placed after the member data. */
static xx_stk_stream *xx_stk_parse_stk2(Abstractformat *self, int64_t span, xx_pd_struct *pd)
{
    xx_stk_stream *stream = NULL;
    uint8_t header[XX_STK2_HEADER_SIZE];
    uint8_t directory[8];
    uint8_t record[XX_STK2_RECORD_SIZE];
    uint8_t name[XX_STK_MAX_NAME + 1];
    uint8_t byte;
    int64_t directory_offset;
    int64_t count;
    int64_t meta_offset;
    int64_t name_base;
    int64_t meta_bytes;
    int64_t index;
    int64_t cursor;
    int64_t record_offset;
    int64_t name_pointer;
    int64_t stored_size;
    int64_t plain_size;
    int64_t length;
    int64_t chunk_offset;
    bool compressed;

    if (span < XX_STK2_HEADER_SIZE) return NULL;
    if (!xx_stk_read_at(self, self->base_address, header, sizeof(header))) {
        return NULL;
    }
    directory_offset = (int64_t)xx_data_get_u32(header + 28, 4, 0, false);
    /* The directory sits after the member data, so it cannot overlap the
     * header, and its first two words must fit. */
    if (directory_offset < XX_STK2_HEADER_SIZE) return NULL;
    if (!xx_stk_range_within(span, directory_offset, 8)) return NULL;
    if (!xx_stk_read_at(self, self->base_address + directory_offset, directory, sizeof(directory))) {
        return NULL;
    }
    count = (int64_t)xx_data_get_u32(directory, 4, 0, false);
    if (count == 0 || count > XX_STK_MAX_MEMBERS) return NULL;
    meta_offset = (int64_t)xx_data_get_u32(directory + 4, 4, 0, false);
    name_base = directory_offset + 8;
    /* The packed name blob fills [name_base, meta_offset); an inverted pair
     * means the directory is not one. */
    if (meta_offset < name_base || meta_offset > span) return NULL;
    meta_bytes = count * XX_STK2_RECORD_SIZE;
    if (!xx_stk_range_within(span, meta_offset, meta_bytes)) return NULL;

    stream = (xx_stk_stream *)xx_mem_alloc(sizeof(*stream));
    if (!stream) return NULL;
    xx_mem_zero(stream, sizeof(*stream));

    /* Members are laid end to end from the end of the header, so the running
     * total of stored sizes must land exactly on the directory offset. That
     * equality is the decisive structural invariant of this generation -- the
     * header's six signature bytes alone would be weak, and the offsets are
     * never stated per member, only implied by this chain. */
    cursor = XX_STK2_HEADER_SIZE;
    for (index = 0; index < count; ++index) {
        if (pd && xx_pd_is_stopped(pd)) goto fail;
        record_offset = meta_offset + index * XX_STK2_RECORD_SIZE;
        if (!xx_stk_read_at(self, self->base_address + record_offset, record, sizeof(record))) {
            goto fail;
        }
        name_pointer = (int64_t)xx_data_get_u32(record, 4, 0, false);
        stored_size = (int64_t)xx_data_get_u32(record + 40, 4, 0, false);
        plain_size = (int64_t)xx_data_get_u32(record + 44, 4, 0, false);

        chunk_offset = cursor;
        if (stored_size > directory_offset - cursor) goto fail;
        cursor += stored_size;

        /* The name pointer is an absolute file offset into the blob. A bad
         * one is not fatal: the member's position comes from the chain above,
         * not from its name, so an index name is substituted rather than
         * dropping a member whose data is perfectly locatable. */
        length = 0;
        if (name_pointer >= name_base && name_pointer < meta_offset) {
            while (length < XX_STK_MAX_NAME && name_pointer + length < meta_offset) {
                if (!xx_stk_read_at(self, self->base_address + name_pointer + length, &byte, 1U)) {
                    goto fail;
                }
                if (byte == 0U) break;
                if (!xx_stk_name_byte_valid(byte)) {
                    length = 0;
                    break;
                }
                name[length] = (byte == '\\') ? (uint8_t)'/' : byte;
                ++length;
            }
        }
        if (length <= 0) {
            if (xx_rt_snprintf((char *)name, sizeof(name), "file%d", (int)index) <= 0) {
                goto fail;
            }
        } else {
            name[length] = 0U;
        }

        /* STK2 records no method byte. A stored size that differs from the
         * plaintext size means the chunk carries the 4-byte prefix and an
         * LZSS stream; equal sizes mean the bytes are the member. */
        compressed = (plain_size != stored_size) && (stored_size >= 4);
        if (compressed) {
            if (!xx_stk_range_within(span, chunk_offset, stored_size)) {
                goto fail;
            }
            if (!xx_stk_publish(stream, (const char *)name, self->base_address + record_offset, XX_STK2_RECORD_SIZE, self->base_address + chunk_offset + 4,
                                stored_size - 4, plain_size, 1U)) {
                goto fail;
            }
        } else {
            if (!xx_stk_range_within(span, chunk_offset, stored_size)) {
                goto fail;
            }
            if (!xx_stk_publish(stream, (const char *)name, self->base_address + record_offset, XX_STK2_RECORD_SIZE, self->base_address + chunk_offset, stored_size,
                                stored_size, 0U)) {
                goto fail;
            }
        }
    }
    /* Anything but an exact landing means these records do not describe this
     * file's member data. Relaxing this to "<=" would accept arbitrary bytes
     * behind a "STK2." prefix. */
    if (cursor != directory_offset) goto fail;
    if (stream->count == 0U) goto fail;
    stream->archive_size = span;
    return stream;

fail:
    xx_stk_stream_free(stream);
    return NULL;
}

static xx_stk_stream *xx_stk_parse(Abstractformat *self, xx_pd_struct *pd)
{
    uint8_t signature[5];
    int64_t total;
    int64_t span;

    if (!self || !self->device || self->base_address < 0) return NULL;
    total = xx_io_total_size(self->device);
    if (total < self->base_address) return NULL;
    span = total - self->base_address;
    if (span < 2 + XX_STK_ENTRY_SIZE) return NULL;
    if (pd && xx_pd_is_stopped(pd)) return NULL;

    /* "STK2." is the only signature either generation has. Its absence is not
     * evidence against the classic layout -- that one has none -- so the
     * classic walk is tried whenever the signature is missing. */
    if (span >= XX_STK2_HEADER_SIZE && xx_stk_read_at(self, self->base_address, signature, sizeof(signature)) && signature[0] == 'S' && signature[1] == 'T' &&
        signature[2] == 'K' && signature[3] == '2' && signature[4] == '.') {
        return xx_stk_parse_stk2(self, span, pd);
    }
    return xx_stk_parse_classic(self, span, pd);
}

/* The classic generation's own compression byte. STK2 has no such field --
 * it infers compression from stored size != plaintext size -- so these two
 * numbers are reused there, keeping one meaning for member->method across
 * both layouts. */

/* The plaintext size is an attacker-controlled u32 in both layouts: refuse
 * rather than attempt the allocation. */

/* Extraction of one STK member.
 *
 * parse has already stripped the compressed chunk's 4-byte plaintext-size
 * prefix: data_offset points at the LZSS bytes and uncompressed_size holds
 * the value that prefix carried, which is what the codec wants. */
static bool xx_stk_decode(Abstractformat *self, const xx_stk_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd)
{
    uint8_t *packed = NULL;
    uint8_t *plain = NULL;
    size_t packed_size;
    size_t plain_size;
    size_t written = 0U;

    *out = NULL;
    *out_size = 0U;
    if (!self || !member) return false;
    if (pd && xx_pd_is_stopped(pd)) return false;
    if (member->compressed_size < 0 || member->uncompressed_size < 0) {
        return false;
    }
    if (member->compressed_size > XX_STK_MAX_DECODED || member->uncompressed_size > XX_STK_MAX_DECODED) {
        return false;
    }
    if (member->method == XX_STK_METHOD_CHUNKS) {
        int64_t decoded;
        bool ok;
        plain_size = (size_t)member->uncompressed_size;
        plain = (uint8_t *)xx_mem_alloc(plain_size ? plain_size : 1U);
        packed = (uint8_t *)xx_mem_alloc(UINT16_MAX);
        ok = plain && packed && xx_stk_chunks(self, member->data_offset, member->compressed_size,
                                              plain, packed, member->uncompressed_size, &decoded, pd) &&
             decoded == member->uncompressed_size;
        xx_mem_free(packed);
        if (!ok) {
            xx_mem_free(plain);
            return false;
        }
        *out = plain;
        *out_size = plain_size;
        return true;
    }
    if (member->method != XX_STK_METHOD_STORE && member->method != XX_STK_METHOD_COKTEL_LZ) {
        /* Nothing else is defined; treating an unknown value as stored would
         * hand the caller an LZSS stream that looks like data. */
        return false;
    }

    plain_size = (size_t)member->uncompressed_size;
    packed_size = (size_t)member->compressed_size;

    if (member->uncompressed_size == 0) {
        /* A genuinely empty member. xx_mem_alloc(0) is not worth relying on. */
        plain = (uint8_t *)xx_mem_alloc(1U);
        if (!plain) return false;
        *out = plain;
        *out_size = 0U;
        return true;
    }
    /* A nonempty member with no bytes behind it cannot be decoded; the LZSS
     * codec treats input EOF before the declared size as a failure and so
     * does this. */
    if (member->compressed_size == 0) return false;

    packed = (uint8_t *)xx_mem_alloc(packed_size);
    if (!packed) return false;
    if (!xx_stk_read_at(self, member->data_offset, packed, packed_size)) {
        xx_mem_free(packed);
        return false;
    }
    if (pd && xx_pd_is_stopped(pd)) {
        xx_mem_free(packed);
        return false;
    }

    if (member->method == XX_STK_METHOD_STORE) {
        /* parse gives a stored member the same two sizes; a disagreement
         * would mean handing back a buffer that is not the member. */
        if (packed_size != plain_size) {
            xx_mem_free(packed);
            return false;
        }
        *out = packed;
        *out_size = plain_size;
        return true;
    }

    plain = (uint8_t *)xx_mem_alloc(plain_size);
    if (!plain) {
        xx_mem_free(packed);
        return false;
    }
    /* The declared size is authoritative for this codec: the stream may end
     * mid-match and the final flag byte may carry unused bits, so it stops on
     * output count, not input EOF. */
    if (!xx_coktellz_decode_memory(packed, packed_size, plain, plain_size, &written)) {
        xx_mem_free(packed);
        xx_mem_free(plain);
        return false;
    }
    xx_mem_free(packed);
    if (pd && xx_pd_is_stopped(pd)) {
        xx_mem_free(plain);
        return false;
    }
    /* Never report success with fewer bytes than the chunk prefix promised. */
    if (written != plain_size) {
        xx_mem_free(plain);
        return false;
    }
    *out = plain;
    *out_size = plain_size;
    return true;
}

/* ---------------------------------------------------------- lifecycle --- */

void xx_stk_init(xx_stk *archive, xx_io_device *device, int64_t base_address)
XX_ARCHIVE_INIT_BODY(archive, device, base_address, XX_ENDIAN_LITTLE, XX_FILE_TYPE_STK,
    "application/x-coktel-stk", "stk", xx_stk, archive->format.destroy = xx_stk_vtable_destroy;)

xx_stk *xx_stk_create(xx_io_device *device, int64_t base_address)
XX_ARCHIVE_CREATE_EARLY_BODY(xx_stk, archive, xx_stk_init, device, base_address)

void xx_stk_destroy(xx_stk *archive)
XX_ARCHIVE_DESTROY_BODY(archive)

void xx_stk_free(xx_stk *archive)
{
    if (!archive) return;
    xx_stk_destroy(archive);
    xx_mem_free(archive);
}

static void xx_stk_vtable_destroy(Abstractformat *self)
{
    xx_stk_destroy((xx_stk *)self);
}

/* -------------------------------------------------------------- format -- */

bool xx_stk_check_is_valid(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_VALID_BODY(xx_stk_stream, xx_stk_parse, xx_stk_stream_free)
}

bool xx_stk_handle_base_info(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_HANDLE_BASE_BODY(xx_stk, xx_stk_stream, xx_stk_parse, xx_stk_stream_free)
}

int64_t xx_stk_get_format_size(Abstractformat *self, xx_pd_struct *pd)
{
    return xx_archive_size_cached(self, pd, 0, true);
}

uint64_t xx_stk_get_number_of_archive_records(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_COUNT_CACHED_BODY(self, pd, ((xx_stk *)self)->number_of_records, true)
}

/* ------------------------------------------------------------- records -- */

static bool xx_stk_set_record(xx_archive_record *record, const xx_stk_member *member)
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

xx_archive_record_state *xx_stk_create_archive_records_reading(Abstractformat *self, const xx_list_s *options, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_CREATE_BODY(xx_stk_stream, xx_stk_parse, xx_stk_stream_free, xx_stk_set_record)
}

const xx_archive_record *xx_stk_get_current_archive_record(Abstractformat *self, xx_archive_record_state *state)
{
    return self && state && state->format == self && state->has_record ? &state->current_record : NULL;
}

bool xx_stk_archive_record_move_to_next(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_NEXT_BODY(xx_stk_stream, xx_stk_set_record)
}

XX_ARCHIVE_DEFINE_DECODED_UNPACK_ADAPTERS(xx_stk_unpack, xx_stk_stream, xx_stk_member, xx_stk_decode, xx_stk_path_safe)
bool xx_stk_unpack_current_archive_record(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    return xx_archive_unpack_decoded_legacy(self, state, &xx_stk_unpack_ops, pd);
}

void xx_stk_free_archive_records_reading(Abstractformat *self, xx_archive_record_state *state)
{
    (void)self;
    xx_archive_record_state_free(state);
}
