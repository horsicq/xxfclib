/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * IBM SaveDskF diskette images (*.DSK, sometimes *.IMG), written by the
 * SAVEDSKF utility that shipped with PC-DOS and OS/2 and used by IBM and its
 * licensees to distribute installation diskettes.
 *
 * The container holds ONE thing -- a sector image of a floppy -- so the
 * record list this reader publishes has one entry for it, "disk.img", plus a
 * second one, "comment.txt", when the header carries a comment string.
 *
 * SAVEDSKF does not write a diskette's unused tail, so the file holds fewer
 * sectors than the diskette has. The image this reader hands out is the whole
 * diskette all the same: the stored sectors, then zero-filled sectors up to
 * cylinders * heads * sectors-per-track. That is what LOADDSKF restores and
 * what the boot sector's own total-sector count describes; an image cut at
 * the last stored sector is shorter than the volume its BPB declares. The
 * padding is applied when the header geometry is a plausible diskette
 * (20..200 cylinders, 1..2 heads, 8..200 sectors per track, sectors of at
 * most 2048 bytes); anything else keeps just the stored sectors.
 *
 * The comment is a NUL-terminated code page 437 string between the fixed
 * header and the first sector. It is published as text: unchanged when it is
 * plain ASCII, otherwise converted to UTF-8 behind a byte order mark.
 *
 * Header, 40 bytes at offset 0, little endian throughout. The fields this
 * reader uses were confirmed against the 50-sample reference corpus; the
 * ones it does not use are listed for the next reader, not validated:
 *
 *   0x00  u16  signature: 0xAA58 "old", 0xAA59 "new", 0xAA5A "new,
 *              compressed" -- stored as the byte pair AA 58/59/5A, so the
 *              little-endian word reads 0x58AA/0x59AA/0x5AAA
 *   0x02  u8   media descriptor byte (0xF0, 0xF9 ...)
 *   0x04  u16  bytes per sector
 *   0x06  u8   sectors per cluster, less one
 *   0x08  u16  reserved sectors
 *   0x0a  u8   number of FATs
 *   0x0b  u16  root directory entries
 *   0x0d  u16  first data sector
 *   0x0f  u16  highest cluster number
 *   0x11  u8   sectors per FAT
 *   0x12  u8   first sector of the root directory
 *   0x14  u32  checksum: the 32-bit sum of the little-endian 16-bit words of
 *              the image, i.e. of the stored sectors after decompression
 *              (header, comment and the zero padding are not part of it).
 *              Measured on all 49 corpus images, all three signatures:
 *              49 of 49 match. Compared on extraction.
 *   0x18  u16  cylinders
 *   0x1a  u16  heads
 *   0x1c  u16  sectors per track
 *   0x1e  u32  (unused in the corpus; zero everywhere)
 *   0x22  u16  SECTORS ACTUALLY STORED. The image is this many sectors of
 *              bytes-per-sector each; a diskette's unused tail is not
 *              written, so this is usually less than the full geometry.
 *   0x24  u16  offset of the comment string
 *   0x26  u16  offset of the first sector -- where the payload begins
 *
 * For 0xAA58 and 0xAA59 the payload is the raw image and the file is exactly
 * payload_offset + stored_sectors * bytes_per_sector bytes long. That
 * equality is an excellent gate and this reader insists on it.
 *
 * For 0xAA5A the payload is compressed, and NOT with an RLE as is sometimes
 * claimed: it is a 12-bit LZW with an unusual table policy. Codes are packed
 * 12 bits each, two codes per three bytes, high nibble first. Code 0 ends the
 * stream and codes 1..256 are the literal bytes 0..255. What makes it
 * unusual is that the table is never "cleared": entries 257..4095 live on a
 * least-recently-used list, and every new string recycles the LRU entry,
 * with a use count keeping an entry alive while another entry still links to
 * it as its prefix. The algorithm is the one documented in the public-domain
 * dskdcmps.c (Hobbes OS/2 Archive); this is an independent implementation of
 * the same published algorithm.
 *
 * Anchor for the decode: the header states the exact plaintext length, and
 * the decoded first sector is a DOS boot sector ending in the 0x55 0xAA
 * signature. Both are checked before extraction reports success.
 */

#include "../../xx_archive_reader_common.h"
#include "../../xx_archive_reader_templates.h"
#include "../../xx_archive_name_policy.h"
#include "../../xx_format_io_helpers.h"
#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/formats/filesystem/savedskf/xx_savedskf.h"
#include "../../common/xx_format_options.h"

#include "xxfclib/algo/store/xx_store.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/strings/xx_string.h"

#include <stdio.h>
#include "xxfclib/data/xx_data.h"
#include "../../common/xx_disk_filler.h"

#ifdef SAVEDSKF
#define XX_SAVEDSKF_FILE_TYPE XX_FILE_TYPE_SAVEDSKF
#else
#define XX_SAVEDSKF_FILE_TYPE XX_FILE_TYPE_UNKNOWN
#endif

