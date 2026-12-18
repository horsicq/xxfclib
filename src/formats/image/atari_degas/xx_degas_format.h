/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Header validation shared by the image codec and the xxfclib reader.
 */
#ifndef XX_DEGAS_FORMAT_H
#define XX_DEGAS_FORMAT_H

#include "../xx_atari_st.h"

#include <string.h>

#define DEGAS_HEADER 34U
#define DEGAS_SIZE (DEGAS_HEADER + XX_ST_SCREEN_SIZE)
#define DEGAS_ELITE_SIZE (DEGAS_SIZE + 32U)

static bool degas_header_ok(const uint8_t *d, size_t n, bool *compressed, unsigned *res)
{
    unsigned w;
    if (n < DEGAS_HEADER + 1U) return false;
    w = xx_image_rd_u16be(d);
    *compressed = (w & 0x8000U) != 0;
    *res = w & 0x7FFFU;
    if (*res > 2) return false;
    return *res == 2 || xx_st_palette_valid(d + 2, 16); /* mono: palette unused */
}

static int degas_probe(const uint8_t *d, size_t n)
{
    bool compressed;
    unsigned res;
    if (!degas_header_ok(d, n, &compressed, &res)) return 0;
    if (!compressed) return (n == DEGAS_SIZE || n == DEGAS_ELITE_SIZE) ? 60 : 0;
    /* compressed: the PackBits stream must produce exactly one screen and end
     * at most 32 animation bytes (plus a little padding) before the end */
    {
        size_t used = xx_st_packbits_measure(d + DEGAS_HEADER, n - DEGAS_HEADER, XX_ST_SCREEN_SIZE);
        if (!used) return 0;
        if (n - DEGAS_HEADER - used > 64U) return 0;
        return 55;
    }
}

/* xxfclib reader: the whole file is in d (n == total). */
static XXFC_MAYBE_UNUSED bool degas_reader_check(const uint8_t *d, size_t n, int64_t total, int64_t *size)
{
    if ((int64_t)n != total || degas_probe(d, n) <= 0) return false;
    *size = total;
    return true;
}

#endif
