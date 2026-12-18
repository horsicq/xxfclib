/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Microsoft Paint (.msp, Windows 1.x/2.x Paint).  Version 1 ("DanM"): rows
 * of (width + 7) / 8 bytes, most significant bit first.  Version 2 ("LinS"):
 * a map of u16 row lengths after the header, then every row run-length
 * encoded: 0 n v = n bytes v, else c = c literal bytes; a zero-length row is
 * blank (white).  Set bits are white, clear bits black.  Load only.
 */

#include "xxfclib/formats/image/xx_image_codec.h"
#include "xx_ms_paint_format.h"

#include <stdlib.h>
#include <string.h>

static void msp_row_to_rgba(const uint8_t *bits, uint32_t w, uint8_t *dst)
{
    uint32_t x;
    for (x = 0; x < w; ++x) {
        uint8_t v = (bits[x >> 3] >> (7U - (x & 7U))) & 1U ? 255 : 0;
        dst[x * 4] = dst[x * 4 + 1] = dst[x * 4 + 2] = v;
        dst[x * 4 + 3] = 255;
    }
}

static xx_image_status msp_load(const uint8_t *d, size_t n, const xx_image_load_options *o, xx_image *img)
{
    uint32_t w, h, y;
    size_t stride;
    xx_image_frame *f;
    xx_image_status st;
    bool v2, truncated = false;
    if (n < 32) return XX_IMAGE_ERR_CORRUPT;
    if (msp_probe(d, n) <= 0) return XX_IMAGE_ERR_FORMAT;
    v2 = d[0] == 'L';
    w = xx_image_rd_u16le(d + 4);
    h = xx_image_rd_u16le(d + 6);
    st = xx_image_check_dimensions(w, h, o);
    if (st != XX_IMAGE_OK) return st;
    stride = (w + 7U) / 8U;
    f = xx_image_add_frame(img, w, h);
    if (!f) return XX_IMAGE_ERR_MEMORY;
    if (!v2) {
        if (!xx_image_in_range(n, 32, stride * h)) return XX_IMAGE_ERR_CORRUPT;
        for (y = 0; y < h; ++y) msp_row_to_rgba(d + 32 + stride * y, w, f->rgba + (size_t)y * w * 4);
    } else {
        uint8_t *row = (uint8_t *)malloc(stride);
        size_t at = 32 + 2 * (size_t)h;
        if (!row) return XX_IMAGE_ERR_MEMORY;
        if (!xx_image_in_range(n, 32, 2 * (size_t)h)) {
            free(row);
            return XX_IMAGE_ERR_CORRUPT;
        }
        for (y = 0; y < h; ++y) {
            size_t len = xx_image_rd_u16le(d + 32 + 2 * y), i = 0, o2 = 0;
            memset(row, 0xFF, stride);
            if (len && !xx_image_in_range(n, at, len)) {
                truncated = true;
                len = at < n ? n - at : 0;
            }
            if (len) memset(row, 0, stride);
            while (i < len && o2 < stride) {
                uint8_t t = d[at + i++];
                if (t == 0) {
                    size_t c;
                    if (len - i < 2) break;
                    c = d[at + i];
                    if (c > stride - o2) c = stride - o2;
                    memset(row + o2, d[at + i + 1], c);
                    o2 += c;
                    i += 2;
                } else {
                    size_t c = t;
                    if (c > len - i) c = len - i;
                    if (c > stride - o2) c = stride - o2;
                    memcpy(row + o2, d + at + i, c);
                    o2 += c;
                    i += t;
                }
            }
            msp_row_to_rgba(row, w, f->rgba + (size_t)y * w * 4);
            at += len;
        }
        free(row);
        if (truncated) return XX_IMAGE_ERR_CORRUPT;
    }
    img->info.color_model = XX_IMAGE_COLOR_BILEVEL;
    img->info.bits_per_pixel = 1;
    img->info.bits_per_sample = 1;
    img->info.channels = 1;
    img->info.is_compressed = v2;
    XX_IMAGE_SET_STR(img->info.compression, v2 ? "MSP RLE" : "none");
    XX_IMAGE_SET_STR(img->info.version, v2 ? "2" : "1");
    if (!o->skip_metadata) {
        xx_image_add_prop_uint(img, "MSP", "version", v2 ? 2 : 1);
        xx_image_add_prop_uint(img, "MSP", "x aspect", xx_image_rd_u16le(d + 8));
        xx_image_add_prop_uint(img, "MSP", "y aspect", xx_image_rd_u16le(d + 10));
        xx_image_add_prop_uint(img, "MSP", "printer width", xx_image_rd_u16le(d + 16));
        xx_image_add_prop_uint(img, "MSP", "printer height", xx_image_rd_u16le(d + 18));
    }
    return XX_IMAGE_OK;
}

const xx_image_codec xx_image_codec_msp = {
    "msp",
    "Microsoft Paint",
    "msp",
    "image/x-msp",
    XX_IMAGE_CODEC_LOAD | XX_IMAGE_CODEC_INFO,
    XX_FILE_TYPE_MS_PAINT,
    msp_probe,
    msp_load,
    NULL
};
