/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * IFF "FORM....RGBN" and "FORM....RGB8" (Impulse Turbo Silver / Imagine
 * true-colour images), checks shared by the codec and the readers.  BMHD as
 * in ILBM (u16 width, u16 height, ..., u8 compression at 10 = 4 for both);
 * BODY: RGBN 16-bit words (4-bit R, G, B, 1 genlock bit, 3-bit repeat
 * count), RGB8 32-bit words (8-bit R, G, B, 1 genlock bit, 7-bit count); a
 * count of 0 is followed by a u8 count, and when that is 0 a u16 count.
 */
#ifndef XX_IFF_RGBN_FORMAT_H
#define XX_IFF_RGBN_FORMAT_H

#include "../iff_deep/xx_iff_deep_format.h"

/* 1 = RGBN, 2 = RGB8, 0 = neither */
static XXFC_MAYBE_UNUSED int rgbn_kind(const uint8_t *d, size_t n)
{
    const uint8_t *b;
    uint32_t len;
    int kind;
    if (n < 12 + 8 + 20 || memcmp(d, "FORM", 4) != 0) return 0;
    if (memcmp(d + 8, "RGBN", 4) == 0) kind = 1;
    else if (memcmp(d + 8, "RGB8", 4) == 0) kind = 2;
    else return 0;
    b = xx_iff_chunk(d, n, "BMHD", &len);
    if (!b || len < 20 || !xx_image_rd_u16be(b) || !xx_image_rd_u16be(b + 2)) return 0;
    return kind;
}

static XXFC_MAYBE_UNUSED int rgbn_probe(const uint8_t *d, size_t n)
{
    return rgbn_kind(d, n) == 1 ? 90 : 0;
}

static XXFC_MAYBE_UNUSED int rgb8_probe(const uint8_t *d, size_t n)
{
    return rgbn_kind(d, n) == 2 ? 90 : 0;
}

static XXFC_MAYBE_UNUSED bool rgbn_check_kind(const uint8_t *d, size_t n, int64_t total, int64_t *size, int kind)
{
    uint64_t end;
    if (rgbn_kind(d, n) != kind) return false;
    end = (uint64_t)xx_image_rd_u32be(d + 4) + 8U;
    *size = (int64_t)(end < (uint64_t)total ? end : (uint64_t)total);
    return true;
}

static XXFC_MAYBE_UNUSED bool rgbn_reader_check(const uint8_t *d, size_t n, int64_t total, int64_t *size)
{
    return rgbn_check_kind(d, n, total, size, 1);
}

static XXFC_MAYBE_UNUSED bool rgb8_reader_check(const uint8_t *d, size_t n, int64_t total, int64_t *size)
{
    return rgbn_check_kind(d, n, total, size, 2);
}

#endif
