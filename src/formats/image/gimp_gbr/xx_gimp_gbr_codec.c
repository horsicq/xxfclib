/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * GIMP GBR v1/v2: samples are exposed as stored grayscale or straight RGBA.
 */
#include "xxfclib/formats/image/xx_image_codec.h"
#include <string.h>

/* Also used by the GIH sequence reader.  No allocation until the complete
 * record has been checked.  A grayscale brush is an L image, as in Pillow. */
xx_image_status xx_gimp_gbr_decode_record(const uint8_t *d, size_t n,
                                         const xx_image_load_options *o, xx_image *img,
                                         size_t *used, bool decode)
{
    uint32_t hs, v, w, h, bpp, fixed;
    size_t bytes, pixels;
    xx_image_status st;
    xx_image_frame *f;
    if (n < 20) return XX_IMAGE_ERR_CORRUPT;
    hs = xx_image_rd_u32be(d); v = xx_image_rd_u32be(d + 4);
    w = xx_image_rd_u32be(d + 8); h = xx_image_rd_u32be(d + 12);
    bpp = xx_image_rd_u32be(d + 16);
    if (v != 1 && v != 2) return XX_IMAGE_ERR_UNSUPPORTED;
    fixed = v == 1 ? 20 : 28;
    if (bpp != 1 && bpp != 4) return XX_IMAGE_ERR_UNSUPPORTED;
    st = xx_image_check_dimensions(w, h, o);
    if (st != XX_IMAGE_OK) return st;
    if ((uint64_t)w * h > 67108864) return XX_IMAGE_ERR_LIMIT;
    if (hs <= fixed || hs - fixed > 65536 || !xx_image_in_range(n, 0, hs)) return XX_IMAGE_ERR_CORRUPT;
    if (v == 2 && memcmp(d + 20, "GIMP", 4)) return XX_IMAGE_ERR_FORMAT;
    if (d[hs - 1] || memchr(d + fixed, 0, hs - fixed - 1)) return XX_IMAGE_ERR_CORRUPT;
    pixels = (size_t)w * h; bytes = pixels * bpp;
    if (!xx_image_in_range(n, hs, bytes)) return XX_IMAGE_ERR_CORRUPT;
    *used = hs + bytes;
    if (!decode) return XX_IMAGE_OK;
    f = xx_image_add_frame(img, w, h);
    if (!f) return XX_IMAGE_ERR_MEMORY;
    if (bpp == 4) memcpy(f->rgba, d + hs, bytes);
    else for (size_t i = 0; i < pixels; ++i) {
        uint8_t value = d[hs + i];
        f->rgba[i * 4] = value; f->rgba[i * 4 + 1] = value;
        f->rgba[i * 4 + 2] = value; f->rgba[i * 4 + 3] = 255;
    }
    img->info.color_model = bpp == 4 ? XX_IMAGE_COLOR_RGBA : XX_IMAGE_COLOR_GRAY;
    img->info.channels = bpp; img->info.bits_per_sample = 8; img->info.bits_per_pixel = bpp * 8;
    img->info.has_alpha = bpp == 4;
    XX_IMAGE_SET_STR(img->info.compression, "none");
    if (!o->skip_metadata) xx_image_add_prop_textn(img, "GBR", "name", (const char *)d + fixed, hs - fixed - 1);
    return XX_IMAGE_OK;
}

static int gbr_probe(const uint8_t *d, size_t n)
{
    uint32_t hs;
    if (n < 29 || xx_image_rd_u32be(d + 4) != 2 || memcmp(d + 20, "GIMP", 4)) return 0;
    hs = xx_image_rd_u32be(d);
    return hs > 28 && hs <= 65564 && xx_image_rd_u32be(d + 8) && xx_image_rd_u32be(d + 12) &&
           (xx_image_rd_u32be(d + 16) == 1 || xx_image_rd_u32be(d + 16) == 4) ? 100 : 0;
}
static xx_image_status gbr_load(const uint8_t *d, size_t n, const xx_image_load_options *o, xx_image *img)
{
    size_t used;
    return xx_gimp_gbr_decode_record(d, n, o, img, &used, true);
}
const xx_image_codec xx_image_codec_gimp_gbr = {
    "gimp_gbr", "GIMP brush", "gbr", "image/x-gimp-gbr",
    XX_IMAGE_CODEC_LOAD | XX_IMAGE_CODEC_ALPHA | XX_IMAGE_CODEC_INFO, XX_FILE_TYPE_GIMP_GBR, gbr_probe, gbr_load, NULL
};
