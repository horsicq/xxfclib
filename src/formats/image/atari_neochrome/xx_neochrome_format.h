/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Header validation shared by the image codec and the xxfclib reader.
 */
#ifndef XX_NEOCHROME_FORMAT_H
#define XX_NEOCHROME_FORMAT_H

#include "../xx_atari_st.h"

#include <string.h>

#define NEO_HEADER 128U
#define NEO_SIZE (NEO_HEADER + XX_ST_SCREEN_SIZE)

static bool neo_header_ok(const uint8_t *d, size_t n)
{
    unsigned res;
    if (n < NEO_SIZE) return false;
    if (xx_image_rd_u16be(d) != 0) return false;
    res = xx_image_rd_u16be(d + 2);
    if (res > 2) return false;
    return res == 2 || xx_st_palette_valid(d + 4, 16); /* mono: palette unused */
}

static int neo_probe(const uint8_t *d, size_t n)
{
    /* No magic: the exact size, a zero flag word, a valid resolution and 16
     * valid palette words. */
    if (n != NEO_SIZE || !neo_header_ok(d, n)) return 0;
    return 60;
}

/* xxfclib reader: the whole file is in d (n == total). */
static XXFC_MAYBE_UNUSED bool neo_reader_check(const uint8_t *d, size_t n, int64_t total, int64_t *size)
{
    if ((int64_t)n != total || neo_probe(d, n) <= 0) return false;
    *size = total;
    return true;
}

#endif
