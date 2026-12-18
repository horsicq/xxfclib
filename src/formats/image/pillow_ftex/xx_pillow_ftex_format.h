/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * FTEX textures (.ftc compressed / .ftu uncompressed; Independence War 2,
 * read by Pillow), checks shared by the codec and the reader.  Little
 * endian: "FTEX", u32 version, u32 width, u32 height, u32 mipmap count,
 * u32 format count, then format count x {u32 format (0 DXT1, 1 RGB 24-bit),
 * u32 where}; at where: u32 mip size, then the largest mip's bytes.
 */
#ifndef XX_PILLOW_FTEX_FORMAT_H
#define XX_PILLOW_FTEX_FORMAT_H

#include "xxfclib/formats/image/xx_image_codec.h"

#include <string.h>

typedef struct ftex_header {
    uint32_t w, h, mips, formats, format, where, size;
} ftex_header;

static XXFC_MAYBE_UNUSED bool ftex_parse(const uint8_t *d, size_t n, ftex_header *h)
{
    memset(h, 0, sizeof(*h));
    if (n < 32 || memcmp(d, "FTEX", 4) != 0) return false;
    h->w = xx_image_rd_u32le(d + 8);
    h->h = xx_image_rd_u32le(d + 12);
    h->mips = xx_image_rd_u32le(d + 16);
    h->formats = xx_image_rd_u32le(d + 20);
    h->format = xx_image_rd_u32le(d + 24);
    h->where = xx_image_rd_u32le(d + 28);
    if (!h->w || !h->h || h->w > 65536 || h->h > 65536) return false;
    if (h->formats < 1 || h->formats > 16 || h->format > 1) return false;
    if (h->where < 24 + 8 * h->formats) return false;
    if ((uint64_t)h->where + 4 <= n) h->size = xx_image_rd_u32le(d + h->where);
    return true;
}

static XXFC_MAYBE_UNUSED int ftex_probe(const uint8_t *d, size_t n)
{
    ftex_header h;
    return ftex_parse(d, n, &h) ? 95 : 0;
}

static XXFC_MAYBE_UNUSED bool ftex_reader_check(const uint8_t *d, size_t n, int64_t total, int64_t *size)
{
    ftex_header h;
    if (!ftex_parse(d, n, &h) || (int64_t)h.where + 4 > total) return false;
    *size = total;
    return true;
}

#endif