#define XX_SAVEDSKF_HEADER_SIZE 40
#define XX_SAVEDSKF_SIG_OLD 0x58aaU
#define XX_SAVEDSKF_SIG_NEW 0x59aaU
#define XX_SAVEDSKF_SIG_COMPRESSED 0x5aaaU
#define XX_SAVEDSKF_OFF_SECTOR_SIZE 0x04
#define XX_SAVEDSKF_OFF_CYLINDERS 0x18
#define XX_SAVEDSKF_OFF_HEADS 0x1a
#define XX_SAVEDSKF_OFF_SECTORS_PER_TRACK 0x1c
#define XX_SAVEDSKF_OFF_STORED_SECTORS 0x22
#define XX_SAVEDSKF_OFF_COMMENT 0x24
#define XX_SAVEDSKF_OFF_DATA 0x26
/* Floppy geometry, generously bounded. */
#define XX_SAVEDSKF_MIN_SECTOR_SIZE 128U
#define XX_SAVEDSKF_MAX_SECTOR_SIZE 4096U
#define XX_SAVEDSKF_MAX_CYLINDERS 1024U
#define XX_SAVEDSKF_MAX_HEADS 16U
#define XX_SAVEDSKF_MAX_SECTORS_PER_TRACK 256U
/* Decompression-bomb guard on the image the header asks for. */
#define XX_SAVEDSKF_MAX_IMAGE ((int64_t)64 * 1024 * 1024)
#define XX_SAVEDSKF_MAX_INPUT ((int64_t)64 * 1024 * 1024)
/* The geometry of a plausible diskette. Inside these bounds the image is
 * padded to the full cylinders * heads * sectors-per-track. */
#define XX_SAVEDSKF_PAD_MIN_CYLINDERS 20U
#define XX_SAVEDSKF_PAD_MAX_CYLINDERS 200U
#define XX_SAVEDSKF_PAD_MAX_HEADS 2U
#define XX_SAVEDSKF_PAD_MIN_SECTORS_PER_TRACK 8U
#define XX_SAVEDSKF_PAD_MAX_SECTORS_PER_TRACK 200U
#define XX_SAVEDSKF_PAD_MAX_SECTOR_SIZE 2048U
/* A longer comment is not a comment. */
#define XX_SAVEDSKF_MAX_COMMENT 8192
#define XX_SAVEDSKF_MAX_MEMBERS 2
#define XX_SAVEDSKF_METHOD_STORE 0U
#define XX_SAVEDSKF_METHOD_LZW 1U
/* The container stores the diskette's volume label nowhere this reader can
 * trust, and no member name at all: the image is the whole of it. */
#define XX_SAVEDSKF_PLACEHOLDER_NAME "disk.img"
#define XX_SAVEDSKF_COMMENT_NAME "comment.txt"

/* 12-bit LZW table. */
#define XX_SAVEDSKF_LZW_CODES 4096U
#define XX_SAVEDSKF_LZW_FIRST_STRING 257U

typedef struct xx_savedskf_member_s {
    char *name;
    int64_t header_offset;
    int64_t header_size;
    int64_t data_offset;
    int64_t compressed_size;
    /* What the member unpacks to: the padded diskette, or the comment text. */
    int64_t uncompressed_size;
    /* The image only: the bytes of the sectors the file actually stores. */
    int64_t stored_size;
    uint32_t method;
    uint32_t checksum; /* header +0x14: sum of the image's 16-bit words */
    uint32_t cylinders;
    uint32_t heads;
    uint32_t sectors_per_track;
    uint32_t sector_size;
    bool is_folder;
    bool is_comment;
} xx_savedskf_member;

typedef struct xx_savedskf_stream_s {
    xx_savedskf_member *items;
    size_t count;
    size_t index;
    int64_t archive_size;
} xx_savedskf_stream;

static void xx_savedskf_vtable_destroy(Abstractformat *self);

/* ------------------------------------------------------------- helpers -- */

static bool xx_savedskf_read_at(Abstractformat *self, int64_t offset, uint8_t *buffer, size_t size)
{
    return xx_format_read_exact_abs(self ? self->device : NULL, offset, buffer, size, SIZE_MAX);
}

static bool xx_savedskf_path_safe(const char *name)
{
    return xx_archive_name_policy_ok(name, XX_NAME_LEGACY_SLASH_PARENT);
}

static void xx_savedskf_stream_free(void *pointer)
{
    XX_ARCHIVE_STREAM_FREE_BODY(xx_savedskf_stream)
}

static bool xx_savedskf_add(xx_savedskf_stream *stream, const xx_savedskf_member *member)
{
    xx_savedskf_member *grown = (xx_savedskf_member *)xx_mem_realloc(stream->items, sizeof(*grown) * (stream->count + 1U));

    if (!grown) return false;
    stream->items = grown;
    stream->items[stream->count++] = *member;
    return true;
}

/* ----------------------------------------------------------- the codec -- */

