/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * GIMP image hose: two bounded text lines followed by GBR records.
 */
#include "xxfclib/formats/image/xx_image_codec.h"
#include <string.h>

extern xx_image_status xx_gimp_gbr_decode_record(const uint8_t *, size_t,
    const xx_image_load_options *, xx_image *, size_t *, bool);

static int gih_header(const uint8_t *d, size_t n, size_t *start, uint32_t *count)
{
    size_t p = 0, line;
    uint32_t v = 0;
    while (p < n && p < 1024 && d[p] != '\n') {
        if (d[p] < 32 || d[p] == 127) return 0;
        ++p;
    }
    if (!p || p == n || p == 1024) return 0;
    line = ++p;
    while (p < n && p - line < 4096 && d[p] >= '0' && d[p] <= '9') {
        if (v > 1024) return 0;
        v = v * 10 + d[p++] - '0';
    }
    if (!v || v > 1024 || p == line || p == n || (d[p] != ' ' && d[p] != '\n')) return 0;
    while (p < n && p - line < 4096 && d[p] != '\n') {
        if (d[p] < 32 || d[p] > 126) return 0;
        ++p;
    }
    if (p == n || p - line == 4096) return 0;
    *start = p + 1; *count = v;
    return 1;
}
static int gih_probe(const uint8_t *d, size_t n)
{
    size_t p;
    uint32_t count;
    if (!gih_header(d, n, &p, &count) || !xx_image_in_range(n, p, 28)) return 0;
    {
        uint32_t hs = xx_image_rd_u32be(d + p), w = xx_image_rd_u32be(d + p + 8),
                 h = xx_image_rd_u32be(d + p + 12), bpp = xx_image_rd_u32be(d + p + 16);
        return xx_image_rd_u32be(d + p + 4) == 2 && !memcmp(d + p + 20, "GIMP", 4) &&
               hs > 28 && hs <= 65564 && xx_image_in_range(n, p, hs) && !d[p + hs - 1] &&
               w && h && (uint64_t)w * h <= 67108864 && (bpp == 1 || bpp == 4) ? 85 : 0;
    }
}
static xx_image_status gih_load(const uint8_t *d, size_t n, const xx_image_load_options *o, xx_image *img)
{
    size_t p, used;
    uint32_t count;
    uint64_t total = 0;
    bool alpha = false;
    if (!gih_header(d, n, &p, &count)) return XX_IMAGE_ERR_FORMAT;
    for (uint32_t i = 0; i < count; ++i) {
        xx_image_status st;
        if (!xx_image_in_range(n, p, 20)) return XX_IMAGE_ERR_CORRUPT;
        total += (uint64_t)xx_image_rd_u32be(d + p + 8) * xx_image_rd_u32be(d + p + 12);
        if (total > 67108864) return XX_IMAGE_ERR_LIMIT;
        alpha = alpha || xx_image_rd_u32be(d + p + 16) == 4;
        st = xx_gimp_gbr_decode_record(d + p, n - p, o, img, &used, !o->first_frame_only || i == 0);
        if (st != XX_IMAGE_OK) return st;
        p += used;
    }
    /* every cell is a whole brush: shown on its own, never over another one */
    for (size_t k = 0; k < img->frame_count; ++k) img->frames[k].blend = 1;
    img->info.frame_count = count; img->info.has_alpha = alpha;
    img->info.color_model = alpha ? XX_IMAGE_COLOR_RGBA : XX_IMAGE_COLOR_GRAY;
    img->info.channels = alpha ? 4 : 1;
    img->info.bits_per_sample = 8; img->info.bits_per_pixel = img->info.channels * 8;
    img->info.is_animated = count > 1;
    if (!o->skip_metadata) xx_image_add_prop_uint(img, "GIH", "brushes", count);
    return XX_IMAGE_OK;
}
const xx_image_codec xx_image_codec_gimp_gih = {
    "gimp_gih", "GIMP image hose", "gih", "image/x-gimp-gih",
    XX_IMAGE_CODEC_LOAD | XX_IMAGE_CODEC_MULTIFRAME | XX_IMAGE_CODEC_ALPHA | XX_IMAGE_CODEC_INFO, XX_FILE_TYPE_GIMP_GIH, gih_probe, gih_load, NULL
};
