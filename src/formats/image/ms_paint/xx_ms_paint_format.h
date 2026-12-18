/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Microsoft Paint (.msp) header checks shared by the codec and the reader.
 * 32-byte header of 16 little-endian words: key "DanM" (version 1) or "LinS"
 * (version 2), width, height, bitmap and printer aspect ratios, printer
 * size, reserved, checksum (the XOR of all 16 words is 0), padding.
 */
#ifndef XX_MS_PAINT_FORMAT_H
#define XX_MS_PAINT_FORMAT_H

#include "xxfclib/formats/image/xx_image_codec.h"

#include <string.h>

static XXFC_MAYBE_UNUSED int msp_probe(const uint8_t *d, size_t n)
{
    unsigned x = 0, i;
    if (n < 32 || (memcmp(d, "DanM", 4) != 0 && memcmp(d, "LinS", 4) != 0)) return 0;
    for (i = 0; i < 32; i += 2) x ^= xx_image_rd_u16le(d + i);
    if (x != 0 || !xx_image_rd_u16le(d + 4) || !xx_image_rd_u16le(d + 6)) return 0;
    return 100;
}

/* Size of the bitmap data: version 1 rows, version 2 the row map's sum. */
static XXFC_MAYBE_UNUSED bool msp_reader_check(const uint8_t *d, size_t n, int64_t total, int64_t *size)
{
    unsigned w, h, y;
    uint64_t end;
    if (msp_probe(d, n) <= 0) return false;
    w = xx_image_rd_u16le(d + 4);
    h = xx_image_rd_u16le(d + 6);
    if (d[0] == 'D') {
        end = 32U + (uint64_t)((w + 7U) / 8U) * h;
    } else {
        end = 32U + 2U * (uint64_t)h;
        if (end > n) return false;
        for (y = 0; y < h; ++y) end += xx_image_rd_u16le(d + 32 + 2 * y);
    }
    if (end > (uint64_t)total) return false;
    *size = (int64_t)end;
    return true;
}

#endif