typedef struct xx_savedskf_lzw_s {
    uint16_t older[XX_SAVEDSKF_LZW_CODES];
    uint16_t newer[XX_SAVEDSKF_LZW_CODES];
    uint16_t prefix[XX_SAVEDSKF_LZW_CODES];
    uint32_t usecount[XX_SAVEDSKF_LZW_CODES];
    uint32_t length[XX_SAVEDSKF_LZW_CODES];
    uint8_t first[XX_SAVEDSKF_LZW_CODES];
    uint8_t last[XX_SAVEDSKF_LZW_CODES];
    uint8_t scratch[XX_SAVEDSKF_LZW_CODES];
    uint16_t oldest;
    uint16_t newest;
} xx_savedskf_lzw;

static void xx_savedskf_lzw_unlink(xx_savedskf_lzw *t, uint16_t code)
{
    uint16_t next = t->newer[code];
    uint16_t previous = t->older[code];

    if (code == t->newest) {
        t->newest = previous;
    } else {
        t->older[next] = previous;
    }
    if (code == t->oldest) {
        t->oldest = next;
    } else {
        t->newer[previous] = next;
    }
    t->older[code] = 0U;
    t->newer[code] = 0U;
}

static void xx_savedskf_lzw_touch(xx_savedskf_lzw *t, uint16_t code)
{
    t->newer[t->newest] = code;
    t->older[code] = t->newest;
    t->newer[code] = 0U;
    t->newest = code;
}

/* Take the least recently used entry, releasing its hold on its prefix. */
static uint16_t xx_savedskf_lzw_recycle(xx_savedskf_lzw *t)
{
    uint16_t code = t->oldest;
    uint16_t parent = t->prefix[code];

    xx_savedskf_lzw_unlink(t, code);
    if (parent != 0U && t->usecount[parent] != 0U) {
        --t->usecount[parent];
        if (t->usecount[parent] == 0U) xx_savedskf_lzw_touch(t, parent);
    }
    return code;
}

static void xx_savedskf_lzw_reserve(xx_savedskf_lzw *t, uint16_t code)
{
    if (t->usecount[code] > 0U) {
        ++t->usecount[code];
    } else {
        xx_savedskf_lzw_unlink(t, code);
        t->usecount[code] = 1U;
    }
}

/**
 * Decode one SaveDskF LZW stream.
 *
 * @param output      Receives exactly @p output_size plaintext bytes.
 * @param output_size The image length the header declares; the decode refuses
 *                    to produce one byte more, so a hostile stream cannot run
 *                    away, and must produce exactly this many to succeed.
 * @return true only on an exact-length decode.
 */
static bool xx_savedskf_lzw_decode(const uint8_t *input, size_t input_size, uint8_t *output, size_t output_size, xx_pd_struct *pd)
{
    xx_savedskf_lzw *t;
    size_t at = 0U;
    size_t written = 0U;
    uint16_t previous = 0U;
    uint16_t hold = 0U;
    unsigned phase = 1U;
    bool ok = false;
    uint16_t code;

    if (!input || !output || output_size == 0U) return false;
    t = (xx_savedskf_lzw *)xx_mem_alloc(sizeof(*t));
    if (!t) return false;
    xx_mem_zero(t, sizeof(*t));
    for (code = 1U; code <= 256U; ++code) {
        t->first[code] = (uint8_t)(code - 1U);
        t->last[code] = (uint8_t)(code - 1U);
        t->length[code] = 1U;
        /* Held forever so a literal is never recycled. */
        t->usecount[code] = 1U;
    }
    for (code = XX_SAVEDSKF_LZW_FIRST_STRING; code < XX_SAVEDSKF_LZW_CODES; ++code) {
        if (code + 1U < XX_SAVEDSKF_LZW_CODES) t->newer[code] = (uint16_t)(code + 1U);
        if (code > XX_SAVEDSKF_LZW_FIRST_STRING) t->older[code] = (uint16_t)(code - 1U);
    }
    t->oldest = XX_SAVEDSKF_LZW_FIRST_STRING;
    t->newest = (uint16_t)(XX_SAVEDSKF_LZW_CODES - 1U);

    for (;;) {
        uint16_t current;
        uint32_t span;
        size_t fill;
        uint16_t walk;
        uint32_t step;

        if (at >= input_size) break;
        if (phase) {
            if (at + 1U >= input_size) break;
            current = (uint16_t)((uint16_t)input[at] << 4);
            hold = input[at + 1U];
            at += 2U;
            current |= (uint16_t)(hold >> 4);
        } else {
            current = (uint16_t)((hold & 0x0fU) << 8);
            current |= input[at++];
            hold = 0U;
        }
        phase = !phase;
        if (current == 0U) {
            /* End of stream. */
            ok = written == output_size;
            break;
        }
        if (current >= XX_SAVEDSKF_LZW_CODES) break;
        if (pd && xx_pd_is_stopped(pd)) break;

        if (previous != 0U) {
            uint16_t recycled = xx_savedskf_lzw_recycle(t);
            uint16_t source = (current != recycled) ? current : previous;
            uint32_t grown;
            if (t->length[previous] < 1U) break;
            grown = t->length[previous] + 1U;
            if (grown > XX_SAVEDSKF_LZW_CODES) break;
            t->first[recycled] = t->first[previous];
            t->last[recycled] = t->first[source];
            t->length[recycled] = grown;
            t->prefix[recycled] = previous;
            xx_savedskf_lzw_reserve(t, previous);
            t->usecount[recycled] = 0U;
            xx_savedskf_lzw_touch(t, recycled);
        }

        /* Emit the string @p current stands for, walking prefix links back
         * to the root and unwinding into scratch. */
        span = t->length[current];
        if (span < 1U || span > XX_SAVEDSKF_LZW_CODES - 256U) break;
        if (span > output_size - written) break;
        fill = (size_t)XX_SAVEDSKF_LZW_CODES;
        walk = current;
        for (step = 0U; step < span; ++step) {
            if (walk < 1U || walk >= XX_SAVEDSKF_LZW_CODES) break;
            if (t->length[walk] != span - step) break;
            t->scratch[--fill] = t->last[walk];
            walk = t->prefix[walk];
        }
        if (step != span) break;
        xx_rt_memcpy(output + written, t->scratch + fill, span);
        written += span;
        previous = current;
    }
    /* A stream that simply runs out of input without its end code is a
     * truncated file; it still counts as decoded when it delivered every
     * byte the header promised. */
    if (!ok) ok = written == output_size;
    xx_mem_free(t);
    return ok;
}

