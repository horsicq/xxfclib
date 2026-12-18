/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * GIMP PAT version 1, grayscale, grayscale/alpha, RGB and RGBA.
 */
#include "xxfclib/formats/image/xx_image_codec.h"
#include <string.h>

static int pat_probe(const uint8_t *d, size_t n)
{
    uint32_t hs, bpp;
    if (n < 25 || xx_image_rd_u32be(d + 4) != 1 || memcmp(d + 20, "GPAT", 4)) return 0;
    hs = xx_image_rd_u32be(d); bpp = xx_image_rd_u32be(d + 16);
    return hs > 24 && hs <= 65560 && bpp >= 1 && bpp <= 4 &&
           xx_image_rd_u32be(d + 8) && xx_image_rd_u32be(d + 12) ? 100 : 0;
}
static xx_image_status pat_load(const uint8_t *d, size_t n, const xx_image_load_options *o, xx_image *img)
{
    uint32_t hs, w, h, bpp;
    size_t pixels;
    xx_image_status st;
    xx_image_frame *f;
    if (n < 25 || memcmp(d + 20, "GPAT", 4)) return XX_IMAGE_ERR_FORMAT;
    if (xx_image_rd_u32be(d + 4) != 1) return XX_IMAGE_ERR_UNSUPPORTED;
    hs = xx_image_rd_u32be(d); w = xx_image_rd_u32be(d + 8);
    h = xx_image_rd_u32be(d + 12); bpp = xx_image_rd_u32be(d + 16);
    if (bpp < 1 || bpp > 4) return XX_IMAGE_ERR_UNSUPPORTED;
    st = xx_image_check_dimensions(w, h, o);
    if (st != XX_IMAGE_OK) return st;
    if ((uint64_t)w * h > 67108864) return XX_IMAGE_ERR_LIMIT;
    pixels = (size_t)w * h;
    if (hs <= 24 || hs - 24 > 65536 || !xx_image_in_range(n, 0, hs) || d[hs - 1] ||
        memchr(d + 24, 0, hs - 25) || !xx_image_in_range(n, hs, pixels * bpp)) return XX_IMAGE_ERR_CORRUPT;
    f = xx_image_add_frame(img, w, h);
    if (!f) return XX_IMAGE_ERR_MEMORY;
    for (size_t i = 0; i < pixels; ++i) {
        const uint8_t *s = d + hs + i * bpp;
        uint8_t *q = f->rgba + i * 4;
        q[0] = s[0]; q[1] = bpp < 3 ? s[0] : s[1]; q[2] = bpp < 3 ? s[0] : s[2];
        q[3] = bpp == 2 ? s[1] : bpp == 4 ? s[3] : 255;
    }
    img->info.color_model = bpp == 1 ? XX_IMAGE_COLOR_GRAY : bpp == 2 ? XX_IMAGE_COLOR_GRAY_ALPHA : bpp == 4 ? XX_IMAGE_COLOR_RGBA : XX_IMAGE_COLOR_RGB;
    img->info.channels = bpp; img->info.bits_per_sample = 8; img->info.bits_per_pixel = bpp * 8;
    img->info.has_alpha = !(bpp & 1);
    XX_IMAGE_SET_STR(img->info.compression, "none");
    if (!o->skip_metadata) xx_image_add_prop_textn(img, "PAT", "name", (const char *)d + 24, hs - 25);
    return XX_IMAGE_OK;
}
const xx_image_codec xx_image_codec_gimp_pat = {
    "gimp_pat", "GIMP pattern", "pat", "image/x-gimp-pat",
    XX_IMAGE_CODEC_LOAD | XX_IMAGE_CODEC_ALPHA | XX_IMAGE_CODEC_INFO, XX_FILE_TYPE_GIMP_PAT, pat_probe, pat_load, NULL
};
