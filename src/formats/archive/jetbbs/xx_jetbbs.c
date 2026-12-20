/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * JetBBS archives (*.dat).
 *
 * JetBBS is LHA with a renamed method tag: the container, the header levels,
 * the header checksum and the bitstreams are all ordinary LHA, but where LHA
 * writes "-lh5-" JetBBS writes "-mg5-". Only three tags exist:
 *
 *   -mg0-   stored
 *   -mg4-   the -lh4- bitstream (12-bit dictionary)
 *   -mg5-   the -lh5- bitstream (13-bit dictionary)
 *
 * Members are laid end to end from offset 0. A member is a base header, any
 * level-1 extended headers, then the payload:
 *
 *   0x00  u8       base header size, NOT counting these first two bytes, so
 *                  the base header spans [0, size + 2)
 *   0x01  u8       header checksum: the low byte of the sum of every byte in
 *                  [0x02, size + 2)
 *   0x02  char[5]  method tag, "-mg" + one of '0'/'4'/'5' + '-'
 *   0x07  u32 LE   compressed size. At level 1 this ALSO covers the extended
 *                  headers, so the true payload length is this minus their
 *                  total size.
 *   0x0b  u32 LE   uncompressed size
 *   0x0f  u32 LE   MS-DOS packed time|date
 *   0x13  u8       MS-DOS attribute byte
 *   0x14  u8       header level, 0 or 1
 *   0x15  u8       file name length
 *   0x16  char[]   file name, that many bytes
 *   ..    u16 LE   CRC-16/ARC of the uncompressed payload (compared after
 *                  decode, as LHA does)
 *   level 1 only:
 *   ..    u8       OS identifier
 *   ..    u16 LE   size of the first extended header; it is the final word of
 *                  the base header, and each extended header ends with the
 *                  size of the next one, a zero word terminating the chain.
 *
 * An extended header is  u16 LE size | u8 type | data | u16 LE next size.
 * Type 0 carries a CRC16 of the whole header (computed with those two bytes
 * zeroed), type 1 replaces the file name, type 2 carries the directory (0xFF
 * separators, rewritten to '/'), type 0x42 restates the two sizes as 64-bit
 * values that must agree with the 32-bit fields.
 *
 * Levels 2 and 3 are refused: they widen the header-size field over the
 * checksum byte, which is precisely the check that makes a three-character
 * tag safe to detect on. No level 2/3 JetBBS archive exists.
 *
 * The archive ends at EOF, or at a zero byte where the next header size
 * would be - LHA's end-of-archive marker.
 */

#include "../../xx_archive_reader_common.h"
#include "../../xx_archive_unpack_helpers.h"
#include "../../xx_archive_reader_templates.h"
#include "../../xx_archive_record_helpers.h"
#include "../../xx_archive_name_policy.h"
#include "../../xx_format_io_helpers.h"
#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/algo/crc/xx_crc.h"
#include "xxfclib/formats/archive/jetbbs/xx_jetbbs.h"
#include "../../common/xx_format_options.h"

#include "xxfclib/algo/store/xx_store.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/strings/xx_string.h"
#include "xxfclib/algo/lzh/xx_lzh.h"

#include <stdio.h>
#include "xxfclib/data/xx_data.h"

#define XX_JETBBS_COPY_CHUNK (64 * 1024)

typedef struct xx_jetbbs_member_s {
    char *name;
    int64_t header_offset;
    int64_t header_size;
    int64_t data_offset;
    int64_t compressed_size;
    int64_t uncompressed_size;
    uint32_t method;
    uint16_t crc16; /* the word after the file name */
    uint64_t timestamp;
    bool is_folder;
} xx_jetbbs_member;

typedef struct xx_jetbbs_stream_s {
    xx_jetbbs_member *items;
    size_t count;
    size_t index;
    int64_t archive_size;
} xx_jetbbs_stream;

static void xx_jetbbs_vtable_destroy(Abstractformat *self);

/* ------------------------------------------------------------- helpers -- */

static bool xx_jetbbs_read_at(Abstractformat *self, int64_t offset, uint8_t *buffer, size_t size)
{
    return xx_format_read_exact_abs(self ? self->device : NULL, offset, buffer, size, SIZE_MAX);
}

static bool xx_jetbbs_range_within(int64_t total, int64_t offset, int64_t size)
{
    return offset >= 0 && size >= 0 && offset <= total && size <= total - offset;
}