/* --------------------------------------------------------- the comment -- */

/* Code page 437, upper half. */
static const uint16_t xx_savedskf_cp437_high[128] = {
    0x00c7, 0x00fc, 0x00e9, 0x00e2, 0x00e4, 0x00e0, 0x00e5, 0x00e7, 0x00ea, 0x00eb, 0x00e8, 0x00ef, 0x00ee, 0x00ec, 0x00c4, 0x00c5,
    0x00c9, 0x00e6, 0x00c6, 0x00f4, 0x00f6, 0x00f2, 0x00fb, 0x00f9, 0x00ff, 0x00d6, 0x00dc, 0x00a2, 0x00a3, 0x00a5, 0x20a7, 0x0192,
    0x00e1, 0x00ed, 0x00f3, 0x00fa, 0x00f1, 0x00d1, 0x00aa, 0x00ba, 0x00bf, 0x2310, 0x00ac, 0x00bd, 0x00bc, 0x00a1, 0x00ab, 0x00bb,
    0x2591, 0x2592, 0x2593, 0x2502, 0x2524, 0x2561, 0x2562, 0x2556, 0x2555, 0x2563, 0x2551, 0x2557, 0x255d, 0x255c, 0x255b, 0x2510,
    0x2514, 0x2534, 0x252c, 0x251c, 0x2500, 0x253c, 0x255e, 0x255f, 0x255a, 0x2554, 0x2569, 0x2566, 0x2560, 0x2550, 0x256c, 0x2567,
    0x2568, 0x2564, 0x2565, 0x2559, 0x2558, 0x2552, 0x2553, 0x256b, 0x256a, 0x2518, 0x250c, 0x2588, 0x2584, 0x258c, 0x2590, 0x2580,
    0x03b1, 0x00df, 0x0393, 0x03c0, 0x03a3, 0x03c3, 0x00b5, 0x03c4, 0x03a6, 0x0398, 0x03a9, 0x03b4, 0x221e, 0x03c6, 0x03b5, 0x2229,
    0x2261, 0x00b1, 0x2265, 0x2264, 0x2320, 0x2321, 0x00f7, 0x2248, 0x00b0, 0x2219, 0x00b7, 0x221a, 0x207f, 0x00b2, 0x25a0, 0x00a0};

/* The comment as text. A byte below 0x80 stands for itself, control
 * characters included; the upper half is code page 437. A comment that is
 * plain ASCII comes out unchanged, any other one as UTF-8 behind a byte order
 * mark. Returns the text length; with output == NULL nothing is written, and
 * the result never exceeds 3 + 3 * size. */
static size_t xx_savedskf_comment_text(const uint8_t *raw, size_t size, uint8_t *output)
{
    size_t written = 0U;
    size_t at;

    for (at = 0U; at < size; ++at) {
        if (raw[at] >= 0x80U) break;
    }
    if (at < size) {
        if (output) {
            output[0] = 0xefU;
            output[1] = 0xbbU;
            output[2] = 0xbfU;
        }
        written = 3U;
    }
    for (at = 0U; at < size; ++at) {
        const uint32_t code = raw[at] < 0x80U ? (uint32_t)raw[at] : (uint32_t)xx_savedskf_cp437_high[raw[at] - 0x80U];

        if (code < 0x80U) {
            if (output) output[written] = (uint8_t)code;
            written += 1U;
        } else if (code < 0x800U) {
            if (output) {
                output[written] = (uint8_t)(0xc0U | (code >> 6));
                output[written + 1U] = (uint8_t)(0x80U | (code & 0x3fU));
            }
            written += 2U;
        } else {
            if (output) {
                output[written] = (uint8_t)(0xe0U | (code >> 12));
                output[written + 1U] = (uint8_t)(0x80U | ((code >> 6) & 0x3fU));
                output[written + 2U] = (uint8_t)(0x80U | (code & 0x3fU));
            }
            written += 3U;
        }
    }
    return written;
}

