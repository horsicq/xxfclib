/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * PKM (Ericsson etcpack): "PKM " + version "10" / "20", big-endian u16 data
 * type, padded width and height (multiples of 4), real width and height,
 * then the 4x4 blocks.  Load: ETC1, ETC2 RGB / RGBA8 / RGB A1 (and their sRGB
 * types) and EAC R11 / RG11, unsigned and signed.
 */

#include "../xx_image_blocks.h"

#include <string.h>

static int pkm_probe(const uint8_t *d, size_t n)
{
    if (n < 16 || memcmp(d, "PKM ", 4) != 0) return 0;
    if (!((d[4] == '1' || d[4] == '2') && d[5] == '0')) return 0;
    if (xx_image_rd_u16be(d + 6) > 11) return 0;
    if (!xx_image_rd_u16be(d + 12) || !xx_image_rd_u16be(d + 14)) return 0;
    return 100;
}

static xx_image_status pkm_load(const uint8_t *d, size_t n, const xx_image_load_options *o, xx_image *img)
{
    static const xx_image_block_format types[12] = {XX_IMAGE_BLOCK_ETC1,      XX_IMAGE_BLOCK_ETC2_RGB,  XX_IMAGE_BLOCK_NONE,      XX_IMAGE_BLOCK_ETC2_RGBA,
                                                    XX_IMAGE_BLOCK_ETC2_RGB_A1, XX_IMAGE_BLOCK_EAC_R11U,  XX_IMAGE_BLOCK_EAC_RG11U, XX_IMAGE_BLOCK_EAC_R11S,
                                                    XX_IMAGE_BLOCK_EAC_RG11S, XX_IMAGE_BLOCK_ETC2_RGB,  XX_IMAGE_BLOCK_ETC2_RGBA, XX_IMAGE_BLOCK_ETC2_RGB_A1};
    uint32_t type, pw, ph, w, h;
    xx_image_texel_format tf;
    xx_image_frame *f, tmp;
    xx_image_status st;
    if (!pkm_probe(d, n)) return XX_IMAGE_ERR_FORMAT;
    type = xx_image_rd_u16be(d + 6);
    pw = xx_image_rd_u16be(d + 8);
    ph = xx_image_rd_u16be(d + 10);
    w = xx_image_rd_u16be(d + 12);
    h = xx_image_rd_u16be(d + 14);
    memset(&tf, 0, sizeof(tf));
    tf.block = types[type];
    if (tf.block == XX_IMAGE_BLOCK_NONE) return XX_IMAGE_ERR_UNSUPPORTED; /* 2: the abandoned "ETC2 RGBA old" type */
    /* the blocks cover the padded size; files with a zero or smaller padded size use the real one */
    if (pw < w) pw = (w + 3) & ~3U;
    if (ph < h) ph = (h + 3) & ~3U;
    st = xx_image_texel_decode_frame(img, &tf, d + 16, n - 16, pw, ph, 1, o);
    if (st != XX_IMAGE_OK) return st;
    f = &img->frames[img->frame_count - 1];
    if (pw != w || ph != h) { /* crop in place: rows move towards the start */
        tmp = *f;
        for (uint32_t y = 1; y < h; ++y) memmove(tmp.rgba + (size_t)y * w * 4, tmp.rgba + (size_t)y * pw * 4, (size_t)w * 4);
        f->width = w;
        f->height = h;
    }
    xx_image_texel_describe(img, &tf);
    if (!o->skip_metadata) {
        char v[3] = {(char)d[4], (char)d[5], 0};
        xx_image_add_prop_text(img, "PKM", "version", v);
        xx_image_add_prop_uint(img, "PKM", "data type", type);
        xx_image_add_prop_uint(img, "PKM", "padded width", xx_image_rd_u16be(d + 8));
        xx_image_add_prop_uint(img, "PKM", "padded height", xx_image_rd_u16be(d + 10));
    }
    return XX_IMAGE_OK;
}

const xx_image_codec xx_image_codec_pkm = {"pkm", "Ericsson ETC1 / ETC2 texture", "pkm", "image/x-pkm", XX_IMAGE_CODEC_LOAD | XX_IMAGE_CODEC_INFO,
                                           922 /* XX_FILE_TYPE_PKM_TEXTURE */, pkm_probe, pkm_load, NULL};
