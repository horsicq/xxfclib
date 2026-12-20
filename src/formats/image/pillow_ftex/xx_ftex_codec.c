/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * FTEX textures (layout in xx_pillow_ftex_format.h): the first format's
 * largest mip level, DXT1 (via xx_image_blocks.h, punch-through alpha kept) or
 * 24-bit RGB.  Load only.
 */

#include "xxfclib/formats/image/xx_image_codec.h"
#include "xx_pillow_ftex_format.h"
#include "../xx_image_blocks.h"

static xx_image_status ftex_load(const uint8_t *d, size_t n, const xx_image_load_options *o, xx_image *img)
{
    ftex_header h;
    xx_image_frame *f;
    xx_image_status st;
    const uint8_t *src;
    size_t count, i;
    if (!ftex_parse(d, n, &h)) return n < 32 ? XX_IMAGE_ERR_CORRUPT : XX_IMAGE_ERR_FORMAT;
    st = xx_image_check_dimensions(h.w, h.h, o);
    if (st != XX_IMAGE_OK) return st;
    if (!xx_image_in_range(n, (size_t)h.where + 4U, h.size)) return XX_IMAGE_ERR_CORRUPT;
    src = d + h.where + 4;
    count = (size_t)h.w * h.h;
    f = xx_image_add_frame(img, h.w, h.h);
    if (!f) return XX_IMAGE_ERR_MEMORY;
    if (h.format == 0) {
        st = xx_image_block_decode(XX_IMAGE_BLOCK_BC1, src, h.size, h.w, h.h, 0, f->rgba);
        if (st != XX_IMAGE_OK) return st;
        img->info.color_model = XX_IMAGE_COLOR_RGBA;
        img->info.has_alpha = true;
        img->info.channels = 4;
        img->info.bits_per_pixel = 4;
        img->info.is_compressed = true;
        XX_IMAGE_SET_STR(img->info.compression, "DXT1");
    } else {
        if ((uint64_t)count * 3U > h.size) return XX_IMAGE_ERR_CORRUPT;
        for (i = 0; i < count; ++i) {
            f->rgba[i * 4] = src[i * 3];
            f->rgba[i * 4 + 1] = src[i * 3 + 1];
            f->rgba[i * 4 + 2] = src[i * 3 + 2];
            f->rgba[i * 4 + 3] = 255;
        }
        img->info.color_model = XX_IMAGE_COLOR_RGB;
        img->info.channels = 3;
        img->info.bits_per_pixel = 24;
        XX_IMAGE_SET_STR(img->info.compression, "none");
    }
    img->info.bits_per_sample = 8;
    img->info.mipmap_count = h.mips;
    if (!o->skip_metadata) {
        xx_image_add_prop_uint(img, "FTEX", "version", xx_image_rd_u32le(d + 4));
        xx_image_add_prop_uint(img, "FTEX", "formats", h.formats);
        xx_image_add_prop_uint(img, "FTEX", "mipmaps", h.mips);
    }
    return XX_IMAGE_OK;
}

const xx_image_codec xx_image_codec_ftex = {
    "ftex",
    "FTEX texture",
    "ftc;ftu",
    "image/x-ftex",
    XX_IMAGE_CODEC_LOAD | XX_IMAGE_CODEC_INFO,
    XX_FILE_TYPE_PILLOW_FTEX,
    ftex_probe,
    ftex_load,
    NULL
};
