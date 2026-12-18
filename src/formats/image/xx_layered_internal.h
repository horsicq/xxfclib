/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * Bounded PackBits shared by TIFF and Photoshop raster readers.
 * Extracted from TIFF; require complete input/output extents, including no-ops. */
#ifndef XX_LAYERED_INTERNAL_H
#define XX_LAYERED_INTERNAL_H
#include "xxfclib/formats/image/xx_image_codec.h"
#include <stdlib.h>
#include <string.h>

static inline bool xl_packbits(const uint8_t *s, size_t n, uint8_t *d, size_t z)
{
    size_t p = 0, q = 0;
    while (p < n) {
        unsigned c = s[p++];
        size_t run;
        if (c == 128) continue;
        run = c < 128 ? c + 1U : 257U - c;
        if (run > z - q) return false;
        if (c < 128) {
            if (run > n - p) return false;
            memcpy(d + q, s + p, run);
            p += run;
        } else {
            if (p == n) return false;
            memset(d + q, s[p++], run);
        }
        q += run;
    }
    return q == z;
}

/* Row length tables precede all encoded rows. Also used for PSD planes. */
static inline bool xl_rows(const uint8_t *s, size_t n, uint8_t *d,
                           size_t row, size_t count, bool wide, size_t *used)
{
    size_t unit = wide ? 4 : 2, p, i;
    if (count > n / unit) return false;
    p = count * unit;
    for (i = 0; i < count; ++i) {
        size_t z = wide ? xx_image_rd_u32be(s + i * unit) : xx_image_rd_u16be(s + i * unit);
        if (z > n - p || !xl_packbits(s + p, z, d + i * row, row)) return false;
        p += z;
    }
    *used = p;
    return true;
}
#endif
