/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Blizzard BLP textures, checks shared by the codec and the reader.
 *
 * BLP1: "BLP1", u32 compression (0 JPEG, 1 palette), u32 alpha bits (0, 1,
 *   4, 8), u32 width, u32 height, u32 picture type, u32 picture subtype,
 *   u32 mip offsets[16] at 28, u32 mip sizes[16] at 92; at 156 either the
 *   palette (256 x BGRA) or u32 JPEG header size + shared JPEG header.
 * BLP2: "BLP2", u32 type (0 JPEG, 1 direct), u8 encoding (1 palette, 2 DXT,
 *   3 BGRA8888), u8 alpha depth (0, 1, 4, 8), u8 alpha encoding (0 DXT1,
 *   1 DXT3, 7 DXT5), u8 has mips, u32 width, u32 height at 12, offsets[16] at
 *   20, sizes[16] at 84, palette (256 x BGRA) at 148.
 * All little endian.
 */
#ifndef XX_BLIZZARD_BLP_FORMAT_H
#define XX_BLIZZARD_BLP_FORMAT_H

#include "xxfclib/formats/image/xx_image_codec.h"

#include <string.h>

typedef struct blp_header {
    unsigned version; /* 1 or 2 */
    uint32_t compression, alpha_bits, w, h;
    unsigned encoding, alpha_encoding;
    uint32_t off[16], len[16];
    size_t table_at;
} blp_header;

static XXFC_MAYBE_UNUSED bool blp_parse(const uint8_t *d, size_t n, blp_header *h)
{
    unsigned k;
    size_t at;
    memset(h, 0, sizeof(*h));
    if (n < 148 + 64 || memcmp(d, "BLP", 3) != 0 || (d[3] != '1' && d[3] != '2')) return false;
    h->version = (unsigned)(d[3] - '0');
    h->compression = xx_image_rd_u32le(d + 4);
    if (h->version == 1) {
        h->alpha_bits = xx_image_rd_u32le(d + 8);
        h->w = xx_image_rd_u32le(d + 12);
        h->h = xx_image_rd_u32le(d + 16);
        h->encoding = xx_image_rd_u32le(d + 20);
        at = 28;
        if (h->compression > 1) return false;
    } else {
        h->encoding = d[8];
        h->alpha_bits = d[9];
        h->alpha_encoding = d[10];
        h->w = xx_image_rd_u32le(d + 12);
        h->h = xx_image_rd_u32le(d + 16);
        at = 20;
        if (h->compression > 1) return false;
        if (h->compression == 1 && (h->encoding < 1 || h->encoding > 3)) return false;
    }
    if (h->alpha_bits != 0 && h->alpha_bits != 1 && h->alpha_bits != 4 && h->alpha_bits != 8) return false;
    if (!h->w || !h->h || h->w > 65536 || h->h > 65536) return false;
    if (n < at + 128) return false;
    for (k = 0; k < 16; ++k) {
        h->off[k] = xx_image_rd_u32le(d + at + 4 * k);
        h->len[k] = xx_image_rd_u32le(d + at + 64 + 4 * k);
    }
    h->table_at = at + 128;
    if (!h->len[0] || h->off[0] < h->table_at) return false;
    return true;
}

static XXFC_MAYBE_UNUSED int blp_probe(const uint8_t *d, size_t n)
{
    blp_header h;
    return blp_parse(d, n, &h) ? 95 : 0;
}

static XXFC_MAYBE_UNUSED bool blp_reader_check(const uint8_t *d, size_t n, int64_t total, int64_t *size)
{
    blp_header h;
    unsigned k;
    int64_t end = 0;
    if (!blp_parse(d, n, &h)) return false;
    for (k = 0; k < 16; ++k) {
        int64_t e = (int64_t)h.off[k] + h.len[k];
        if (!h.len[k]) continue;
        if (e > total) {
            if (k == 0) return false;
            continue;
        }
        if (e > end) end = e;
    }
    *size = end;
    return true;
}

#endif