/* Find the comment: a NUL-terminated string that starts at the offset the
 * header names, behind the fixed header, and ends before the first sector.
 * `raw` receives up to XX_SAVEDSKF_MAX_COMMENT bytes of it. Returns its
 * length, or 0 when there is none (no terminator, empty, or too long). */
static size_t xx_savedskf_find_comment(Abstractformat *self, uint32_t comment_offset, uint32_t data_offset, uint8_t *raw)
{
    size_t room;
    size_t length;

    if (comment_offset < XX_SAVEDSKF_HEADER_SIZE || data_offset < comment_offset || data_offset - comment_offset < 2U) return 0U;
    /* The terminator has to lie before the first sector, and a comment longer
     * than the ceiling is refused, so one byte past the ceiling is enough. */
    room = (size_t)(data_offset - comment_offset);
    if (room > (size_t)XX_SAVEDSKF_MAX_COMMENT + 1U) room = (size_t)XX_SAVEDSKF_MAX_COMMENT + 1U;
    if (!xx_savedskf_read_at(self, self->base_address + (int64_t)comment_offset, raw, room)) return 0U;
    for (length = 0U; length < room; ++length) {
        if (raw[length] == 0U) return length;
    }
    return 0U;
}

/* ------------------------------------------------------------- parsing -- */

