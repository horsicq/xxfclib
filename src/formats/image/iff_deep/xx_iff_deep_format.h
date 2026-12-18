/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * IFF "FORM....DEEP" (TVPaint / Amiga deep images), checks shared by the
 * codec and the reader.  Chunks (big endian, padded to even): DGBL {u16
 * width, u16 height, u16 compression (0 none, 1 RLE, 2 Huffman, 3 dynamic
 * Huffman, 4 JPEG, 5 TVDC), u8 x aspect, u8 y aspect}; DPEL {u32 count,
 * count x {u16 type (1 R, 2 G, 3 B, 4 alpha, ...), u16 bits}}; DLOC {u16 w,
 * u16 h, i16 x, i16 y}; TVDC {16 x i16 delta table}; DBOD (pixels).
 */
#ifndef XX_IFF_DEEP_FORMAT_H
#define XX_IFF_DEEP_FORMAT_H

#include "xxfclib/formats/image/xx_image_codec.h"

#include <string.h>

/* Finds chunk id (first occurrence) in the FORM body; returns its data. */
static XXFC_MAYBE_UNUSED const uint8_t *xx_iff_chunk(const uint8_t *d, size_t n, const char *id, uint32_t *len)
{
    size_t at = 12, end;
    if (n < 12) return NULL;
    end = (size_t)xx_image_rd_u32be(d + 4) + 8U;
    if (end > n) end = n;
    while (at + 8 <= end) {
        uint32_t l = xx_image_rd_u32be(d + at + 4);
        if (l > end - at - 8) l = (uint32_t)(end - at - 8); /* truncated last chunk */
        if (memcmp(d + at, id, 4) == 0) {
            *len = l;
            return d + at + 8;
        }
        at += 8U + (size_t)l + (l & 1U);
    }
    return NULL;
}

static XXFC_MAYBE_UNUSED bool deep_header_ok(const uint8_t *d, size_t n)
{
    const uint8_t *g;
    uint32_t len;
    if (n < 12 + 8 + 8 || memcmp(d, "FORM", 4) != 0 || memcmp(d + 8, "DEEP", 4) != 0) return false;
    g = xx_iff_chunk(d, n, "DGBL", &len);
    if (!g || len < 8) return false;
    return xx_image_rd_u16be(g) && xx_image_rd_u16be(g + 2);
}

static XXFC_MAYBE_UNUSED int deep_probe(const uint8_t *d, size_t n)
{
    return deep_header_ok(d, n) ? 90 : 0;
}

static XXFC_MAYBE_UNUSED bool deep_reader_check(const uint8_t *d, size_t n, int64_t total, int64_t *size)
{
    uint64_t end;
    if (!deep_header_ok(d, n)) return false;
    end = (uint64_t)xx_image_rd_u32be(d + 4) + 8U;
    *size = (int64_t)(end < (uint64_t)total ? end : (uint64_t)total);
    return true;
}

#endif