/* Refuse anything that would escape the extraction directory. */
static bool xx_jetbbs_path_safe(const char *name)
{
    return xx_archive_name_policy_ok(name, XX_NAME_LEGACY_SLASH_PARENT);
}

static void xx_jetbbs_stream_free(void *pointer)
{
    XX_ARCHIVE_STREAM_FREE_BODY(xx_jetbbs_stream)
}

/* Append a member, taking ownership of @p name. */
static bool xx_jetbbs_add(xx_jetbbs_stream *stream, const xx_jetbbs_member *member)
{
    xx_jetbbs_member *grown = (xx_jetbbs_member *)xx_mem_realloc(stream->items, sizeof(*grown) * (stream->count + 1U));

    if (!grown) return false;
    stream->items = grown;
    stream->items[stream->count++] = *member;
    return true;
}

#define XX_JETBBS_MAX_MEMBERS 100000
#define XX_JETBBS_MIN_PREFIX 22
#define XX_JETBBS_MAX_HEADER 65536
#define XX_JETBBS_MAX_NAME 1024
#define XX_JETBBS_MAX_DECODED (256 * 1024 * 1024)
#define XX_JETBBS_METHOD_STORE 0U
#define XX_JETBBS_METHOD_LZH4 4U
#define XX_JETBBS_METHOD_LZH5 5U

/* Forward declarations: the parse and the decode
 * call into each other's helpers. */
static uint16_t xx_jetbbs_crc16(const uint8_t *data, size_t size, size_t skip_offset);
static bool xx_jetbbs_checksum_ok(const uint8_t *header, int32_t base_size);
static bool xx_jetbbs_name_byte_ok(uint8_t byte);
static xx_jetbbs_stream *xx_jetbbs_parse(Abstractformat *self, xx_pd_struct *pd);
static bool xx_jetbbs_decode(Abstractformat *self, const xx_jetbbs_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd);

/* 22 bytes gets us through the name-length byte of a level 0/1 header. */
/* Base header plus every extended header of one member. The reference caps
 * this at 1 MiB; 64 KiB is already far past anything a JetBBS writer emits
 * and keeps the per-parse scratch buffer small. */

/* CRC-16/ARC, the polynomial LHA uses for its common extended header. */
static uint16_t xx_jetbbs_crc16(const uint8_t *data, size_t size, size_t skip_offset)
{
    static const uint8_t zero[2] = {0U, 0U};
    uint16_t crc;
    size_t skipped;
    if (skip_offset >= size) return xx_crc16_arc_calc(0U, data, size);
    crc = xx_crc16_arc_calc(0U, data, skip_offset);
    skipped = size - skip_offset < 2U ? size - skip_offset : 2U;
    crc = xx_crc16_arc_calc(crc, zero, skipped);
    return xx_crc16_arc_calc(crc, data + skip_offset + skipped, size - skip_offset - skipped);
}

/* The header checksum is the whole of the format's structural self-check:
 * an 8-bit sum over the base header, stored in byte 1. Together with the
 * tag it is what stops arbitrary data from being read as JetBBS, so it must
 * never become advisory. */
static bool xx_jetbbs_checksum_ok(const uint8_t *header, int32_t base_size)
{
    uint32_t sum = 0U;
    int32_t index;

    for (index = 2; index < base_size; ++index) {
        sum += header[index];
    }
    return ((sum & 0xFFU) == (uint32_t)header[1]);
}

/* JetBBS names are MS-DOS/ASCII; nothing in the format carries a code page,
 * so a byte outside 0x20..0x7E means this is not a member header. */
static bool xx_jetbbs_name_byte_ok(uint8_t byte)
{
    return (byte >= 0x20U) && (byte <= 0x7EU);
}

