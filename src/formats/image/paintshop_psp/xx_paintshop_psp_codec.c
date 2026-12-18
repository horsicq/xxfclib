/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * Native PSP 3.0 raster subset using the existing PSP reader's wire layout.
 */
#include "xxfclib/formats/image/xx_image_codec.h"
#include <stdlib.h>
#include <string.h>

static int psp_probe(const uint8_t *d, size_t n)
{
    static const uint8_t magic[32] = "Paint Shop Pro Image File\n\x1a";
    return n >= 36 && !memcmp(d, magic, 32) && xx_image_rd_u16le(d + 32) >= 3 && xx_image_rd_u16le(d + 32) <= 20 ? 100 : 0;
}
static int psp_block(const uint8_t *d, size_t n, size_t *p, unsigned id, uint32_t *initial, size_t *end)
{
    uint32_t len;
    if (!xx_image_in_range(n, *p, 14) || memcmp(d + *p, "~BK\0", 4) || xx_image_rd_u16le(d + *p + 4) != id) return 0;
    *initial = xx_image_rd_u32le(d + *p + 6); len = xx_image_rd_u32le(d + *p + 10); *p += 14;
    if (*initial > len || !xx_image_in_range(n, *p, len)) return 0;
    *end = *p + len; return 1;
}
static int psp_rle(const uint8_t *d, size_t n, uint8_t *out, size_t size)
{
    size_t p = 0, q = 0;
    while (p < n) {
        unsigned code = d[p++], run = code > 128 ? code - 128 : code;
        if (!run || run > size - q) return 0;
        if (code > 128) { if (p == n) return 0; memset(out + q, d[p++], run); }
        else { if (!xx_image_in_range(n, p, run)) return 0; memcpy(out + q, d + p, run); p += run; }
        q += run;
    }
    return q == size;
}
static xx_image_status psp_load(const uint8_t *d, size_t n, const xx_image_load_options *o, xx_image *img)
{
    size_t p = 36, end, bank; uint32_t init, w, h, compression, depth, layers;
    uint64_t work = 0; xx_image_frame *f; xx_image_status st;
    if (!psp_probe(d, n)) return XX_IMAGE_ERR_FORMAT;
    if (xx_image_rd_u16le(d + 32) != 3 || xx_image_rd_u16le(d + 34)) return XX_IMAGE_ERR_UNSUPPORTED;
    if (!psp_block(d, n, &p, 0, &init, &end) || init != 38 || end - p != 38) return XX_IMAGE_ERR_CORRUPT;
    w = xx_image_rd_u32le(d + p); h = xx_image_rd_u32le(d + p + 4);
    compression = xx_image_rd_u16le(d + p + 17); depth = xx_image_rd_u16le(d + p + 19); layers = xx_image_rd_u16le(d + p + 36);
    st = xx_image_check_dimensions(w, h, o); if (st != XX_IMAGE_OK) return st;
    if ((uint64_t)w * h > 16777216 || layers > 1024) return XX_IMAGE_ERR_LIMIT;
    if (!layers) return XX_IMAGE_ERR_CORRUPT;
    if (compression > 2 || (depth != 24 && depth != 8) || d[p + 27] != (depth == 8) || xx_image_rd_u16le(d + p + 21) != (depth == 24 ? 3 : 1)) return XX_IMAGE_ERR_UNSUPPORTED;
    p = end;
    /* Auxiliary/color-table/mask blocks and modern PSP layouts are explicit unsupported cases. */
    if (xx_image_in_range(n, p, 6) && xx_image_rd_u16le(d + p + 4) != 3) return XX_IMAGE_ERR_UNSUPPORTED;
    if (!psp_block(d, n, &p, 3, &init, &bank) || init) return XX_IMAGE_ERR_CORRUPT;
    f = xx_image_add_frame(img, w, h); if (!f) return XX_IMAGE_ERR_MEMORY;
    for (uint32_t li = 0; li < layers; ++li) {
        size_t lend, head, pixels; uint32_t cw, ch; int32_t x, y; uint8_t *planes;
        unsigned opacity, visible, channels, channel_mask = 0;
        if (!psp_block(d, bank, &p, 4, &init, &lend) || init != 375) return XX_IMAGE_ERR_CORRUPT;
        head = p;
        /* Editing locks/link flags do not affect a mask-free raster composite.
         * Extra mask/alpha bitmaps are rejected by bitmap/channel counts below. */
        if (d[p + 256] || d[p + 290]) return XX_IMAGE_ERR_UNSUPPORTED;
        x = (int32_t)xx_image_rd_u32le(d + p + 273); y = (int32_t)xx_image_rd_u32le(d + p + 277);
        {
            int64_t rw = (int64_t)(int32_t)xx_image_rd_u32le(d + p + 281) - x;
            int64_t rh = (int64_t)(int32_t)xx_image_rd_u32le(d + p + 285) - y;
            if (rw <= 0 || rh <= 0 || rw > 65535 || rh > 65535) return XX_IMAGE_ERR_CORRUPT;
            cw = (uint32_t)rw; ch = (uint32_t)rh;
        }
        if ((uint64_t)cw * ch > xx_image_codec_max_pixels(o) || (work += (uint64_t)cw * ch * 4) > 268435456) return XX_IMAGE_ERR_LIMIT;
        pixels = (size_t)cw * ch; opacity = d[p + 289]; visible = d[p + 291];
        channels = xx_image_rd_u16le(d + p + 373);
        if (visible > 1) return XX_IMAGE_ERR_CORRUPT;
        if (xx_image_rd_u16le(d + p + 371) != 1 || channels != (depth == 24 ? 3U : 1U)) return XX_IMAGE_ERR_UNSUPPORTED;
        planes = (uint8_t *)malloc(pixels * channels); if (!planes) return XX_IMAGE_ERR_MEMORY;
        p += init;
        for (unsigned ci = 0; ci < channels; ++ci) {
            size_t ce; uint32_t packed, unpacked; unsigned type; uint8_t *dst;
            if (!psp_block(d, lend, &p, 5, &init, &ce) || init != 12) { free(planes); return XX_IMAGE_ERR_CORRUPT; }
            packed = xx_image_rd_u32le(d + p); unpacked = xx_image_rd_u32le(d + p + 4); type = xx_image_rd_u16le(d + p + 10);
            if (xx_image_rd_u16le(d + p + 8) || (depth == 24 ? (type < 1 || type > 3) : type != 0)) { free(planes); return XX_IMAGE_ERR_UNSUPPORTED; }
            if (channel_mask & (1U << type) || unpacked != pixels || packed != ce - p - 12) { free(planes); return XX_IMAGE_ERR_CORRUPT; }
            channel_mask |= 1U << type; dst = planes + pixels * (depth == 24 ? type - 1 : 0); p += 12;
            if (compression == 0) {
                if (packed != pixels) { free(planes); return XX_IMAGE_ERR_CORRUPT; }
                memcpy(dst, d + p, pixels);
            } else if (compression == 1) {
                if (!psp_rle(d + p, packed, dst, pixels)) { free(planes); return XX_IMAGE_ERR_CORRUPT; }
            } else {
                uint8_t *raw = NULL; size_t got = 0;
                st = xx_image_zlib_inflate(d + p, packed, pixels, pixels, &raw, &got);
                if (st != XX_IMAGE_OK || got != pixels) { free(raw); free(planes); return st == XX_IMAGE_OK ? XX_IMAGE_ERR_CORRUPT : st; }
                memcpy(dst, raw, pixels); free(raw);
            }
            p = ce;
        }
        if (p != lend) { free(planes); return XX_IMAGE_ERR_UNSUPPORTED; }
        if (visible && opacity) for (uint32_t yy = 0; yy < ch; ++yy) for (uint32_t xx = 0; xx < cw; ++xx) {
            int64_t dx = (int64_t)x + xx, dy = (int64_t)y + yy; size_t src = (size_t)yy * cw + xx; uint8_t *dst;
            unsigned a, oa;
            if (dx < 0 || dy < 0 || dx >= w || dy >= h) continue;
            dst = f->rgba + ((size_t)dy * w + (size_t)dx) * 4; a = opacity;
            oa = a * 255 + dst[3] * (255 - a);
            for (unsigned k = 0; k < 3; ++k) {
                unsigned s = planes[src + (depth == 24 ? pixels * k : 0)];
                dst[k] = (uint8_t)((s * a * 255 + dst[k] * dst[3] * (255 - a) + oa / 2) / oa);
            }
            dst[3] = (uint8_t)((oa + 127) / 255);
        }
        free(planes); (void)head;
    }
    if (p != bank || bank != n) return XX_IMAGE_ERR_UNSUPPORTED;
    img->info.color_model = depth == 24 ? XX_IMAGE_COLOR_RGB : XX_IMAGE_COLOR_GRAY;
    img->info.bits_per_sample = 8; img->info.bits_per_pixel = depth; img->info.channels = depth / 8;
    img->info.has_alpha = true; img->info.layer_count = layers; img->info.frame_count = 1; img->info.is_compressed = compression != 0;
    XX_IMAGE_SET_STR(img->info.version, "3.0"); XX_IMAGE_SET_STR(img->info.compression, compression == 0 ? "none" : compression == 1 ? "RLE" : "zlib");
    return XX_IMAGE_OK;
}
const xx_image_codec xx_image_codec_paintshop_psp = {"paintshop_psp", "Paint Shop Pro", "psp;pspimage", "image/x-paintshop-pro",
    XX_IMAGE_CODEC_LOAD | XX_IMAGE_CODEC_ALPHA | XX_IMAGE_CODEC_INFO, XX_FILE_TYPE_PAINTSHOP_PSP, psp_probe, psp_load, NULL};