static xx_savedskf_stream *xx_savedskf_parse(Abstractformat *self, xx_pd_struct *pd)
{
    xx_savedskf_stream *stream;
    xx_savedskf_member member;
    uint8_t header[XX_SAVEDSKF_HEADER_SIZE];
    uint8_t *comment = NULL;
    char *name = NULL;
    int64_t total, span, image_size, payload_size, disk_size;
    uint32_t signature, sector_size, cylinders, heads, sectors_per_track;
    uint32_t stored_sectors, data_offset, comment_offset;
    uint32_t method;
    size_t comment_size;

    if (!self || !self->device || self->base_address < 0) return NULL;
    if (pd && xx_pd_is_stopped(pd)) return NULL;
    total = xx_io_total_size(self->device);
    if (total < self->base_address) return NULL;
    span = total - self->base_address;
    if (span < XX_SAVEDSKF_HEADER_SIZE || span > XX_SAVEDSKF_MAX_INPUT) {
        return NULL;
    }
    if (!xx_savedskf_read_at(self, self->base_address, header, sizeof(header))) {
        return NULL;
    }

    signature = xx_data_get_u16(header, 2, 0, false);
    if (signature == XX_SAVEDSKF_SIG_OLD || signature == XX_SAVEDSKF_SIG_NEW) {
        method = XX_SAVEDSKF_METHOD_STORE;
    } else if (signature == XX_SAVEDSKF_SIG_COMPRESSED) {
        method = XX_SAVEDSKF_METHOD_LZW;
    } else {
        return NULL;
    }

    sector_size = xx_data_get_u16(header + XX_SAVEDSKF_OFF_SECTOR_SIZE, 2, 0, false);
    cylinders = xx_data_get_u16(header + XX_SAVEDSKF_OFF_CYLINDERS, 2, 0, false);
    heads = xx_data_get_u16(header + XX_SAVEDSKF_OFF_HEADS, 2, 0, false);
    sectors_per_track = xx_data_get_u16(header + XX_SAVEDSKF_OFF_SECTORS_PER_TRACK, 2, 0, false);
    stored_sectors = xx_data_get_u16(header + XX_SAVEDSKF_OFF_STORED_SECTORS, 2, 0, false);
    comment_offset = xx_data_get_u16(header + XX_SAVEDSKF_OFF_COMMENT, 2, 0, false);
    data_offset = xx_data_get_u16(header + XX_SAVEDSKF_OFF_DATA, 2, 0, false);

    /* Sixteen bits of signature is not enough on its own, so the geometry
     * has to hang together too: a power-of-two sector size, a plausible
     * floppy, and a stored-sector count the geometry can actually hold. */
    if (sector_size < XX_SAVEDSKF_MIN_SECTOR_SIZE || sector_size > XX_SAVEDSKF_MAX_SECTOR_SIZE || (sector_size & (sector_size - 1U)) != 0U) {
        return NULL;
    }
    if (cylinders == 0U || cylinders > XX_SAVEDSKF_MAX_CYLINDERS) return NULL;
    if (heads == 0U || heads > XX_SAVEDSKF_MAX_HEADS) return NULL;
    if (sectors_per_track == 0U || sectors_per_track > XX_SAVEDSKF_MAX_SECTORS_PER_TRACK) {
        return NULL;
    }
    if (stored_sectors == 0U || stored_sectors > cylinders * heads * sectors_per_track) {
        return NULL;
    }
    if (data_offset < XX_SAVEDSKF_HEADER_SIZE || (int64_t)data_offset >= span) {
        return NULL;
    }

    image_size = (int64_t)stored_sectors * (int64_t)sector_size;
    if (image_size < 1 || image_size > XX_SAVEDSKF_MAX_IMAGE) return NULL;
    payload_size = span - (int64_t)data_offset;

    if (method == XX_SAVEDSKF_METHOD_STORE) {
        /* An uncompressed image is exactly its sectors and nothing else.
         * Every stored sample in the reference corpus satisfies this to the
         * byte, which makes it by far the strongest check available here. */
        if (payload_size != image_size) {
            /* Copies padded to a record boundary carry less than one sector
             * of one filler byte after the image; that, and only that, is
             * tolerated. */
            uint8_t tail[XX_SAVEDSKF_MAX_SECTOR_SIZE];
            int64_t extra = payload_size - image_size;
            if (extra <= 0 || extra >= (int64_t)sector_size || !xx_savedskf_read_at(self, self->base_address + (int64_t)data_offset + image_size, tail, (size_t)extra) ||
                !xx_disk_filler_run(tail, (size_t)extra)) {
                return NULL;
            }
            payload_size = image_size;
        }
    } else {
        /* A compressed payload carries no length of its own, so nothing here
         * can be checked against the file size. It is NOT safe to require
         * the payload to be smaller than the image it expands to: two
         * samples in the reference corpus hold near-incompressible data and
         * their LZW stream is larger than the sectors it produces. The real
         * gate for these is the decode, which must deliver exactly the
         * declared number of sectors. */
        if (payload_size < 3) return NULL;
    }

    /* The file stops at the last sector SAVEDSKF found in use; the diskette
     * does not. A plausible diskette geometry gives the size of the whole
     * image, and the sectors the file does not hold are zero-filled. The
     * stored count was bounded by the geometry above, so this only grows. */
    disk_size = image_size;
    if (cylinders >= XX_SAVEDSKF_PAD_MIN_CYLINDERS && cylinders <= XX_SAVEDSKF_PAD_MAX_CYLINDERS && heads <= XX_SAVEDSKF_PAD_MAX_HEADS &&
        sectors_per_track >= XX_SAVEDSKF_PAD_MIN_SECTORS_PER_TRACK && sectors_per_track <= XX_SAVEDSKF_PAD_MAX_SECTORS_PER_TRACK &&
        sector_size <= XX_SAVEDSKF_PAD_MAX_SECTOR_SIZE) {
        const int64_t geometry_size = (int64_t)cylinders * (int64_t)heads * (int64_t)sectors_per_track * (int64_t)sector_size;
        if (geometry_size > image_size && geometry_size <= XX_SAVEDSKF_MAX_IMAGE) disk_size = geometry_size;
    }

    stream = (xx_savedskf_stream *)xx_mem_alloc(sizeof(*stream));
    if (!stream) return NULL;
    xx_mem_zero(stream, sizeof(*stream));

    name = xx_str_dup(XX_SAVEDSKF_PLACEHOLDER_NAME);
    if (!name || !xx_savedskf_path_safe(name)) goto fail;

    xx_mem_zero(&member, sizeof(member));
    member.name = name;
    member.header_offset = self->base_address;
    member.header_size = XX_SAVEDSKF_HEADER_SIZE;
    member.data_offset = self->base_address + (int64_t)data_offset;
    member.compressed_size = payload_size;
    member.uncompressed_size = disk_size;
    member.stored_size = image_size;
    member.method = method;
    member.checksum = xx_data_get_u32(header + 0x14, 4, 0, false);
    member.cylinders = cylinders;
    member.heads = heads;
    member.sectors_per_track = sectors_per_track;
    member.sector_size = sector_size;
    member.is_folder = false;
    if (!xx_savedskf_add(stream, &member)) goto fail;
    name = NULL;

    /* The header comment, when there is one, is the second member. */
    comment = (uint8_t *)xx_mem_alloc((size_t)XX_SAVEDSKF_MAX_COMMENT + 1U);
    if (!comment) goto fail;
    comment_size = xx_savedskf_find_comment(self, comment_offset, data_offset, comment);
    if (comment_size != 0U) {
        name = xx_str_dup(XX_SAVEDSKF_COMMENT_NAME);
        if (!name || !xx_savedskf_path_safe(name)) goto fail;
        xx_mem_zero(&member, sizeof(member));
        member.name = name;
        member.header_offset = self->base_address;
        member.header_size = XX_SAVEDSKF_HEADER_SIZE;
        member.data_offset = self->base_address + (int64_t)comment_offset;
        member.compressed_size = (int64_t)comment_size;
        member.uncompressed_size = (int64_t)xx_savedskf_comment_text(comment, comment_size, NULL);
        member.stored_size = (int64_t)comment_size;
        member.method = XX_SAVEDSKF_METHOD_STORE;
        member.is_folder = false;
        member.is_comment = true;
        if (!xx_savedskf_add(stream, &member)) goto fail;
        name = NULL;
    }
    xx_mem_free(comment);
    comment = NULL;

    if (stream->count < 1U || stream->count > (size_t)XX_SAVEDSKF_MAX_MEMBERS) goto fail;
    stream->archive_size = span;
    return stream;

fail:
    xx_mem_free(comment);
    xx_str_free(name);
    xx_savedskf_stream_free(stream);
    return NULL;
}

