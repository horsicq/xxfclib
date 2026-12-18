/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * TIM2 v4 linear single-level pictures. Header layout: xx_sony_tim2.c.
 * Supports RGB16/24/32, indexed4/8 and CSM1/CSM2 CLUT addressing. GS alpha
 * 0..128 maps to 0..255; mipmapped/swizzled picture formats are declined.
 */
#include "xxfclib/formats/image/xx_image_codec.h"
#include <string.h>

static int tm2_probe(const uint8_t *d, size_t n)
{
    if (n < 16 || memcmp(d, "TIM2", 4) || d[4] != 4 || d[5] > 1 ||
        !xx_image_rd_u16le(d + 6) || xx_image_rd_u16le(d + 6) > 1024) return 0;
    for (unsigned i = 8; i < 16; ++i) if (d[i]) return 0;
    return 100;
}

static void tm2_color(uint8_t *out, const uint8_t *src, unsigned type)
{
    if (type == 1) {
        unsigned v = xx_image_rd_u16le(src);
        for (unsigned c = 0; c < 3; ++c) { unsigned s = (v >> (5 * c)) & 31; out[c] = (uint8_t)((s << 3) | (s >> 2)); }
        out[3] = (v & 0x8000) ? 255 : 0;
    } else {
        out[0] = src[0]; out[1] = src[1]; out[2] = src[2];
        out[3] = type == 3 ? (src[3] >= 128 ? 255 : (uint8_t)(src[3] * 2)) : 255;
    }
}

static xx_image_status tm2_load(const uint8_t *d, size_t n, const xx_image_load_options *o, xx_image *img)
{
    uint32_t count;
    size_t pos;
    uint64_t total_pixels = 0;
    if (!tm2_probe(d, n)) return XX_IMAGE_ERR_FORMAT;
    if (d[5]) return XX_IMAGE_ERR_UNSUPPORTED; /* 128-byte alignment needs extended picture layouts. */
    count = xx_image_rd_u16le(d + 6);
    pos = d[5] ? 128 : 16;
    img->info.frame_count = count;
    for (uint32_t k = 0; k < count; ++k) {
        const uint8_t *p, *src, *pal;
        uint32_t size, clut, image, header, colors, ct, type, w, h, bytes, palette_bytes;
        size_t np;
        xx_image_status st;
        xx_image_frame *f;
        if (!xx_image_in_range(n, pos, 48)) return XX_IMAGE_ERR_CORRUPT;
        p = d + pos;
        size = xx_image_rd_u32le(p); clut = xx_image_rd_u32le(p + 4); image = xx_image_rd_u32le(p + 8);
        header = xx_image_rd_u16le(p + 12); colors = xx_image_rd_u16le(p + 14);
        ct = p[18] & 63U; type = p[19]; w = xx_image_rd_u16le(p + 20); h = xx_image_rd_u16le(p + 22);
        if (header < 48 || size < header || (uint64_t)header + image + clut > size || !xx_image_in_range(n, pos, size)) return XX_IMAGE_ERR_CORRUPT;
        if (p[16] != 0 || p[17] != 1 || header != 48 || (p[18] & 64)) return XX_IMAGE_ERR_UNSUPPORTED;
        if (type < 1 || type > 5) return XX_IMAGE_ERR_UNSUPPORTED;
        st = xx_image_check_dimensions(w, h, o);
        if (st != XX_IMAGE_OK) return st;
        np = (size_t)w * h;
        bytes = type == 1 ? 2 : type == 2 ? 3 : type == 3 ? 4 : 1;
        if (image != (type == 4 ? (np + 1) / 2 : np * bytes)) return XX_IMAGE_ERR_CORRUPT;
        palette_bytes = ct == 1 ? 2 : ct == 2 ? 3 : ct == 3 ? 4 : 0;
        if (type >= 4) {
            if (!palette_bytes || colors != (type == 4 ? 16U : 256U) || clut != colors * palette_bytes) return XX_IMAGE_ERR_UNSUPPORTED;
        } else if (clut || colors || p[18]) return XX_IMAGE_ERR_CORRUPT;
        total_pixels += np;
        if (total_pixels > (1U << 28) || total_pixels > xx_image_codec_max_pixels(o)) return XX_IMAGE_ERR_LIMIT;
        src = p + header; pal = src + image;
        f = xx_image_add_frame(img, w, h);
        if (!f) return XX_IMAGE_ERR_MEMORY;
        for (size_t i = 0; i < np; ++i) {
            if (type <= 3) tm2_color(f->rgba + i * 4, src + i * bytes, type);
            else {
                unsigned index = type == 4 ? ((src[i / 2] >> ((i & 1) * 4)) & 15) : src[i];
                /* CSM1 interchanges palette address bits 3 and 4 for PSMT8. */
                if (type == 5 && !(p[18] & 128)) index = (index & ~24U) | ((index & 8) << 1) | ((index & 16) >> 1);
                tm2_color(f->rgba + i * 4, pal + index * palette_bytes, ct);
            }
        }
        if (k == 0) {
            img->info.color_model = type >= 4 ? XX_IMAGE_COLOR_INDEXED : XX_IMAGE_COLOR_RGB;
            img->info.bits_per_pixel = type == 4 ? 4 : type == 5 ? 8 : bytes * 8;
            img->info.bits_per_sample = type == 1 || (type >= 4 && ct == 1) ? 5 : 8;
            img->info.channels = type == 2 || (type >= 4 && ct == 2) ? 3 : 4;
            img->info.has_alpha = img->info.channels == 4;
            img->info.palette_entries = colors;
            XX_IMAGE_SET_STR(img->info.compression, "none");
        }
        pos += size;
        if (o->first_frame_only) break;
    }
    return XX_IMAGE_OK;
}

const xx_image_codec xx_image_codec_sony_tim2 = {"sony_tim2", "PlayStation 2 TIM2", "tm2;tim2", "image/x-sony-tim2",
    XX_IMAGE_CODEC_LOAD | XX_IMAGE_CODEC_ALPHA | XX_IMAGE_CODEC_MULTIFRAME | XX_IMAGE_CODEC_INFO,
    XX_FILE_TYPE_SONY_TIM2, tm2_probe, tm2_load, NULL};
