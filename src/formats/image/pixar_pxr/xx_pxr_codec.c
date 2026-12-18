/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Pixar Image Computer pictures (.pxr).  Decoded: the "dumped" (uncompressed,
 * pixel interleaved) 8-bit RGB layout (channel/depth words 14, 2) at offset
 * 1024.  Other layouts (encoded / 12-bit storage) return XX_IMAGE_ERR_UNSUPPORTED.  PIL
 * reads the same RGB subset.  Load only.
 */

#include "xxfclib/formats/image/xx_image_codec.h"
#include "xx_pixar_pxr_format.h"

static xx_image_status pxr_load(const uint8_t *d, size_t n, const xx_image_load_options *o, xx_image *img)
{
    uint32_t w, h;
    unsigned c0, c1, ch;
    size_t count, i;
    xx_image_frame *f;
    xx_image_status st;
    if (pxr_probe(d, n) <= 0) return n < 512 ? XX_IMAGE_ERR_CORRUPT : XX_IMAGE_ERR_FORMAT;
    h = xx_image_rd_u16le(d + 416);
    w = xx_image_rd_u16le(d + 418);
    c0 = xx_image_rd_u16le(d + 424);
    c1 = xx_image_rd_u16le(d + 426);
    if (c0 == 14 && c1 == 2) ch = 3;
    else return XX_IMAGE_ERR_UNSUPPORTED;
    st = xx_image_check_dimensions(w, h, o);
    if (st != XX_IMAGE_OK) return st;
    count = (size_t)w * h;
    if (!xx_image_in_range(n, 1024, count * ch)) return XX_IMAGE_ERR_CORRUPT;
    f = xx_image_add_frame(img, w, h);
    if (!f) return XX_IMAGE_ERR_MEMORY;
    for (i = 0; i < count; ++i) {
        const uint8_t *p = d + 1024 + i * ch;
        f->rgba[i * 4] = p[0];
        f->rgba[i * 4 + 1] = p[ch == 3 ? 1 : 0];
        f->rgba[i * 4 + 2] = p[ch == 3 ? 2 : 0];
        f->rgba[i * 4 + 3] = 255;
    }
    img->info.color_model = ch == 3 ? XX_IMAGE_COLOR_RGB : XX_IMAGE_COLOR_GRAY;
    img->info.channels = ch;
    img->info.bits_per_sample = 8;
    img->info.bits_per_pixel = 8 * ch;
    XX_IMAGE_SET_STR(img->info.compression, "none");
    if (!o->skip_metadata) {
        xx_image_add_prop_uint(img, "PXR", "channel code", c0);
        xx_image_add_prop_uint(img, "PXR", "depth code", c1);
    }
    return XX_IMAGE_OK;
}

const xx_image_codec xx_image_codec_pxr = {
    "pxr",
    "Pixar Image Computer",
    "pxr;picio",
    "image/x-pixar",
    XX_IMAGE_CODEC_LOAD | XX_IMAGE_CODEC_INFO,
    XX_FILE_TYPE_PIXAR_PXR,
    pxr_probe,
    pxr_load,
    NULL
};