static xx_jetbbs_stream *xx_jetbbs_parse(Abstractformat *self, xx_pd_struct *pd)
{
    xx_jetbbs_stream *stream = NULL;
    uint8_t *header = NULL;
    uint8_t prefix[XX_JETBBS_MIN_PREFIX];
    char name[XX_JETBBS_MAX_NAME];
    int64_t total;
    int64_t span;
    int64_t offset = 0;

    if (!self || !self->device || self->base_address < 0) return NULL;
    total = xx_io_total_size(self->device);
    if (total < self->base_address) return NULL;
    span = total - self->base_address;
    /* Smallest archive: a level 0 base header (24 bytes) plus the
     * end-of-archive marker byte. */
    if (span < 25) return NULL;

    stream = (xx_jetbbs_stream *)xx_mem_alloc(sizeof(*stream));
    if (!stream) return NULL;
    xx_mem_zero(stream, sizeof(*stream));

    header = (uint8_t *)xx_mem_alloc((size_t)XX_JETBBS_MAX_HEADER);
    if (!header) goto fail;

    while (offset < span) {
        xx_jetbbs_member member;
        int64_t compressed_size;
        int64_t uncompressed_size;
        int64_t ext_total = 0;
        int32_t base_size;
        int32_t header_total;
        int32_t name_length;
        int32_t name_pos;
        int32_t name_size;
        int32_t dir_pos = -1;
        int32_t dir_size = 0;
        int32_t crc_pos = -1;
        int32_t min_base;
        uint16_t common_crc = 0U;
        uint32_t method;
        uint8_t level;
        size_t out = 0U;
        int32_t index;

        if (pd && xx_pd_is_stopped(pd)) goto fail;
        if (stream->count >= (size_t)XX_JETBBS_MAX_MEMBERS) goto fail;
        /* Fewer bytes left than a header needs is the ordinary end of the
         * chain, not a malformed archive: writers pad. */
        if ((span - offset) < XX_JETBBS_MIN_PREFIX) break;
        if (!xx_jetbbs_read_at(self, self->base_address + offset, prefix, (size_t)XX_JETBBS_MIN_PREFIX)) {
            goto fail;
        }
        /* A zero header-size byte is LHA's end-of-archive marker. */
        if (prefix[0] == 0U) break;

        /* The tag. Three fixed characters and a digit restricted to the
         * three methods that exist; anything else is not JetBBS. */
        if (prefix[2] != '-' || prefix[3] != 'm' || prefix[4] != 'g' || prefix[6] != '-') {
            goto fail;
        }
        if (prefix[5] != '0' && prefix[5] != '4' && prefix[5] != '5') {
            goto fail;
        }
        /* Carried raw, so a listing shows what the archive itself says. */
        method = (uint32_t)(prefix[5] - '0');

        level = prefix[20];
        /* Levels 2 and 3 turn byte 1 into the high half of a 16-bit header
         * size, so the checksum test below would be meaningless there. With
         * only a three-character tag left, that test is the detection, so
         * those levels are refused rather than guessed at. */
        if (level > 1U) goto fail;
        min_base = (level == 0U) ? 24 : 27;
        base_size = (int32_t)prefix[0] + 2;
        if (base_size < min_base) goto fail;
        if ((int64_t)base_size > (span - offset)) goto fail;
        if (!xx_jetbbs_read_at(self, self->base_address + offset, header, (size_t)base_size)) {
            goto fail;
        }
        if (!xx_jetbbs_checksum_ok(header, base_size)) goto fail;

        name_length = (int32_t)header[21];
        /* The name, the CRC16 after it and (at level 1) the OS byte and the
         * first extended-header size all have to fit inside the base
         * header the size byte declared. */
        if ((min_base + name_length) > base_size) goto fail;
        name_pos = 22;
        name_size = name_length;

        compressed_size = (int64_t)xx_data_get_u32(header + 7, 4, 0, false);
        uncompressed_size = (int64_t)xx_data_get_u32(header + 11, 4, 0, false);
        header_total = base_size;

        if (level == 1U) {
            /* Level 1's compressed size covers the extended headers too, so
             * they are read first and subtracted; what remains is the
             * payload. */
            for (;;) {
                int32_t next_size;

                if (pd && xx_pd_is_stopped(pd)) goto fail;
                next_size = (int32_t)xx_data_get_u16(header + header_total - 2, 2, 0, false);
                if (next_size == 0) break;
                /* size word + type byte + next-size word is the minimum. */
                if (next_size < 3) goto fail;
                if (next_size > (XX_JETBBS_MAX_HEADER - header_total)) {
                    goto fail;
                }
                if ((int64_t)next_size > (compressed_size - ext_total)) {
                    goto fail;
                }
                if ((int64_t)next_size > (span - offset - (int64_t)header_total)) {
                    goto fail;
                }
                if (!xx_jetbbs_read_at(self, self->base_address + offset + (int64_t)header_total, header + header_total, (size_t)next_size)) {
                    goto fail;
                }
                header_total += next_size;
                ext_total += next_size;
            }
            compressed_size -= ext_total;

            /* Walk the extended headers now that they are all in memory.
             * The chain starts at the last word of the base header. */
            index = base_size - 2;
            for (;;) {
                int32_t ext_size;
                int32_t data_pos;
                int32_t data_size;
                uint8_t type;

                if (pd && xx_pd_is_stopped(pd)) goto fail;
                if (index > (header_total - 2)) goto fail;
                ext_size = (int32_t)xx_data_get_u16(header + index, 2, 0, false);
                if (ext_size == 0) break;
                if (ext_size < 3) goto fail;
                if (ext_size > (header_total - index - 2)) goto fail;
                type = header[index + 2];
                data_pos = index + 3;
                data_size = ext_size - 3;
                if (type == 0x00U) {
                    /* Common header: a CRC16 over the whole header. Two of
                     * them would make "which one" undefined. */
                    if (data_size < 2 || crc_pos >= 0) goto fail;
                    crc_pos = data_pos;
                    common_crc = xx_data_get_u16(header + data_pos, 2, 0, false);
                } else if (type == 0x01U) {
                    name_pos = data_pos;
                    name_size = data_size;
                } else if (type == 0x02U) {
                    dir_pos = data_pos;
                    dir_size = data_size;
                } else if (type == 0x42U) {
                    /* 64-bit sizes. The member fields here are filled from
                     * the 32-bit ones, so a value that does not agree (or
                     * that needs the upper word) would make the extent this
                     * reader publishes a lie. */
                    if (data_size < 16) goto fail;
                    if (xx_data_get_u32(header + data_pos + 4, 4, 0, false) != 0U) goto fail;
                    if (xx_data_get_u32(header + data_pos + 12, 4, 0, false) != 0U) goto fail;
                    if ((int64_t)xx_data_get_u32(header + data_pos, 4, 0, false) != compressed_size) {
                        goto fail;
                    }
                    if ((int64_t)xx_data_get_u32(header + data_pos + 8, 4, 0, false) != uncompressed_size) {
                        goto fail;
                    }
                }
                index += ext_size;
            }
            if (crc_pos >= 0) {
                if (xx_jetbbs_crc16(header, (size_t)header_total, (size_t)crc_pos) != common_crc) {
                    goto fail;
                }
            }
        }

        if (compressed_size < 0 || uncompressed_size < 0) goto fail;
        /* A stored member states the same number twice; a disagreement
         * means the header is not describing what follows it. */
        if (method == 0U && compressed_size != uncompressed_size) goto fail;
        if (!xx_jetbbs_range_within(span, offset + (int64_t)header_total, compressed_size)) {
            goto fail;
        }

        /* Assemble directory + name. The directory uses 0xFF as its
         * separator and DOS names use '\', both of which become '/'. */
        if (dir_size > 0) {
            for (index = 0; index < dir_size; ++index) {
                uint8_t byte = header[dir_pos + index];

                if (out >= (size_t)(XX_JETBBS_MAX_NAME - 2)) goto fail;
                if (byte == 0xFFU || byte == (uint8_t)'\\') byte = (uint8_t)'/';
                if (!xx_jetbbs_name_byte_ok(byte)) goto fail;
                name[out++] = (char)byte;
            }
            if (out > 0U && name[out - 1U] != '/') {
                if (out >= (size_t)(XX_JETBBS_MAX_NAME - 2)) goto fail;
                name[out++] = '/';
            }
        }
        for (index = 0; index < name_size; ++index) {
            uint8_t byte = header[name_pos + index];

            /* MorphOS writers append a comment after a NUL inside the name
             * field; the field's length still covers it, only the name
             * ends here. */
            if (byte == 0U) break;
            if (out >= (size_t)(XX_JETBBS_MAX_NAME - 1)) goto fail;
            if (byte == (uint8_t)'\\') byte = (uint8_t)'/';
            if (!xx_jetbbs_name_byte_ok(byte)) goto fail;
            name[out++] = (char)byte;
        }
        name[out] = '\0';
        /* JetBBS has no directory method (-lhd- has no "-mg" spelling), so
         * every member is a file and must be named. */
        if (out == 0U) goto fail;

        xx_mem_zero(&member, sizeof(member));
        member.name = xx_str_dup(name);
        if (!member.name) goto fail;
        member.header_offset = self->base_address + offset;
        member.header_size = header_total;
        member.data_offset = self->base_address + offset + (int64_t)header_total;
        member.compressed_size = compressed_size;
        member.uncompressed_size = uncompressed_size;
        member.method = method;
        /* min_base + name_length <= base_size was checked above, so the word
         * after the name is inside the base header at both levels. */
        member.crc16 = xx_data_get_u16(header + 22 + name_length, 2, 0, false);
        /* Raw MS-DOS time|date word pair, as stored. */
        member.timestamp = (uint64_t)xx_data_get_u32(header + 15, 4, 0, false);
        member.is_folder = false;
        if (!xx_jetbbs_add(stream, &member)) {
            xx_str_free(member.name);
            goto fail;
        }

        offset += (int64_t)header_total + compressed_size;
    }

    if (stream->count == 0U) goto fail;
    if (pd && xx_pd_is_stopped(pd)) goto fail;

    xx_mem_free(header);
    stream->archive_size = span;
    return stream;

fail:
    xx_mem_free(header);
    xx_jetbbs_stream_free(stream);
    return NULL;
}

