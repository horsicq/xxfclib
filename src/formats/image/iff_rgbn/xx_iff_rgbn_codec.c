/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * IFF RGBN / RGB8 true-colour images (layout in xx_iff_rgbn_format.h).  Run
 * words fill pixels left to right, top to bottom; RGBN 4-bit channels are
 * scaled by 17.  The genlock bit is ignored; pixels are opaque (as FFmpeg's
 * iff decoder outputs them).
 * Load only.
 */

#include "xxfclib/formats/image/xx_image_codec.h"
#include "xx_iff_rgbn_format.h"

static xx_image_status rgbn_load(const uint8_t *d, size_t n, const xx_image_load_options *o, xx_image *img)
{
    int kind = rgbn_kind(d, n);
    const uint8_t *bm, *body;
    uint32_t blen, len, w, h, x = 0, y = 0;
    size_t at = 0, word;
    xx_image_frame *f;
    xx_image_status st;
    bool done = false;
    if (!kind) return n < 40 ? XX_IMAGE_ERR_CORRUPT : XX_IMAGE_ERR_FORMAT;
    bm = xx_iff_chunk(d, n, "BMHD", &blen);
    w = xx_image_rd_u16be(bm);
    h = xx_image_rd_u16be(bm + 2);
    if (bm[10] != 4) return XX_IMAGE_ERR_UNSUPPORTED;
    st = xx_image_check_dimensions(w, h, o);
    if (st != XX_IMAGE_OK) return st;
    body = xx_iff_chunk(d, n, "BODY", &len);
    if (!body) return XX_IMAGE_ERR_CORRUPT;
    f = xx_image_add_frame(img, w, h);
    if (!f) return XX_IMAGE_ERR_MEMORY;
    word = kind == 1 ? 2U : 4U;
    while (!done && len - at >= word) {
        uint8_t r, g, b;
        uint32_t count, i;
        if (kind == 1) {
            unsigned v = xx_image_rd_u16be(body + at);
            r = (uint8_t)(((v >> 12) & 15U) * 17U);
            g = (uint8_t)(((v >> 8) & 15U) * 17U);
            b = (uint8_t)(((v >> 4) & 15U) * 17U);
            count = v & 7U;
        } else {
            r = body[at];
            g = body[at + 1];
            b = body[at + 2];
            count = body[at + 3] & 0x7FU;
        }
        at += word;
        if (!count) {
            if (at >= len) break;
            count = body[at++];
            if (!count) {
                if (at + 2 > len) break;
                count = xx_image_rd_u16be(body + at);
                at += 2;
                if (!count) break;
            }
        }
        for (i = 0; i < count; ++i) {
            uint8_t *p = f->rgba + ((size_t)y * w + x) * 4;
            p[0] = r;
            p[1] = g;
            p[2] = b;
            p[3] = 255;
            if (++x >= w) {
                x = 0;
                if (++y >= h) {
                    done = true;
                    break;
                }
            }
        }
    }
    /* pixels never written stay 0 (transparent black) */
    img->info.color_model = XX_IMAGE_COLOR_RGB;
    img->info.channels = 3;
    img->info.bits_per_sample = kind == 1 ? 4 : 8;
    img->info.bits_per_pixel = kind == 1 ? 12 : 24;
    img->info.is_compressed = true;
    XX_IMAGE_SET_STR(img->info.compression, kind == 1 ? "RGBN RLE" : "RGB8 RLE");
    if (!o->skip_metadata) xx_image_add_prop_bool(img, "IFF", "complete", done);
    return XX_IMAGE_OK;
}

const xx_image_codec xx_image_codec_iff_rgbn = {
    "iff_rgbn",
    "IFF RGBN image",
    "rgbn",
    "image/x-iff-rgbn",
    XX_IMAGE_CODEC_LOAD | XX_IMAGE_CODEC_INFO,
    XX_FILE_TYPE_IFF_RGBN,
    rgbn_probe,
    rgbn_load,
    NULL
};

const xx_image_codec xx_image_codec_iff_rgb8 = {
    "iff_rgb8",
    "IFF RGB8 image",
    "rgb8",
    "image/x-iff-rgb8",
    XX_IMAGE_CODEC_LOAD | XX_IMAGE_CODEC_INFO,
    XX_FILE_TYPE_IFF_RGB8,
    rgb8_probe,
    rgbn_load,
    NULL
};
