/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * ZOO archives (Rahul Dhesi's zoo, 1.x and 2.x).
 *
 * The container is a linked list, not a sequence: the archive header names
 * the offset of the first directory entry, and every entry names the offset
 * of the next one and, separately, the offset of its own data. Entries and
 * data are therefore not required to be adjacent, and in practice zoo writes
 * all the data first and the whole directory chain last.
 *
 * Archive header, 34 bytes at the start of the format:
 *
 *   0x00  char[20]  free text, conventionally "ZOO 2.10 Archive.\x1a\0\0"
 *   0x14  u32 LE    magic 0xFDC4A7DC
 *   0x18  u32 LE    zoo_start: offset of the first directory entry
 *   0x1c  u32 LE    zoo_minus: the two's complement of zoo_start
 *   0x20  u8        major version needed to extract
 *   0x21  u8        minor version
 *
 * Version 2 writers append an optional tail (entry type, archive comment
 * offset and length, generation limit) between 0x22 and the first directory
 * entry; it is not needed to walk the archive and is skipped.
 *
 * Directory entry, fixed part, 51 bytes:
 *
 *   0x00  u32 LE    the same magic 0xFDC4A7DC
 *   0x04  u8        entry type: 1 = fixed part only, 2 = variable part follows
 *   0x05  u8        packing method: 0 stored, 1 lzd, 2 lzh
 *   0x06  u32 LE    offset of the next directory entry, 0 = end of chain
 *   0x0a  u32 LE    offset of this member's data
 *   0x0e  u16 LE    MS-DOS date
 *   0x10  u16 LE    MS-DOS time
 *   0x12  u16 LE    CRC-16/ARC of the decoded member (compared after decode)
 *   0x14  u32 LE    original (decoded) size
 *   0x18  u32 LE    current (stored) size
 *   0x1c  u8        major version needed to extract
 *   0x1d  u8        minor version
 *   0x1e  u8        deleted flag: 1 means the member is logically erased
 *   0x1f  u8        file structure byte
 *   0x20  u32 LE    offset of this member's comment
 *   0x24  u16 LE    comment length
 *   0x26  char[13]  short (8.3) name, NUL padded
 *
 * Variable part, present only when the entry type is 2:
 *
 *   0x33  u16 LE    var_dir_len: length of everything from 0x35 on
 *   0x35  u8        timezone, 0x7F = unspecified
 *   0x36  u16 LE    CRC-16/ARC of the directory entry: of the 56 +
 *                   var_dir_len bytes that start at the entry, with these two
 *                   bytes taken as zero (measured on every type-2 entry of
 *                   the corpus, PC and Amiga writers alike - note the range
 *                   is three bytes longer than the entry size given below)
 *   0x38  u8        long name length, NUL included
 *   0x39  u8        directory name length, NUL included
 *   0x3a  char[]    long name, then directory name, then a u16 system id and
 *                   a 3-byte file attribute word
 *
 * so an entry occupies 51 bytes at type 1 and 53 + var_dir_len at type 2.
 *
 * Methods this reader decodes: 0 (stored), 1 (lzd, Dhesi's variable-width
 * LZW) and 2 (lzh, the -lh5- block Huffman coder). Any other method byte is
 * listed with its raw value and refused at extraction.
 */

#include "../../xx_archive_reader_common.h"
#include "../../xx_archive_unpack_helpers.h"
#include "../../xx_archive_reader_templates.h"
#include "../../xx_archive_record_helpers.h"
#include "../../xx_archive_name_policy.h"
#include "../../xx_format_io_helpers.h"
#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/algo/crc/xx_crc.h"
#include "xxfclib/formats/archive/zoo/xx_zoo.h"
#include "../../common/xx_format_options.h"

#include "xxfclib/algo/store/xx_store.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/strings/xx_string.h"
#include "xxfclib/algo/zoo/xx_zoo.h"

#include <stdio.h>
#include "xxfclib/data/xx_data.h"

#define XX_ZOO_COPY_CHUNK (64 * 1024)

typedef struct xx_zoo_member_s {
    char *name;
    int64_t header_offset;
    int64_t header_size;
    int64_t data_offset;
    int64_t compressed_size;
    int64_t uncompressed_size;
    uint32_t method;
    uint16_t crc16;   /* entry +0x12: CRC-16/ARC of the decoded member */
    bool dir_crc_bad; /* the entry's own CRC-16 at +0x36 does not match */
    uint64_t timestamp;
    bool is_folder;
} xx_zoo_member;

typedef struct xx_zoo_stream_s {
    xx_zoo_member *items;
    size_t count;
    size_t index;
    int64_t archive_size;
} xx_zoo_stream;

static void xx_zoo_vtable_destroy(Abstractformat *self);

/* ------------------------------------------------------------- helpers -- */

static bool xx_zoo_read_at(Abstractformat *self, int64_t offset, uint8_t *buffer, size_t size)
{
    return xx_format_read_exact_abs(self ? self->device : NULL, offset, buffer, size, SIZE_MAX);
}

static bool xx_zoo_range_within(int64_t total, int64_t offset, int64_t size)
{
    return offset >= 0 && size >= 0 && offset <= total && size <= total - offset;
}

/* Refuse anything that would escape the extraction directory. */
static bool xx_zoo_path_safe(const char *name)
{
    return xx_archive_name_policy_ok(name, XX_NAME_LEGACY_SLASH_PARENT);
}

static void xx_zoo_stream_free(void *pointer)
{
    XX_ARCHIVE_STREAM_FREE_BODY(xx_zoo_stream)
}

/* Append a member, taking ownership of @p name. */
static bool xx_zoo_add(xx_zoo_stream *stream, const xx_zoo_member *member)
{
    xx_zoo_member *grown = (xx_zoo_member *)xx_mem_realloc(stream->items, sizeof(*grown) * (stream->count + 1U));

    if (!grown) return false;
    stream->items = grown;
    stream->items[stream->count++] = *member;
    return true;
}

#define XX_ZOO_MAGIC 0xFDC4A7DCu
#define XX_ZOO_HEADER_SIZE 34      /* text, magic, zoo_start, zoo_minus, two version bytes */
#define XX_ZOO_ENTRY_FIXED 51      /* through the 13-byte short name */
#define XX_ZOO_ENTRY_VAR_LEN 53    /* fixed part + the var_dir_len word, which is all a type-2 entry is guaranteed to have */
#define XX_ZOO_ENTRY_VAR_PREFIX 58 /* ... plus tz, dir CRC and the two name lengths, present only when var_dir_len >= 5 */
#define XX_ZOO_VAR_MIN 5           /* tz + dir CRC + the two name lengths: what var_dir_len must cover before any name bytes */
#define XX_ZOO_MAX_MEMBERS 100000  /* the chain is unbounded by the format: a runaway guard */
#define XX_ZOO_MAX_NAME 600        /* 255 directory + separator + 255 long name, with slack */
#define XX_ZOO_MAX_DECODED (256 * 1024 * 1024)
#define XX_ZOO_METHOD_STORE 0u
#define XX_ZOO_METHOD_LZD 1u /* variable-width LZW, 9..13 bits, LSB-first */
#define XX_ZOO_METHOD_LZH 2u /* the LHA -lh5- coder */

/* Forward declarations: the parse and the decode
 * call into each other's helpers. */
static bool xx_zoo_name_byte_ok(uint8_t byte);
static bool xx_zoo_append_name(char *name, size_t *used, const uint8_t *source, int32_t limit);
static xx_zoo_stream *xx_zoo_parse(Abstractformat *self, xx_pd_struct *pd);
static bool xx_zoo_decode(Abstractformat *self, const xx_zoo_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd);

/* CRC-16/ARC of the directory entry at @p position: @p size bytes with the
 * stored CRC word at +0x36 taken as zero. False only when the bytes cannot be
 * read. */
static bool xx_zoo_dir_crc(Abstractformat *self, int64_t position, int64_t size, uint16_t *crc_out)
{
    uint8_t chunk[256];
    int64_t done = 0;
    uint16_t crc = 0U;

    while (done < size) {
        size_t part = (size - done) > (int64_t)sizeof(chunk) ? sizeof(chunk) : (size_t)(size - done);

        if (!xx_zoo_read_at(self, self->base_address + position + done, chunk, part)) return false;
        if (done <= 54 && (int64_t)part > 54 - done) chunk[54 - done] = 0U;
        if (done <= 55 && (int64_t)part > 55 - done) chunk[55 - done] = 0U;
        crc = xx_crc16_arc_calc(crc, chunk, part);
        done += (int64_t)part;
    }
    *crc_out = crc;
    return true;
}

/* ZOO names are DOS or Unix file names written as plain ASCII; nothing in the
 * container declares a code page, and no writer emits high bytes. A byte
 * outside the printable range is therefore a walk that has wandered into
 * payload rather than an exotic name. */
static bool xx_zoo_name_byte_ok(uint8_t byte)
{
    return byte >= 0x20U && byte <= 0x7EU;
}

/* Append a NUL-terminated run of at most @p limit bytes, rewriting DOS
 * separators. Returns false on a bad byte or on overflow. */
static bool xx_zoo_append_name(char *name, size_t *used, const uint8_t *source, int32_t limit)
{
    int32_t index;

    for (index = 0; index < limit; ++index) {
        uint8_t byte = source[index];

        /* Both name fields are stored with their terminating NUL counted in
         * the length, so the NUL ends the string rather than being copied. */
        if (byte == 0U) break;
        if (byte == (uint8_t)'\\') byte = (uint8_t)'/';
        if (byte >= 0xA0U) {
            /* Amiga zoo writes ISO-8859-1 names ("Skr\xe4bel-src"): the
             * printable Latin-1 half is accepted and stored as UTF-8. The
             * C1 range 0x80..0x9F stays a rejection. */
            if (*used + 2U >= (size_t)(XX_ZOO_MAX_NAME - 2)) return false;
            name[(*used)++] = (char)(0xC0U | (byte >> 6));
            name[(*used)++] = (char)(0x80U | (byte & 0x3FU));
            continue;
        }
        if (!xx_zoo_name_byte_ok(byte)) return false;
        if (*used >= (size_t)(XX_ZOO_MAX_NAME - 2)) return false;
        name[(*used)++] = (char)byte;
    }
    return true;
}

static xx_zoo_stream *xx_zoo_parse(Abstractformat *self, xx_pd_struct *pd)
{
    xx_zoo_stream *stream = NULL;
    uint8_t header[XX_ZOO_HEADER_SIZE];
    uint8_t entry[XX_ZOO_ENTRY_VAR_PREFIX];
    uint8_t names[512];
    char name[XX_ZOO_MAX_NAME];
    int64_t total;
    int64_t span;
    int64_t position;
    uint32_t zoo_start;
    uint32_t zoo_minus;

    if (!self || !self->device || self->base_address < 0) return NULL;
    total = xx_io_total_size(self->device);
    if (total < self->base_address) return NULL;
    span = total - self->base_address;
    /* Archive header plus one directory entry is the smallest possible ZOO. */
    if (span < (XX_ZOO_HEADER_SIZE + XX_ZOO_ENTRY_FIXED)) return NULL;

    if (!xx_zoo_read_at(self, self->base_address, header, sizeof(header))) {
        return NULL;
    }
    if (xx_data_get_u32(header + 20, 4, 0, false) != XX_ZOO_MAGIC) return NULL;
    zoo_start = xx_data_get_u32(header + 24, 4, 0, false);
    zoo_minus = xx_data_get_u32(header + 28, 4, 0, false);
    /* zoo's own damaged-archive check: the two fields are a value and its
     * two's complement, so their 32-bit sum is zero. Together with the magic
     * this is what keeps an unrelated file that happens to carry four
     * matching bytes at 0x14 from being walked as a directory chain, and it
     * costs nothing on a real archive because every zoo writer emits it. */
    /* Both halves are held unsigned on purpose: zoo_minus is stored as the
     * two's complement (0x2A becomes 0xFFFFFFD6), and unsigned addition wraps
     * to zero by definition, where signed overflow would not be defined. */
    if ((uint32_t)(zoo_start + zoo_minus) != 0U) return NULL;
    if (zoo_start < (uint32_t)XX_ZOO_HEADER_SIZE) return NULL;
    if (!xx_zoo_range_within(span, (int64_t)zoo_start, XX_ZOO_ENTRY_FIXED)) {
        return NULL;
    }

    stream = (xx_zoo_stream *)xx_mem_alloc(sizeof(*stream));
    if (!stream) return NULL;
    xx_mem_zero(stream, sizeof(*stream));

    position = (int64_t)zoo_start;
    for (;;) {
        xx_zoo_member member;
        int64_t next_position;
        int64_t data_offset;
        int64_t compressed_size;
        int64_t uncompressed_size;
        int64_t entry_size;
        int32_t var_length = 0;
        int32_t long_name_length = 0;
        int32_t dir_name_length = 0;
        uint32_t method;
        uint8_t type;
        uint8_t deleted;
        bool dir_crc_bad = false;
        size_t used = 0U;

        if (pd && xx_pd_is_stopped(pd)) goto fail;
        if (stream->count >= (size_t)XX_ZOO_MAX_MEMBERS) goto fail;
        if (!xx_zoo_range_within(span, position, XX_ZOO_ENTRY_FIXED)) goto fail;
        if (!xx_zoo_read_at(self, self->base_address + position, entry, XX_ZOO_ENTRY_FIXED)) {
            goto fail;
        }
        /* Every directory entry repeats the archive magic. This is the check
         * that makes the chain self-validating: a "next" pointer that lands
         * anywhere but on a real entry stops the walk instead of letting
         * arbitrary bytes become a member. */
        if (xx_data_get_u32(entry, 4, 0, false) != XX_ZOO_MAGIC) goto fail;

        type = entry[4];
        /* 1 = fixed part only, 2 = a variable part follows. Nothing else has
         * ever been written, and the byte decides how long the entry is, so
         * guessing at an unknown value would mis-place the next entry. */
        if (type != 1U && type != 2U) goto fail;

        method = (uint32_t)entry[5];
        next_position = (int64_t)xx_data_get_u32(entry + 6, 4, 0, false);
        data_offset = (int64_t)xx_data_get_u32(entry + 10, 4, 0, false);
        uncompressed_size = (int64_t)xx_data_get_u32(entry + 20, 4, 0, false);
        compressed_size = (int64_t)xx_data_get_u32(entry + 24, 4, 0, false);
        deleted = entry[30];

        entry_size = XX_ZOO_ENTRY_FIXED;
        if (type == 2U) {
            /* Only the var_dir_len word may be read on spec: it is what says
             * how long the entry is. The terminator entry every zoo writer
             * puts at the end of the chain has var_dir_len 0, so it is 53
             * bytes and the file ends a few bytes later -- reading the full
             * 58-byte prefix here would run past EOF on every real archive. */
            if (!xx_zoo_range_within(span, position, XX_ZOO_ENTRY_VAR_LEN)) {
                goto fail;
            }
            if (!xx_zoo_read_at(self, self->base_address + position + XX_ZOO_ENTRY_FIXED, entry + XX_ZOO_ENTRY_FIXED, XX_ZOO_ENTRY_VAR_LEN - XX_ZOO_ENTRY_FIXED)) {
                goto fail;
            }
            /* var_dir_len counts from the timezone byte at 0x35 onward, so
             * the entry runs to 53 + var_dir_len. */
            var_length = (int32_t)xx_data_get_u16(entry + 51, 2, 0, false);
            entry_size = XX_ZOO_ENTRY_VAR_LEN + (int64_t)var_length;
            if (!xx_zoo_range_within(span, position, entry_size)) goto fail;
            if (var_length >= XX_ZOO_VAR_MIN) {
                /* var_dir_len >= 5 means the entry is at least 58 bytes, so
                 * the two name-length bytes are inside the extent just
                 * checked and can be read now. */
                if (!xx_zoo_read_at(self, self->base_address + position + XX_ZOO_ENTRY_VAR_LEN, entry + XX_ZOO_ENTRY_VAR_LEN,
                                    XX_ZOO_ENTRY_VAR_PREFIX - XX_ZOO_ENTRY_VAR_LEN)) {
                    goto fail;
                }
                long_name_length = (int32_t)entry[56];
                dir_name_length = (int32_t)entry[57];
                /* The two name runs live inside the variable part, after the
                 * five bytes of fixed variable-part fields. */
                /* Writers disagree on what var_dir_len counts: PC zoo 2.x
                 * includes tz + dir CRC (and the system id/attribute tail),
                 * the Amiga zoo 2.0 / 1.50 ports count only the two length
                 * bytes and the names (ln 11, dn 0, var_dir_len 13). The
                 * names must fit the smaller of the two readings. */
                if ((2 + long_name_length + dir_name_length) > var_length) {
                    goto fail;
                }
                /* The entry's own CRC. zoo computes it over 56 + var_dir_len
                 * bytes (measured: 245 of 245 type-2 entries of the corpus),
                 * i.e. three bytes more than the entry size used for the
                 * walk. When that range is not inside the file the check is
                 * skipped; a mismatch does not stop the walk - it marks the
                 * member, whose extraction then fails, so the other members
                 * stay reachable. */
                if (xx_zoo_range_within(span, position, (int64_t)XX_ZOO_ENTRY_VAR_LEN + 3 + (int64_t)var_length)) {
                    uint16_t computed = 0U;

                    if (!xx_zoo_dir_crc(self, position, (int64_t)XX_ZOO_ENTRY_VAR_LEN + 3 + (int64_t)var_length, &computed)) goto fail;
                    dir_crc_bad = computed != xx_data_get_u16(entry + 54, 2, 0, false);
                }
            }
        }

        name[0] = '\0';
        if ((long_name_length + dir_name_length) > 0) {
            if (!xx_zoo_read_at(self, self->base_address + position + XX_ZOO_ENTRY_VAR_PREFIX, names, (size_t)(long_name_length + dir_name_length))) {
                goto fail;
            }
            /* The directory name is a path prefix for the long name; zoo
             * stores the two separately and neither carries a separator. */
            if (dir_name_length > 0) {
                if (!xx_zoo_append_name(name, &used, names + long_name_length, dir_name_length)) {
                    goto fail;
                }
                if (used > 0U && name[used - 1U] != '/') {
                    if (used >= (size_t)(XX_ZOO_MAX_NAME - 2)) goto fail;
                    name[used++] = '/';
                }
            }
            if (long_name_length > 0) {
                if (!xx_zoo_append_name(name, &used, names, long_name_length)) {
                    goto fail;
                }
            }
        }
        /* A version-1 entry, or a version-2 entry whose long name is empty,
         * falls back to the 8.3 name in the fixed part. */
        if (used == 0U || name[used - 1U] == '/') {
            if (!xx_zoo_append_name(name, &used, entry + 38, 13)) goto fail;
        }
        name[used] = '\0';

        if ((deleted != 1U) && (used != 0U) && (data_offset > 0) && (uncompressed_size >= 0) && (compressed_size >= 0)) {
            /* A member whose data runs past EOF is a rejection: the entry is
             * not describing bytes this file contains. */
            if (!xx_zoo_range_within(span, data_offset, compressed_size)) {
                goto fail;
            }
            xx_mem_zero(&member, sizeof(member));
            member.name = xx_str_dup(name);
            if (!member.name) goto fail;
            member.header_offset = self->base_address + position;
            member.header_size = entry_size;
            member.data_offset = self->base_address + data_offset;
            member.compressed_size = compressed_size;
            member.uncompressed_size = uncompressed_size;
            member.method = method;
            member.crc16 = xx_data_get_u16(entry + 18, 2, 0, false);
            member.dir_crc_bad = dir_crc_bad;
            /* Stored raw as an MS-DOS date|time pair: ZOO carries no other
             * clock, and the timezone byte in the variable part says only
             * how to interpret it, not what it is. */
            member.timestamp = ((uint64_t)xx_data_get_u16(entry + 14, 2, 0, false) << 16) | (uint64_t)xx_data_get_u16(entry + 16, 2, 0, false);
            member.is_folder = false;
            if (!xx_zoo_add(stream, &member)) {
                xx_str_free(member.name);
                goto fail;
            }
        }

        if (next_position == 0) break; /* end of chain */
        /* The chain must move forward. A "next" that points at or before the
         * current entry is the only way a corrupt archive can loop, and the
         * member cap alone would turn that into 100000 wasted reads. */
        if (next_position <= position) goto fail;
        position = next_position;
    }

    /* A chain that produced nothing is not a ZOO archive worth reporting;
     * an archive with every member deleted is indistinguishable from a false
     * positive that walked one terminator entry. */
    if (stream->count == 0U) goto fail;
    if (pd && xx_pd_is_stopped(pd)) goto fail;
    /* ZOO stores no archive length anywhere, the directory chain normally
     * sits after the data, and zoo appends a short trailer behind the final
     * entry. The format therefore spans the whole file. */
    stream->archive_size = span;
    return stream;

fail:
    xx_zoo_stream_free(stream);
    return NULL;
}

static bool xx_zoo_decode(Abstractformat *self, const xx_zoo_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd)
{
    uint8_t *packed = NULL;
    uint8_t *plain = NULL;
    size_t plain_size;
    size_t written = 0U;

    *out = NULL;
    *out_size = 0U;
    if (!self || !member) return false;
    if (pd && xx_pd_is_stopped(pd)) return false;
    /* A directory entry that fails its own CRC describes nothing reliable:
     * name, sizes, offsets and method all come from it. */
    if (member->dir_crc_bad) {
        xx_pd_set_error(pd, XXFC_ERR_INVALID_ARG, "ZOO directory entry CRC-16 mismatch");
        return false;
    }
    if (member->compressed_size < 0 || member->uncompressed_size < 0) {
        return false;
    }
    /* The stored original size is attacker-controlled, so it is capped before
     * it becomes an allocation. */
    if (member->uncompressed_size > XX_ZOO_MAX_DECODED) return false;
    if ((uint64_t)member->compressed_size > (uint64_t)SIZE_MAX) return false;

    /* ZOO defines exactly three methods and this reader implements all three.
     * A fourth value has never been written by any zoo release, but treating
     * one as stored would hand back a bitstream dressed as file data, which
     * nothing downstream can tell from the real thing. */
    if (member->method != XX_ZOO_METHOD_STORE && member->method != XX_ZOO_METHOD_LZD && member->method != XX_ZOO_METHOD_LZH) {
        return false;
    }
    /* A stored member states the same number twice; a disagreement means the
     * entry is not describing the bytes it points at. */
    if (member->method == XX_ZOO_METHOD_STORE && member->compressed_size != member->uncompressed_size) {
        return false;
    }
    /* Both coders emit at least one code, so a coded member can be neither
     * empty nor sourced from an empty stream. */
    if (member->method != XX_ZOO_METHOD_STORE && (member->compressed_size == 0 || member->uncompressed_size == 0)) {
        return false;
    }

    plain_size = (size_t)member->uncompressed_size;
    if (member->compressed_size > 0) {
        packed = (uint8_t *)xx_mem_alloc((size_t)member->compressed_size);
        if (!packed) return false;
        if (!xx_zoo_read_at(self, member->data_offset, packed, (size_t)member->compressed_size)) {
            xx_mem_free(packed);
            return false;
        }
    }
    if (pd && xx_pd_is_stopped(pd)) {
        xx_mem_free(packed);
        return false;
    }
    /* xx_mem_alloc(0) returns NULL, which the caller cannot tell from a
     * failure, so a genuinely empty stored member still gets one byte. */
    plain = (uint8_t *)xx_mem_alloc(plain_size ? plain_size : (size_t)1);
    if (!plain) {
        xx_mem_free(packed);
        return false;
    }

    if (member->method == XX_ZOO_METHOD_STORE) {
        size_t index;

        for (index = 0U; index < plain_size; ++index) plain[index] = packed[index];
        written = plain_size;
    } else if (member->method == XX_ZOO_METHOD_LZD) {
        if (!xx_zoo_lzd_decode_memory(packed, (size_t)member->compressed_size, plain, plain_size, &written)) {
            xx_mem_free(packed);
            xx_mem_free(plain);
            return false;
        }
    } else if (!xx_zoo_lzh_decode_memory(packed, (size_t)member->compressed_size, plain, plain_size, &written)) {
        xx_mem_free(packed);
        xx_mem_free(plain);
        return false;
    }
    xx_mem_free(packed);

    /* Returning true with fewer bytes than the entry promised is the one
     * failure a caller cannot detect. lzd and lzh differ only in the method
     * byte and both will consume a prefix of the wrong stream before giving
     * up, so the length is the last line of defence. */
    if (written != plain_size) {
        xx_mem_free(plain);
        return false;
    }
    /* zoo's own test: CRC-16/ARC (start 0) of the decoded member against the
     * entry's word at +0x12. Measured: it holds for every live member of the
     * corpus, all three methods. */
    if (xx_crc16_arc_calc(0U, plain, plain_size) != member->crc16) {
        xx_mem_free(plain);
        xx_pd_set_error(pd, XXFC_ERR_INVALID_ARG, "ZOO member CRC-16 mismatch");
        return false;
    }
    *out = plain;
    *out_size = written;
    return true;
}

/* ---------------------------------------------------------- lifecycle --- */

void xx_zoo_init(xx_zoo *archive, xx_io_device *device, int64_t base_address)
XX_ARCHIVE_INIT_BODY(archive, device, base_address, XX_ENDIAN_LITTLE, XX_FILE_TYPE_ZOO,
    "application/x-zoo", "zoo", xx_zoo, archive->format.destroy = xx_zoo_vtable_destroy;)

xx_zoo *xx_zoo_create(xx_io_device *device, int64_t base_address)
XX_ARCHIVE_CREATE_EARLY_BODY(xx_zoo, archive, xx_zoo_init, device, base_address)

void xx_zoo_destroy(xx_zoo *archive)
XX_ARCHIVE_DESTROY_BODY(archive)

void xx_zoo_free(xx_zoo *archive)
XX_ARCHIVE_FREE_BODY(archive, xx_zoo_destroy)

static void xx_zoo_vtable_destroy(Abstractformat *self)
{
    xx_zoo_destroy((xx_zoo *)self);
}

/* -------------------------------------------------------------- format -- */

bool xx_zoo_check_is_valid(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_VALID_BODY(xx_zoo_stream, xx_zoo_parse, xx_zoo_stream_free)
}

bool xx_zoo_handle_base_info(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_HANDLE_BASE_BODY(xx_zoo, xx_zoo_stream, xx_zoo_parse, xx_zoo_stream_free)
}

int64_t xx_zoo_get_format_size(Abstractformat *self, xx_pd_struct *pd)
{
    return xx_archive_size_cached(self, pd, 0, true);
}

uint64_t xx_zoo_get_number_of_archive_records(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_COUNT_CACHED_BODY(self, pd, ((xx_zoo *)self)->number_of_records, true)
}

/* ------------------------------------------------------------- records -- */

static bool xx_zoo_set_record(xx_archive_record *record, const xx_zoo_member *member)
{
    const xx_archive_record_fields fields = {
        member->name,
        member->header_offset, member->header_size, member->data_offset,
        member->compressed_size,
        (uint64_t)member->uncompressed_size,
        member->method,
        member->timestamp, 0U, member->is_folder, false
    };
    return xx_archive_record_from_fields(record, &fields, XX_RECORD_TIMESTAMP | XX_RECORD_DOS_WORDS);
}

xx_archive_record_state *xx_zoo_create_archive_records_reading(Abstractformat *self, const xx_list_s *options, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_CREATE_BODY(xx_zoo_stream, xx_zoo_parse, xx_zoo_stream_free, xx_zoo_set_record)
}

const xx_archive_record *xx_zoo_get_current_archive_record(Abstractformat *self, xx_archive_record_state *state)
{
    return self && state && state->format == self && state->has_record ? &state->current_record : NULL;
}

bool xx_zoo_archive_record_move_to_next(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_NEXT_BODY(xx_zoo_stream, xx_zoo_set_record)
}

XX_ARCHIVE_DEFINE_DECODED_UNPACK_ADAPTERS(xx_zoo_unpack, xx_zoo_stream, xx_zoo_member, xx_zoo_decode, xx_zoo_path_safe)
bool xx_zoo_unpack_current_archive_record(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    return xx_archive_unpack_decoded_legacy(self, state, &xx_zoo_unpack_ops, pd);
}

void xx_zoo_free_archive_records_reading(Abstractformat *self, xx_archive_record_state *state)
{
    (void)self;
    xx_archive_record_state_free(state);
}
