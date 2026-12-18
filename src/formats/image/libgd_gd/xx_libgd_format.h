/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * libgd image formats (big endian), checks shared by the codec and readers.
 *
 * .gd (gd 2.x): u16 signature 0xFFFF (palette) or 0xFFFE (true colour), u16
 *   width, u16 height, then the colour header:
 *     u8 truecolor; palette: u16 colorsTotal, i32 transparent (-1 = none),
 *     256 x {r, g, b, alpha}; true colour: i32 transparent.
 *   Pixels: palette indices (u8) or u32 ARGB (alpha 0 opaque .. 127 clear).
 * .gd2: "gd2\0", u16 version (1 or 2), u16 width, u16 height, u16 chunk
 *   size, u16 format (1 raw, 2 compressed, 3 true colour raw, 4 true colour
 *   compressed), u16 chunks across, u16 chunks down; compressed formats then
 *   list {u32 offset, u32 size} per chunk; then the colour header (version 2:
 *   as above; version 1: u8 colorsTotal, u16 transparent (0xFFFF none),
 *   256 x {r, g, b}).  Chunks (row-major) hold their pixels row by row,
 *   raw or as one zlib stream each.
 */
#ifndef XX_LIBGD_FORMAT_H
#define XX_LIBGD_FORMAT_H

#include "xxfclib/formats/image/xx_image_codec.h"

#include <string.h>

typedef struct gd_header {
    bool gd2, truecolor, compressed;
    unsigned version, w, h, cs, fmt, ncx, ncy;
    int32_t transparent;
    size_t index_at;   /* gd2 chunk index */
    size_t palette_at; /* palette entries */
    unsigned pal_stride;
    size_t data_at;    /* pixels (gd) or the first chunk (raw gd2) */
} gd_header;

static XXFC_MAYBE_UNUSED bool gd_parse(const uint8_t *d, size_t n, gd_header *h)
{
    size_t at;
    memset(h, 0, sizeof(*h));
    if (n >= 18 && memcmp(d, "gd2\0", 4) == 0) {
        h->gd2 = true;
        h->version = xx_image_rd_u16be(d + 4);
        h->w = xx_image_rd_u16be(d + 6);
        h->h = xx_image_rd_u16be(d + 8);
        h->cs = xx_image_rd_u16be(d + 10);
        h->fmt = xx_image_rd_u16be(d + 12);
        h->ncx = xx_image_rd_u16be(d + 14);
        h->ncy = xx_image_rd_u16be(d + 16);
        if (h->version != 1 && h->version != 2) return false;
        if (h->fmt < 1 || h->fmt > 4 || (h->version == 1 && h->fmt > 2)) return false;
        if (!h->w || !h->h || h->cs < 1 || h->cs > 4096) return false;
        if (h->ncx != (h->w + h->cs - 1) / h->cs || h->ncy != (h->h + h->cs - 1) / h->cs) return false;
        h->compressed = h->fmt == 2 || h->fmt == 4;
        at = 18;
        h->index_at = at;
        if (h->compressed) at += (size_t)h->ncx * h->ncy * 8U;
        if (h->version == 2) {
            if (at + 1 > n) return false;
            h->truecolor = d[at++] != 0;
            if (h->truecolor != (h->fmt >= 3)) return false;
            if (!h->truecolor) {
                if (at + 6 > n) return false;
                h->transparent = (int32_t)xx_image_rd_u32be(d + at + 2);
                at += 6;
                h->palette_at = at;
                h->pal_stride = 4;
                at += 1024;
            } else {
                if (at + 4 > n) return false;
                h->transparent = (int32_t)xx_image_rd_u32be(d + at);
                at += 4;
            }
        } else {
            unsigned t;
            if (at + 3 > n) return false;
            t = xx_image_rd_u16be(d + at + 1);
            h->transparent = t == 0xFFFFU ? -1 : (int32_t)t;
            at += 3;
            h->palette_at = at;
            h->pal_stride = 3;
            at += 768;
        }
        h->data_at = at;
        return at <= n;
    }
    if (n >= 11 && d[0] == 0xFF && (d[1] == 0xFF || d[1] == 0xFE)) {
        h->w = xx_image_rd_u16be(d + 2);
        h->h = xx_image_rd_u16be(d + 4);
        h->truecolor = d[6] != 0;
        if ((d[1] == 0xFE) != h->truecolor || d[6] > 1 || !h->w || !h->h) return false;
        if (!h->truecolor) {
            if (n < 13 + 1024) return false;
            if (xx_image_rd_u16be(d + 7) > 256) return false;
            h->transparent = (int32_t)xx_image_rd_u32be(d + 9);
            h->palette_at = 13;
            h->pal_stride = 4;
            h->data_at = 13 + 1024;
        } else {
            h->transparent = (int32_t)xx_image_rd_u32be(d + 7);
            h->data_at = 11;
        }
        return true;
    }
    return false;
}

static XXFC_MAYBE_UNUSED int gd_probe(const uint8_t *d, size_t n)
{
    gd_header h;
    if (!gd_parse(d, n, &h)) return 0;
    if (h.gd2) return 90;
    /* .gd: only a 2-byte signature; the pixel data must fill the file exactly */
    return (uint64_t)h.data_at + (uint64_t)h.w * h.h * (h.truecolor ? 4U : 1U) == n ? 60 : 0;
}

static XXFC_MAYBE_UNUSED bool gd_reader_check(const uint8_t *d, size_t n, int64_t total, int64_t *size)
{
    gd_header h;
    if (!gd_parse(d, n, &h) || h.gd2) return false;
    if ((uint64_t)h.data_at + (uint64_t)h.w * h.h * (h.truecolor ? 4U : 1U) != (uint64_t)total) return false;
    *size = total;
    return true;
}

static XXFC_MAYBE_UNUSED bool gd2_reader_check(const uint8_t *d, size_t n, int64_t total, int64_t *size)
{
    gd_header h;
    if (!gd_parse(d, n, &h) || !h.gd2 || (int64_t)h.data_at > total) return false;
    *size = total;
    return true;
}

#endif
