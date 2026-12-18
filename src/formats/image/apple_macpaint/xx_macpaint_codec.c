/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * MacPaint documents (layout in xx_apple_macpaint_format.h): 576 x 720
 * monochrome, set bit = black.  Load only.
 */

#include "xxfclib/formats/image/xx_image_codec.h"
#include "xx_apple_macpaint_format.h"

#include <stdlib.h>

static xx_image_status mac_load(const uint8_t *d, size_t n, const xx_image_load_options *o, xx_image *img)
{
    long base = mac_base(d, n);
    uint8_t *bits;
    xx_image_frame *f;
    xx_image_status st;
    size_t i;
    if (base < 0) return n < 512 ? XX_IMAGE_ERR_CORRUPT : XX_IMAGE_ERR_FORMAT;
    st = xx_image_check_dimensions(MAC_W, MAC_H, o);
    if (st != XX_IMAGE_OK) return st;
    bits = (uint8_t *)malloc((size_t)MAC_ROW * MAC_H);
    if (!bits) return XX_IMAGE_ERR_MEMORY;
    if (!mac_unpack(d, n, (size_t)base + 512U, bits)) {
        free(bits);
        return XX_IMAGE_ERR_CORRUPT;
    }
    f = xx_image_add_frame(img, MAC_W, MAC_H);
    if (!f) {
        free(bits);
        return XX_IMAGE_ERR_MEMORY;
    }
    for (i = 0; i < (size_t)MAC_W * MAC_H; ++i) {
        uint8_t v = (bits[i >> 3] >> (7U - (i & 7U))) & 1U ? 0 : 255;
        f->rgba[i * 4] = f->rgba[i * 4 + 1] = f->rgba[i * 4 + 2] = v;
        f->rgba[i * 4 + 3] = 255;
    }
    free(bits);
    img->palette[0] = 0xFFFFFFFFU;
    img->palette[1] = 0x000000FFU;
    img->palette_count = 2;
    img->info.color_model = XX_IMAGE_COLOR_INDEXED;
    img->info.channels = 1;
    img->info.bits_per_sample = 1;
    img->info.bits_per_pixel = 1;
    img->info.palette_entries = 2;
    img->info.is_compressed = true;
    XX_IMAGE_SET_STR(img->info.compression, "PackBits");
    if (!o->skip_metadata) {
        xx_image_add_prop_uint(img, "MacPaint", "version", xx_image_rd_u32be(d + base));
        xx_image_add_prop_bool(img, "MacPaint", "MacBinary", base != 0);
    }
    return XX_IMAGE_OK;
}

const xx_image_codec xx_image_codec_macpaint = {
    "macpaint",
    "MacPaint",
    "pntg;mac;macp",
    "image/x-macpaint",
    XX_IMAGE_CODEC_LOAD | XX_IMAGE_CODEC_INFO,
    XX_FILE_TYPE_APPLE_MACPAINT,
    mac_probe,
    mac_load,
    NULL
};
