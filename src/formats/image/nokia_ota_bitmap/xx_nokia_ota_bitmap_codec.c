/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Nokia Over-The-Air bitmap (.otb) codec, load only.
 *
 * Info field (0x00: 8-bit width/height; 0x10: 16-bit big-endian width/height),
 * width, height, depth (1), then 1-bit pixels, most significant bit first,
 * every row starting on a byte boundary, 1 = black.  The format has no magic:
 * the probe answers only when the header is valid and the file size is
 * exactly the header plus the pixel rows.
 */

#include "xxfclib/formats/image/xx_image_codec.h"

#include <string.h>

static bool otb_header(const uint8_t *d, size_t n, uint32_t *w, uint32_t *h, size_t *hdr)
{
    if (n < 4) return false;
    if (d[0] == 0x00) {
        *w = d[1];
        *h = d[2];
        if (d[3] != 1) return false;
        *hdr = 4;
    } else if (d[0] == 0x10) {
        if (n < 6) return false;
        *w = xx_image_rd_u16be(d + 1);
        *h = xx_image_rd_u16be(d + 3);
        if (d[5] != 1) return false;
        *hdr = 6;
    } else {
        return false;
    }
    return *w != 0 && *h != 0;
}

static int otb_probe(const uint8_t *d, size_t n)
{
    uint32_t w, h;
    size_t hdr;
    if (!otb_header(d, n, &w, &h, &hdr)) return 0;
    return n == hdr + (size_t)((w + 7) / 8) * h ? 20 : 0;
}

static xx_image_status otb_load(const uint8_t *d, size_t n, const xx_image_load_options *o, xx_image *img)
{
    uint32_t w, h;
    size_t hdr, stride;
    xx_image_frame *f;
    xx_image_status st;
    if (!otb_header(d, n, &w, &h, &hdr)) return XX_IMAGE_ERR_FORMAT;
    st = xx_image_check_dimensions(w, h, o);
    if (st != XX_IMAGE_OK) return st;
    stride = (w + 7) / 8;
    if (!xx_image_in_range(n, hdr, stride * h)) return XX_IMAGE_ERR_CORRUPT;
    f = xx_image_add_frame(img, w, h);
    if (!f) return XX_IMAGE_ERR_MEMORY;
    for (uint32_t y = 0; y < h; ++y) {
        const uint8_t *row = d + hdr + (size_t)y * stride;
        for (uint32_t x = 0; x < w; ++x) {
            uint8_t v = ((row[x / 8] >> (7 - x % 8)) & 1) ? 0 : 255;
            uint8_t *p = f->rgba + ((size_t)y * w + x) * 4;
            p[0] = p[1] = p[2] = v;
            p[3] = 255;
        }
    }
    img->info.color_model = XX_IMAGE_COLOR_BILEVEL;
    img->info.channels = 1;
    img->info.bits_per_pixel = 1;
    img->info.bits_per_sample = 1;
    XX_IMAGE_SET_STR(img->info.compression, "none");
    if (!o->skip_metadata) {
        xx_image_add_prop_uint(img, "OTB", "info field", d[0]);
        xx_image_add_prop_uint(img, "OTB", "width", w);
        xx_image_add_prop_uint(img, "OTB", "height", h);
    }
    return XX_IMAGE_OK;
}

const xx_image_codec xx_image_codec_otb = {"otb", "Nokia OTA Bitmap", "otb", "image/vnd.nok-oplogo-color",
                                           XX_IMAGE_CODEC_LOAD | XX_IMAGE_CODEC_INFO,
                                           XX_FILE_TYPE_NOKIA_OTA_BITMAP, otb_probe, otb_load, NULL};
