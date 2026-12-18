/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Kodak Photo CD (layout in xx_kodak_photocd_format.h): the Base image
 * (768 x 512), or Base/4 when the file is too short for Base.  PhotoYCC to
 * RGB as Kodak documents it and PIL implements it: L = 1.3584 Y,
 * C1 = 2.2179 (Cb - 156), C2 = 1.8215 (Cr - 137); R = L + C2,
 * G = L - 0.194 C1 - 0.509 C2, B = L + C1, clamped to 0..255; chroma is
 * replicated 2 x 2.  Orientation (as PIL): 1 rotates the picture 90 degrees
 * counter-clockwise, 3 90 degrees clockwise; 2 (180 degrees, which PIL
 * ignores) is applied too.
 * Load only.
 */

#include "xxfclib/formats/image/xx_image_codec.h"
#include "xx_kodak_photocd_format.h"

#include <stdlib.h>

static uint8_t pcd_clamp(double v)
{
    if (v <= 0) return 0;
    if (v >= 255) return 255;
    return (uint8_t)(v + 0.5);
}

static xx_image_status pcd_load(const uint8_t *d, size_t n, const xx_image_load_options *o, xx_image *img)
{
    uint32_t w = PCD_BASE_W, h = PCD_BASE_H, x, y, ow, oh;
    size_t at = PCD_BASE_AT;
    unsigned orient;
    uint8_t *rgb;
    xx_image_frame *f;
    xx_image_status st;
    if (!pcd_header_ok(d, n)) return XX_IMAGE_ERR_FORMAT;
    if (!xx_image_in_range(n, at, (size_t)w * h * 3U / 2U)) {
        w = 384;
        h = 256;
        at = 0xB800;
        if (!xx_image_in_range(n, at, (size_t)w * h * 3U / 2U)) return XX_IMAGE_ERR_CORRUPT;
    }
    orient = n > 0xE02 ? d[0xE02] & 3U : 0;
    ow = (orient & 1U) ? h : w;
    oh = (orient & 1U) ? w : h;
    st = xx_image_check_dimensions(ow, oh, o);
    if (st != XX_IMAGE_OK) return st;
    rgb = (uint8_t *)malloc((size_t)w * h * 3U);
    if (!rgb) return XX_IMAGE_ERR_MEMORY;
    for (y = 0; y < h; y += 2) {
        const uint8_t *blk = d + at + (size_t)(y / 2) * w * 3U;
        const uint8_t *c1 = blk + 2U * w, *c2 = c1 + w / 2U;
        unsigned r;
        for (r = 0; r < 2; ++r) {
            for (x = 0; x < w; ++x) {
                double L = 1.3584 * blk[r * w + x];
                double C1 = 2.2179 * ((int)c1[x / 2] - 156);
                double C2 = 1.8215 * ((int)c2[x / 2] - 137);
                uint8_t *p = rgb + ((size_t)(y + r) * w + x) * 3U;
                p[0] = pcd_clamp(L + C2);
                p[1] = pcd_clamp(L - 0.194 * C1 - 0.509 * C2);
                p[2] = pcd_clamp(L + C1);
            }
        }
    }
    f = xx_image_add_frame(img, ow, oh);
    if (!f) {
        free(rgb);
        return XX_IMAGE_ERR_MEMORY;
    }
    for (y = 0; y < oh; ++y) {
        for (x = 0; x < ow; ++x) {
            uint32_t sx, sy;
            const uint8_t *p;
            uint8_t *q = f->rgba + ((size_t)y * ow + x) * 4U;
            if (orient == 1) { /* rotated 90 degrees counter-clockwise */
                sx = w - 1U - y;
                sy = x;
            } else if (orient == 3) { /* 90 degrees clockwise */
                sx = y;
                sy = h - 1U - x;
            } else if (orient == 2) {
                sx = w - 1U - x;
                sy = h - 1U - y;
            } else {
                sx = x;
                sy = y;
            }
            p = rgb + ((size_t)sy * w + sx) * 3U;
            q[0] = p[0];
            q[1] = p[1];
            q[2] = p[2];
            q[3] = 255;
        }
    }
    free(rgb);
    img->info.color_model = XX_IMAGE_COLOR_YCBCR;
    img->info.channels = 3;
    img->info.bits_per_sample = 8;
    img->info.bits_per_pixel = 12;
    XX_IMAGE_SET_STR(img->info.compression, "none");
    XX_IMAGE_SET_STR(img->info.pixel_format, "PhotoYCC 4:2:0");
    if (!o->skip_metadata) {
        xx_image_add_prop_uint(img, "PhotoCD", "orientation", orient);
        xx_image_add_prop_text(img, "PhotoCD", "resolution", w == PCD_BASE_W ? "Base" : "Base/4");
    }
    return XX_IMAGE_OK;
}

const xx_image_codec xx_image_codec_photocd = {
    "photocd",
    "Kodak Photo CD",
    "pcd",
    "image/x-photo-cd",
    XX_IMAGE_CODEC_LOAD | XX_IMAGE_CODEC_INFO,
    XX_FILE_TYPE_KODAK_PHOTOCD,
    pcd_probe,
    pcd_load,
    NULL
};
