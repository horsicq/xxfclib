/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * .astc (ARM astcenc): magic 13 AB A1 5C, block size x / y / z (bytes), image
 * size x / y / z (24-bit little-endian), then 16-byte blocks in raster order.
 * Load: all 14 2D footprints, LDR profile (HDR blocks and illegal encodings
 * decode to the error colour, opaque magenta, as the specification requires
 * of an LDR decoder).  3D block footprints are not supported.
 */

#include "../xx_image_blocks.h"

#include <string.h>

static uint32_t astc_u24(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16);
}

static int astc_probe(const uint8_t *d, size_t n)
{
    if (n < 16 || d[0] != 0x13 || d[1] != 0xAB || d[2] != 0xA1 || d[3] != 0x5C) return 0;
    if (d[4] < 3 || d[4] > 12 || d[5] < 3 || d[5] > 12 || d[6] < 1 || d[6] > 12) return 0;
    if (!astc_u24(d + 7) || !astc_u24(d + 10) || !astc_u24(d + 13)) return 0;
    return 100;
}

static xx_image_status astc_load(const uint8_t *d, size_t n, const xx_image_load_options *o, xx_image *img)
{
    xx_image_texel_format tf;
    uint32_t w, h, depth;
    xx_image_status st;
    if (!astc_probe(d, n)) return XX_IMAGE_ERR_FORMAT;
    w = astc_u24(d + 7);
    h = astc_u24(d + 10);
    depth = astc_u24(d + 13);
    memset(&tf, 0, sizeof(tf));
    tf.block = xx_image_block_astc(d[4], d[5]);
    if (d[6] != 1 || depth != 1 || tf.block == XX_IMAGE_BLOCK_NONE) return XX_IMAGE_ERR_UNSUPPORTED; /* 3D */
    st = xx_image_texel_decode_frame(img, &tf, d + 16, n - 16, w, h, 1, o);
    if (st != XX_IMAGE_OK) return st;
    xx_image_texel_describe(img, &tf);
    if (!o->skip_metadata) {
        xx_image_add_prop_uint(img, "ASTC", "block width", d[4]);
        xx_image_add_prop_uint(img, "ASTC", "block height", d[5]);
        xx_image_add_prop_uint(img, "ASTC", "block depth", d[6]);
    }
    return XX_IMAGE_OK;
}

const xx_image_codec xx_image_codec_astc = {"astc", "ASTC texture", "astc", "image/x-astc", XX_IMAGE_CODEC_LOAD | XX_IMAGE_CODEC_INFO,
                                            921 /* XX_FILE_TYPE_ASTC_TEXTURE */, astc_probe, astc_load, NULL};
