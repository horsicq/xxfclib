/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Header validation shared by the image codec and the xxfclib reader.
 */
#ifndef XX_SPECTRUM512_FORMAT_H
#define XX_SPECTRUM512_FORMAT_H

#include "../xx_atari_st.h"

#include <string.h>

#define SPU_PAL_SIZE (199U * 48U * 2U)
#define SPU_SIZE (XX_ST_SCREEN_SIZE + SPU_PAL_SIZE)
#define SPC_BITMAP_SIZE (XX_ST_SCREEN_SIZE - 160U)

static bool spc_header(const uint8_t *d, size_t n, uint32_t *bitmap_len, uint32_t *pal_len)
{
    if (n < 12 || d[0] != 'S' || d[1] != 'P' || d[2] != 0 || d[3] != 0) return false;
    *bitmap_len = xx_image_rd_u32be(d + 4);
    *pal_len = xx_image_rd_u32be(d + 8);
    if (*bitmap_len > n - 12 || *pal_len > n - 12 - *bitmap_len) return false;
    return *bitmap_len > 0 && *pal_len >= 597U * 2U;
}

static bool spu_palette_ok(const uint8_t *pal, unsigned count)
{
    unsigned i;
    for (i = 0; i < count; ++i)
        if ((pal[i * 2] & 0xF0U) != 0 && (pal[i * 2] & 0xF0U) != 0xF0U) return false;
    return true;
}

static bool spu_palette_used(const uint8_t *pal, unsigned count)
{
    unsigned i;
    for (i = 0; i < count * 2U; ++i)
        if (pal[i] & 0x0FU || (i & 1U && pal[i])) return true;
    return false;
}

static bool spu_line0_empty(const uint8_t *d)
{
    unsigned i;
    for (i = 0; i < 160; ++i)
        if (d[i]) return false;
    return true;
}

static int spu_probe(const uint8_t *d, size_t n)
{
    uint32_t b, p;
    if (spc_header(d, n, &b, &p)) return 80;
    /* .spu: no magic; the exact size, an empty scan line 0 (it has no
     * palette) and 9552 palette words whose unused top nibble is 0 or F, not
     * all black (a zero-filled file is not a picture) */
    if (n == SPU_SIZE && spu_palette_ok(d + XX_ST_SCREEN_SIZE, 199U * 48U) && spu_line0_empty(d) &&
        spu_palette_used(d + XX_ST_SCREEN_SIZE, 199U * 48U))
        return 50;
    return 0;
}

/* xxfclib reader: the whole file is in d (n == total). */
static XXFC_MAYBE_UNUSED bool spu_reader_check(const uint8_t *d, size_t n, int64_t total, int64_t *size)
{
    if ((int64_t)n != total || spu_probe(d, n) <= 0) return false;
    *size = total;
    return true;
}

#endif
