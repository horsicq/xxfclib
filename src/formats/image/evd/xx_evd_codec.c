/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * EVD's existing reader specifies a 24-byte map header followed by bounded
 * (type,type,id,length,payload) records. Each PNG/JPEG record is one frame;
 * the format reader supplies no tile positions, so no map is invented.
 */
#include "xxfclib/formats/image/xx_image_codec.h"
#include <string.h>
static bool evd_records(const uint8_t *d, size_t n, uint32_t *count)
{
    size_t p = 24;
    uint32_t c = 0;
    if (n < 44 || xx_image_rd_u32le(d) || xx_image_rd_u32le(d + 4) || xx_image_rd_u32le(d + 8) != 12 ||
        (xx_image_rd_u32le(d + 12) != 1 && xx_image_rd_u32le(d + 12) != 2) || !xx_image_rd_u32le(d + 16) || !xx_image_rd_u32le(d + 20)) return false;
    while (p < n) {
        uint16_t t;
        uint32_t z;
        if (++c > 65535 || !xx_image_in_range(n, p, 12)) return false;
        t = xx_image_rd_u16le(d + p); z = xx_image_rd_u32le(d + p + 8);
        if ((t != 1 && t != 2) || t != xx_image_rd_u16le(d + p + 2) || !xx_image_rd_u32le(d + p + 4) || z < 8 || !xx_image_in_range(n, p + 12, z)) return false;
        p += 12;
        if (t == 1 ? (d[p] != 255 || d[p + 1] != 216 || d[p + 2] != 255) : memcmp(d + p, "\x89PNG\r\n\x1a\n", 8) != 0) return false;
        p += z;
    }
    *count = c;
    return c != 0;
}
static int evd_probe(const uint8_t *d, size_t n)
{
    uint32_t count;
    return evd_records(d, n, &count) ? 80 : 0;
}
static xx_image_status evd_load(const uint8_t *d, size_t n, const xx_image_load_options *o, xx_image *img)
{
    uint32_t count, i;
    size_t p = 24;
    uint64_t total = 0;
    uint64_t budget = xx_image_codec_max_pixels(o);
    if (budget > (UINT64_C(1) << 28)) budget = UINT64_C(1) << 28;
    if (!evd_records(d, n, &count)) return XX_IMAGE_ERR_FORMAT;
    for (i = 0; i < count; ++i) {
        uint16_t t = xx_image_rd_u16le(d + p);
        uint32_t id = xx_image_rd_u32le(d + p + 4), z = xx_image_rd_u32le(d + p + 8);
        const xx_image_codec *codec = xx_image_codec_find(t == 1 ? "jpeg" : "png");
        xx_image inner;
        xx_image_load_options opts = *o;
        xx_image_status st;
        xx_image_frame *dst;
        uint64_t pixels;
        if (!codec) return XX_IMAGE_ERR_UNSUPPORTED;
        opts.keep_source = false; opts.first_frame_only = true; opts.skip_metadata = true;
        opts.max_pixels = budget - total;
        if (!opts.max_pixels) return XX_IMAGE_ERR_LIMIT;
        st = xx_image_load_memory(d + p + 12, z, codec, &opts, &inner);
        if (st == XX_IMAGE_OK && inner.frame_count == 0) st = XX_IMAGE_ERR_CORRUPT;
        if (st == XX_IMAGE_OK) {
            pixels = (uint64_t)inner.frames[0].width * inner.frames[0].height;
            if (pixels > budget - total) st = XX_IMAGE_ERR_LIMIT;
            else {
                dst = xx_image_add_frame(img, inner.frames[0].width, inner.frames[0].height);
                if (!dst) st = XX_IMAGE_ERR_MEMORY;
                else {
                    memcpy(dst->rgba, inner.frames[0].rgba, (size_t)pixels * 4);
                    total += pixels;
                    img->info.has_alpha |= inner.info.has_alpha;
                    img->info.is_lossy |= inner.info.is_lossy;
                }
            }
        }
        xx_image_free(&inner);
        if (st != XX_IMAGE_OK) return st;
        if (!o->skip_metadata) xx_image_add_prop_uint(img, "EVD", "resource id", id);
        p += 12 + (size_t)z;
        if (o->first_frame_only) break;
    }
    img->info.frame_count = count; img->info.color_model = XX_IMAGE_COLOR_RGBA;
    img->info.bits_per_sample = 8; img->info.bits_per_pixel = 32; img->info.channels = 4;
    img->info.is_compressed = true;
    XX_IMAGE_SET_STR(img->info.compression, "PNG/JPEG resources");
    return XX_IMAGE_OK;
}
const xx_image_codec xx_image_codec_evd = {"evd", "EVD map image resources", "evd", "application/x-evd", XX_IMAGE_CODEC_LOAD | XX_IMAGE_CODEC_MULTIFRAME | XX_IMAGE_CODEC_ALPHA | XX_IMAGE_CODEC_INFO, 2927, evd_probe, evd_load, NULL};
