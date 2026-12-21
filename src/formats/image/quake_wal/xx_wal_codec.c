/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Quake II textures (.wal): the full-size mip level (the three smaller ones
 * are reported as mipmaps, not decoded), coloured with the Quake II palette
 * (xx_quake2_palette.inc, the palette PIL uses).  Load only.
 */

#include "xxfclib/formats/image/xx_image_codec.h"
#include "xx_quake_wal_format.h"

#include <string.h>

static const uint8_t g_quake2_palette[768] = {
#include "xx_quake2_palette.inc"
};

static xx_image_status wal_load(const uint8_t *d, size_t n, const xx_image_load_options *o, xx_image *img)
{
    uint32_t w, h;
    unsigned k, i;
    xx_image_status st;
    uint64_t end = wal_end(d, n);
    if (!end) return n < 100 ? XX_IMAGE_ERR_CORRUPT : XX_IMAGE_ERR_FORMAT;
    w = xx_image_rd_u32le(d + 32);
    h = xx_image_rd_u32le(d + 36);
    st = xx_image_check_dimensions(w, h, o);
    if (st != XX_IMAGE_OK) return st;
    for (k = 0; k < 1; ++k) {
        uint32_t mw = w >> k, mh = h >> k;
        size_t off = xx_image_rd_u32le(d + 40 + 4 * k), count = (size_t)mw * mh, p;
        xx_image_frame *f;
        if (!mw || !mh) break;
        if (!xx_image_in_range(n, off, count)) {
            if (k == 0) return XX_IMAGE_ERR_CORRUPT;
            break;
        }
        f = xx_image_add_frame(img, mw, mh);
        if (!f) return XX_IMAGE_ERR_MEMORY;
        for (p = 0; p < count; ++p) {
            const uint8_t *c = g_quake2_palette + d[off + p] * 3;
            f->rgba[p * 4] = c[0];
            f->rgba[p * 4 + 1] = c[1];
            f->rgba[p * 4 + 2] = c[2];
            f->rgba[p * 4 + 3] = 255;
        }
    }
    for (i = 0; i < 256; ++i)
        img->palette[i] = ((uint32_t)g_quake2_palette[i * 3] << 24) | ((uint32_t)g_quake2_palette[i * 3 + 1] << 16) | ((uint32_t)g_quake2_palette[i * 3 + 2] << 8) | 0xFFU;
    img->palette_count = 256;
    img->width = w;
    img->height = h;
    img->info.color_model = XX_IMAGE_COLOR_INDEXED;
    img->info.bits_per_pixel = 8;
    img->info.bits_per_sample = 8;
    img->info.channels = 1;
    img->info.palette_entries = 256;
    img->info.mipmap_count = 4;
    img->info.frame_count = (uint32_t)img->frame_count;
    XX_IMAGE_SET_STR(img->info.compression, "none");
    if (!o->skip_metadata) {
        size_t name_len = 0, next_name_len = 0;
        while (name_len < 32 && d[name_len] != '\0') ++name_len;
        while (next_name_len < 32 && d[56 + next_name_len] != '\0') ++next_name_len;
        xx_image_add_prop_textn(img, "WAL", "name", (const char *)d, name_len);
        xx_image_add_prop_textn(img, "WAL", "next name", (const char *)d + 56, next_name_len);
        xx_image_add_prop_uint(img, "WAL", "flags", xx_image_rd_u32le(d + 88));
        xx_image_add_prop_uint(img, "WAL", "contents", xx_image_rd_u32le(d + 92));
        xx_image_add_prop_uint(img, "WAL", "value", xx_image_rd_u32le(d + 96));
    }
    return XX_IMAGE_OK;
}

const xx_image_codec xx_image_codec_wal = {
    "wal",
    "Quake II texture",
    "wal",
    "image/x-quake2-wal",
    XX_IMAGE_CODEC_LOAD | XX_IMAGE_CODEC_INFO,
    XX_FILE_TYPE_QUAKE_WAL,
    wal_probe,
    wal_load,
    NULL
};