/* The stated uncompressed size is attacker-controlled, so it is capped
 * before it becomes an allocation. */

/* member.method holds the container's own method digit, i.e. the character
 * between "-mg" and '-' converted to a number: 0, 4 or 5. 4 and 5 are the
 * -lh4-/-lh5- bitstreams and are passed straight through as xx_lzh5's
 * method argument; nothing else may reach a decoder. */

static bool xx_jetbbs_decode_raw(Abstractformat *self, const xx_jetbbs_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd)
{
    uint8_t *packed = NULL;
    uint8_t *plain = NULL;
    size_t written = 0U;
    size_t plain_size;

    *out = NULL;
    *out_size = 0U;
    if (!self || !member) return false;
    if (pd && xx_pd_is_stopped(pd)) return false;
    if (member->compressed_size < 0 || member->uncompressed_size < 0) {
        return false;
    }
    if (member->uncompressed_size > XX_JETBBS_MAX_DECODED) return false;
    if ((uint64_t)member->compressed_size > (uint64_t)SIZE_MAX) return false;
    /* A method the container defines but this reader does not implement has
     * to fail here. Falling through to the stored path would hand back an
     * LZH bitstream dressed up as file data, which nothing downstream can
     * tell from the real thing. */
    if (member->method != XX_JETBBS_METHOD_STORE && member->method != XX_JETBBS_METHOD_LZH4 && member->method != XX_JETBBS_METHOD_LZH5) {
        return false;
    }
    /* An empty payload only makes sense stored: the LZH bitstreams always
     * emit at least one code, so a zero-length -mg4-/-mg5- member is
     * malformed rather than empty. */
    if (member->uncompressed_size == 0 && member->method != XX_JETBBS_METHOD_STORE) {
        return false;
    }
    if (member->method == XX_JETBBS_METHOD_STORE && member->compressed_size != member->uncompressed_size) {
        return false;
    }

    plain_size = (size_t)member->uncompressed_size;
    if (member->compressed_size > 0) {
        packed = (uint8_t *)xx_mem_alloc((size_t)member->compressed_size);
        if (!packed) return false;
        if (!xx_jetbbs_read_at(self, member->data_offset, packed, (size_t)member->compressed_size)) {
            xx_mem_free(packed);
            return false;
        }
    }
    if (pd && xx_pd_is_stopped(pd)) {
        xx_mem_free(packed);
        return false;
    }

    /* xx_mem_alloc(0) returns NULL, which the caller cannot distinguish from
     * failure, so a genuinely empty member still gets one byte. */
    plain = (uint8_t *)xx_mem_alloc(plain_size ? plain_size : (size_t)1);
    if (!plain) {
        xx_mem_free(packed);
        return false;
    }

    if (member->method == XX_JETBBS_METHOD_STORE) {
        size_t index;

        for (index = 0U; index < plain_size; ++index) {
            plain[index] = packed[index];
        }
        written = plain_size;
    } else if (!xx_lzh5_decode_memory(packed, (size_t)member->compressed_size, plain, plain_size, (int)member->method, &written)) {
        xx_mem_free(packed);
        xx_mem_free(plain);
        return false;
    }
    xx_mem_free(packed);

    /* Returning true with fewer bytes than the header promised is the one
     * failure a caller cannot detect, so the decoded length must match the
     * container exactly. -mg4- and -mg5- differ only in dictionary width and
     * a wrong guess decodes to plausible garbage of the right length, which
     * is why the method comes from the tag and never from a heuristic. */
    if (written != plain_size) {
        xx_mem_free(plain);
        return false;
    }
    *out = plain;
    *out_size = written;
    return true;
}

