/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Minimal S3TC (BC1 / DXT1, BC2 / DXT3, BC3 / DXT5) block decoding for the
 * BLP and FTEX codecs: 565 colours expanded with bit replication, the
 * interpolated colours (2 a + b) / 3 and (a + b) / 2 (integer), BC1 index 3
 * transparent black when colour0 <= colour1.  (The dds codec keeps its own
 * static copy; a shared block decoder library is planned by the textures
 * lane.)
 */
#ifndef XX_BCN_LITE_H
#define XX_BCN_LITE_H

#include "xxfclib/formats/image/xx_image_codec.h"

static inline void xx_bcl_565(unsigned c, uint8_t *rgb)
{
    unsigned r = (c >> 11) & 31U, g = (c >> 5) & 63U, b = c & 31U;
    rgb[0] = (uint8_t)((r << 3) | (r >> 2));
    rgb[1] = (uint8_t)((g << 2) | (g >> 4));
    rgb[2] = (uint8_t)((b << 3) | (b >> 2));
}

/* Colour part of a block (8 bytes) into 16 RGBA pixels. bc1: 3-colour +
 * transparent mode allowed. */
static inline void xx_bcl_color(const uint8_t *b, bool bc1, uint8_t out[16][4])
{
    unsigned c0 = xx_image_rd_u16le(b), c1 = xx_image_rd_u16le(b + 2), k, i;
    uint32_t bits = xx_image_rd_u32le(b + 4);
    uint8_t pal[4][4];
    xx_bcl_565(c0, pal[0]);
    xx_bcl_565(c1, pal[1]);
    pal[0][3] = pal[1][3] = pal[2][3] = pal[3][3] = 255;
    for (k = 0; k < 3; ++k) {
        if (c0 > c1 || !bc1) {
            pal[2][k] = (uint8_t)((2U * pal[0][k] + pal[1][k]) / 3U);
            pal[3][k] = (uint8_t)((pal[0][k] + 2U * pal[1][k]) / 3U);
        } else {
            pal[2][k] = (uint8_t)((pal[0][k] + pal[1][k]) / 2U);
            pal[3][k] = 0;
        }
    }
    if (!(c0 > c1 || !bc1)) pal[3][3] = 0;
    for (i = 0; i < 16; ++i) {
        unsigned s = (bits >> (2U * i)) & 3U;
        out[i][0] = pal[s][0];
        out[i][1] = pal[s][1];
        out[i][2] = pal[s][2];
        out[i][3] = pal[s][3];
    }
}

/* fmt 1 = BC1, 2 = BC2, 3 = BC3; data holds ((w+3)/4) * ((h+3)/4) blocks.
 * Returns false when data is too short. */
static inline bool xx_bcl_decode(int fmt, const uint8_t *data, size_t n, uint32_t w, uint32_t h, uint8_t *rgba)
{
    uint32_t bw = (w + 3U) / 4U, bh = (h + 3U) / 4U, bx, by;
    size_t bs = fmt == 1 ? 8U : 16U;
    if ((uint64_t)bw * bh * bs > n) return false;
    for (by = 0; by < bh; ++by) {
        for (bx = 0; bx < bw; ++bx) {
            const uint8_t *b = data + ((size_t)by * bw + bx) * bs;
            uint8_t px[16][4];
            unsigned i;
            if (fmt == 1) {
                xx_bcl_color(b, true, px);
            } else {
                xx_bcl_color(b + 8, false, px);
                if (fmt == 2) {
                    for (i = 0; i < 16; ++i) px[i][3] = (uint8_t)(((b[i >> 1] >> ((i & 1U) * 4U)) & 15U) * 17U);
                } else {
                    unsigned a0 = b[0], a1 = b[1], k;
                    uint8_t ap[8];
                    uint64_t abits = 0;
                    for (k = 0; k < 6; ++k) abits |= (uint64_t)b[2 + k] << (8U * k);
                    ap[0] = (uint8_t)a0;
                    ap[1] = (uint8_t)a1;
                    if (a0 > a1) {
                        for (k = 1; k < 7; ++k) ap[k + 1] = (uint8_t)(((7U - k) * a0 + k * a1) / 7U);
                    } else {
                        for (k = 1; k < 5; ++k) ap[k + 1] = (uint8_t)(((5U - k) * a0 + k * a1) / 5U);
                        ap[6] = 0;
                        ap[7] = 255;
                    }
                    for (i = 0; i < 16; ++i) px[i][3] = ap[(abits >> (3U * i)) & 7U];
                }
            }
            for (i = 0; i < 16; ++i) {
                uint32_t x = bx * 4U + (i & 3U), y = by * 4U + (i >> 2);
                if (x < w && y < h) {
                    uint8_t *dst = rgba + ((size_t)y * w + x) * 4U;
                    dst[0] = px[i][0];
                    dst[1] = px[i][1];
                    dst[2] = px[i][2];
                    dst[3] = px[i][3];
                }
            }
        }
    }
    return true;
}

#endif