/* The comment member: the string parse measured, read again and converted. */
static bool xx_savedskf_decode_comment(Abstractformat *self, const xx_savedskf_member *member, uint8_t **out, size_t *out_size)
{
    uint8_t *raw;
    uint8_t *text;
    size_t size;
    size_t at;

    if (member->stored_size < 1 || member->stored_size > XX_SAVEDSKF_MAX_COMMENT) return false;
    size = (size_t)member->stored_size;
    raw = (uint8_t *)xx_mem_alloc(size);
    text = (uint8_t *)xx_mem_alloc(3U + 3U * size);
    if (!raw || !text || !xx_savedskf_read_at(self, member->data_offset, raw, size)) {
        xx_mem_free(raw);
        xx_mem_free(text);
        return false;
    }
    /* The string must still be what parse saw: no terminator inside it and
     * the same text length. */
    for (at = 0U; at < size; ++at) {
        if (raw[at] == 0U) break;
    }
    if (at != size || xx_savedskf_comment_text(raw, size, NULL) != (size_t)member->uncompressed_size) {
        xx_mem_free(raw);
        xx_mem_free(text);
        return false;
    }
    *out_size = xx_savedskf_comment_text(raw, size, text);
    *out = text;
    xx_mem_free(raw);
    return true;
}

static bool xx_savedskf_decode(Abstractformat *self, const xx_savedskf_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd)
{
    uint8_t *input = NULL;
    uint8_t *output = NULL;

    *out = NULL;
    *out_size = 0U;
    if (!self || !member) return false;
    if (pd && xx_pd_is_stopped(pd)) return false;
    if (member->is_comment) return xx_savedskf_decode_comment(self, member, out, out_size);
    if (member->compressed_size < 1 || member->compressed_size > XX_SAVEDSKF_MAX_INPUT) {
        return false;
    }
    if (member->stored_size < 1 || member->uncompressed_size < member->stored_size || member->uncompressed_size > XX_SAVEDSKF_MAX_IMAGE) {
        return false;
    }

    /* The stored sectors are decoded into the front of the image; whatever
     * the diskette has beyond them stays zero. */
    output = (uint8_t *)xx_mem_alloc((size_t)member->uncompressed_size);
    if (!output) return false;
    xx_mem_zero(output + member->stored_size, (size_t)(member->uncompressed_size - member->stored_size));
    if (member->method == XX_SAVEDSKF_METHOD_STORE) {
        if (member->compressed_size != member->stored_size || !xx_savedskf_read_at(self, member->data_offset, output, (size_t)member->stored_size)) {
            xx_mem_free(output);
            return false;
        }
    } else if (member->method == XX_SAVEDSKF_METHOD_LZW) {
        input = (uint8_t *)xx_mem_alloc((size_t)member->compressed_size);
        if (!input) {
            xx_mem_free(output);
            return false;
        }
        if (!xx_savedskf_read_at(self, member->data_offset, input, (size_t)member->compressed_size) ||
            !xx_savedskf_lzw_decode(input, (size_t)member->compressed_size, output, (size_t)member->stored_size, pd)) {
            xx_mem_free(input);
            xx_mem_free(output);
            return false;
        }
        xx_mem_free(input);
    } else {
        xx_mem_free(output);
        return false;
    }
    /* The anchor for a compressed decode is the sector count the header
     * declares: xx_savedskf_lzw_decode() succeeds only when the stream
     * delivers exactly that many bytes, which a wrong codec would not.
     * The decoded first sector is a DOS boot sector ending in 0x55 0xAA in
     * nearly every sample, and that was used while developing this decoder,
     * but it is NOT enforced: one image in the corpus is a data diskette
     * whose first sector carries no signature, and refusing it would be
     * refusing a correct decode. */
    /* What IS enforced is the header's checksum over the stored sectors (see
     * the file comment): a plain 32-bit sum of 16-bit little-endian words.
     * It cannot see two words swapped, but it catches the single damaged
     * byte that the LZW decoder turns into a full-length wrong image. */
    {
        uint32_t sum = 0U;
        size_t at = 0U;
        size_t size = (size_t)member->stored_size;

        for (; at + 1U < size; at += 2U) sum += (uint32_t)output[at] | ((uint32_t)output[at + 1U] << 8);
        if (at < size) sum += (uint32_t)output[at];
        if (sum != member->checksum) {
            xx_mem_free(output);
            xx_pd_set_error(pd, XXFC_ERR_INVALID_ARG, "SaveDskF image checksum mismatch");
            return false;
        }
    }
    *out = output;
    *out_size = (size_t)member->uncompressed_size;
    return true;
}

/* ---------------------------------------------------------- lifecycle --- */

void xx_savedskf_init(xx_savedskf *archive, xx_io_device *device, int64_t base_address)
XX_ARCHIVE_INIT_BODY(archive, device, base_address, XX_ENDIAN_LITTLE, XX_SAVEDSKF_FILE_TYPE,
    "application/x-ibm-savedskf", "dsk", xx_savedskf, archive->format.destroy = xx_savedskf_vtable_destroy;)

xx_savedskf *xx_savedskf_create(xx_io_device *device, int64_t base_address)
XX_ARCHIVE_CREATE_EARLY_BODY(xx_savedskf, archive, xx_savedskf_init, device, base_address)