/* Decode, then compare the payload CRC the base header stores right after the
 * file name: CRC-16/ARC, start 0, over the uncompressed member - the LHA
 * rule. Measured: it holds for every member of every corpus archive (stored,
 * -mg4-, -mg5-, empty members with CRC 0), so no value means "none". */
static bool xx_jetbbs_decode(Abstractformat *self, const xx_jetbbs_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd)
{
    if (!xx_jetbbs_decode_raw(self, member, out, out_size, pd)) return false;
    if (xx_crc16_arc_calc(0U, *out, *out_size) != member->crc16) {
        xx_mem_free(*out);
        *out = NULL;
        *out_size = 0U;
        xx_pd_set_error(pd, XXFC_ERR_INVALID_ARG, "JetBBS member CRC-16 mismatch");
        return false;
    }
    return true;
}

/* ---------------------------------------------------------- lifecycle --- */

void xx_jetbbs_init(xx_jetbbs *archive, xx_io_device *device, int64_t base_address)
XX_ARCHIVE_INIT_BODY(archive, device, base_address, XX_ENDIAN_LITTLE, XX_FILE_TYPE_JETBBS,
    "application/x-lzh-compressed", "dat", xx_jetbbs, archive->format.destroy = xx_jetbbs_vtable_destroy;)

xx_jetbbs *xx_jetbbs_create(xx_io_device *device, int64_t base_address)
XX_ARCHIVE_CREATE_EARLY_BODY(xx_jetbbs, archive, xx_jetbbs_init, device, base_address)

void xx_jetbbs_destroy(xx_jetbbs *archive)
XX_ARCHIVE_DESTROY_BODY(archive)

void xx_jetbbs_free(xx_jetbbs *archive)
XX_ARCHIVE_FREE_BODY(archive, xx_jetbbs_destroy)

static void xx_jetbbs_vtable_destroy(Abstractformat *self)
{
    xx_jetbbs_destroy((xx_jetbbs *)self);
}

/* -------------------------------------------------------------- format -- */

bool xx_jetbbs_check_is_valid(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_VALID_BODY(xx_jetbbs_stream, xx_jetbbs_parse, xx_jetbbs_stream_free)
}

bool xx_jetbbs_handle_base_info(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_HANDLE_BASE_BODY(xx_jetbbs, xx_jetbbs_stream, xx_jetbbs_parse, xx_jetbbs_stream_free)
}

int64_t xx_jetbbs_get_format_size(Abstractformat *self, xx_pd_struct *pd)
{
    return xx_archive_size_cached(self, pd, 0, true);
}

uint64_t xx_jetbbs_get_number_of_archive_records(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_COUNT_CACHED_BODY(self, pd, ((xx_jetbbs *)self)->number_of_records, true)
}

/* ------------------------------------------------------------- records -- */

static bool xx_jetbbs_set_record(xx_archive_record *record, const xx_jetbbs_member *member)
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

xx_archive_record_state *xx_jetbbs_create_archive_records_reading(Abstractformat *self, const xx_list_s *options, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_CREATE_BODY(xx_jetbbs_stream, xx_jetbbs_parse, xx_jetbbs_stream_free, xx_jetbbs_set_record)
}

const xx_archive_record *xx_jetbbs_get_current_archive_record(Abstractformat *self, xx_archive_record_state *state)
{
    return self && state && state->format == self && state->has_record ? &state->current_record : NULL;
}

bool xx_jetbbs_archive_record_move_to_next(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_NEXT_BODY(xx_jetbbs_stream, xx_jetbbs_set_record)
}

XX_ARCHIVE_DEFINE_DECODED_UNPACK_ADAPTERS(xx_jetbbs_unpack, xx_jetbbs_stream, xx_jetbbs_member, xx_jetbbs_decode, xx_jetbbs_path_safe)
bool xx_jetbbs_unpack_current_archive_record(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    return xx_archive_unpack_decoded_legacy(self, state, &xx_jetbbs_unpack_ops, pd);
}

void xx_jetbbs_free_archive_records_reading(Abstractformat *self, xx_archive_record_state *state)
{
    (void)self;
    xx_archive_record_state_free(state);
}