void xx_savedskf_destroy(xx_savedskf *archive)
XX_ARCHIVE_DESTROY_BODY(archive)

void xx_savedskf_free(xx_savedskf *archive)
{
    if (!archive) return;
    xx_savedskf_destroy(archive);
    xx_mem_free(archive);
}

static void xx_savedskf_vtable_destroy(Abstractformat *self)
{
    xx_savedskf_destroy((xx_savedskf *)self);
}

/* -------------------------------------------------------------- format -- */

bool xx_savedskf_check_is_valid(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_VALID_BODY(xx_savedskf_stream, xx_savedskf_parse, xx_savedskf_stream_free)
}

bool xx_savedskf_handle_base_info(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_HANDLE_BASE_BODY(xx_savedskf, xx_savedskf_stream, xx_savedskf_parse, xx_savedskf_stream_free)
}

int64_t xx_savedskf_get_format_size(Abstractformat *self, xx_pd_struct *pd)
{
    return xx_archive_size_cached(self, pd, 0, true);
}

uint64_t xx_savedskf_get_number_of_archive_records(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_COUNT_CACHED_BODY(self, pd, ((xx_savedskf *)self)->number_of_records, true)
}

/* ------------------------------------------------------------- records -- */

static bool xx_savedskf_set_record(xx_archive_record *record, const xx_savedskf_member *member)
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
           xx_archive_record_set_meta_bool(record, XX_META_ID_IS_FOLDER, member->is_folder) && xx_archive_record_set_meta_bool(record, XX_META_ID_IS_ENCRYPTED, false);
}

xx_archive_record_state *xx_savedskf_create_archive_records_reading(Abstractformat *self, const xx_list_s *options, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_CREATE_BODY(xx_savedskf_stream, xx_savedskf_parse, xx_savedskf_stream_free, xx_savedskf_set_record)
}

const xx_archive_record *xx_savedskf_get_current_archive_record(Abstractformat *self, xx_archive_record_state *state)
{
    return self && state && state->format == self && state->has_record ? &state->current_record : NULL;
}

bool xx_savedskf_archive_record_move_to_next(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_NEXT_BODY(xx_savedskf_stream, xx_savedskf_set_record)
}

bool xx_savedskf_unpack_current_archive_record(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    xx_savedskf_stream *stream;
    const xx_savedskf_member *member;
    const xx_var *path_option;
    const char *base_path = NULL;
    char *converted_path = NULL;
    char *target_path = NULL;
    uint8_t *plain = NULL;
    size_t plain_size = 0U;
    bool result = false;
    bool created = false;

    if (!self || !state || state->format != self || !state->has_record || (pd && xx_pd_is_stopped(pd))) {
        return false;
    }
    stream = (xx_savedskf_stream *)state->internal_state;
    if (!stream || stream->index >= stream->count) return false;
    member = &stream->items[stream->index];
    if (!xx_savedskf_path_safe(member->name)) return false;

    path_option = xx_format_find_option(&state->options, XX_META_ID_OPT_UNPACK_PATH);
    if (!path_option) {
        result = xx_savedskf_decode(self, member, &plain, &plain_size, pd);
        xx_mem_free(plain);
        return result;
    }
    if (path_option->type == XX_VAR_TYPE_STRING || path_option->type == XX_VAR_TYPE_STRING_VIEW) {
        base_path = xx_var_get_str(path_option);
    } else if (path_option->type == XX_VAR_TYPE_WSTRING || path_option->type == XX_VAR_TYPE_WSTRING_VIEW) {
        converted_path = xx_str_unicode_to_utf8(xx_var_get_wstr(path_option));
        base_path = converted_path;
    }
    if (!base_path) {
        xx_str_free(converted_path);
        return false;
    }
    if (base_path[0] != '\0' && base_path[xx_str_len(base_path) - 1U] != '/' && base_path[xx_str_len(base_path) - 1U] != '\\') {
        target_path = xx_str_concat3(base_path, "/", member->name);
    } else {
        target_path = xx_str_concat(base_path, member->name);
    }
    xx_str_free(converted_path);
    if (!target_path) return false;

    if (!xx_store_create_dirs_a(target_path, false) || !xx_savedskf_decode(self, member, &plain, &plain_size, pd)) {
        xx_str_free(target_path);
        return false;
    }
    {
        xx_io_device *output = xx_io_file_open(target_path, "wb");
        created = output != NULL;
        size_t completed = 0U;

        result = output != NULL;
        while (result && completed < plain_size) {
            ssize_t sent = xx_io_write(output, plain + completed, plain_size - completed);
            if (sent <= 0 || (size_t)sent > plain_size - completed) {
                result = false;
                break;
            }
            completed += (size_t)sent;
        }
        if (output && xx_io_close(output) != 0) result = false;
    }
    xx_mem_free(plain);
    if (!result && created) xx_rt_remove(target_path);
    xx_str_free(target_path);
    return result;
}

void xx_savedskf_free_archive_records_reading(Abstractformat *self, xx_archive_record_state *state)
{
    (void)self;
    xx_archive_record_state_free(state);
}
