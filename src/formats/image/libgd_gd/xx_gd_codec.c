/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * libgd .gd (gd 2.x) and .gd2 images (layouts in xx_libgd_format.h): palette
 * or true colour, gd2 raw or zlib-compressed chunks.  gd alpha is 7-bit
 * (0 opaque .. 127 transparent) and becomes 255 .. 0; the transparent palette
 * index (when 0..255) gets alpha 0.  Two codecs share the loader: "gd" and
 * "gd2".  Load only.
 */

#include "xxfclib/formats/image/xx_image_codec.h"
#include "xx_libgd_format.h"

#include <stdlib.h>
#include <string.h>

static uint8_t gd_alpha(unsigned a)
{
    a &= 127U;
    return (uint8_t)(((127U - a) * 255U + 63U) / 127U);
}

static void gd_pixel(const gd_header *h, const uint32_t *pal, const uint8_t *p, uint8_t *dst)
{
    if (h->truecolor) {
        uint32_t v = xx_image_rd_u32be(p);
        dst[0] = (uint8_t)(v >> 16);
        dst[1] = (uint8_t)(v >> 8);
        dst[2] = (uint8_t)v;
        dst[3] = gd_alpha(v >> 24);
        if (h->transparent >= 0 && (v & 0xFFFFFFU) == ((uint32_t)h->transparent & 0xFFFFFFU)) dst[3] = 0;
    } else {
        xx_image_put_rgba(dst, pal[*p]);
    }
}

static xx_image_status gd_load(const uint8_t *d, size_t n, const xx_image_load_options *o, xx_image *img)
{
    gd_header h;
    uint32_t pal[256];
    unsigned bpp, k;
    xx_image_frame *f;
    xx_image_status st;
    if (!gd_parse(d, n, &h)) return n < 11 ? XX_IMAGE_ERR_CORRUPT : XX_IMAGE_ERR_FORMAT;
    st = xx_image_check_dimensions(h.w, h.h, o);
    if (st != XX_IMAGE_OK) return st;
    bpp = h.truecolor ? 4U : 1U;
    memset(pal, 0, sizeof(pal));
    if (!h.truecolor) {
        if (!xx_image_in_range(n, h.palette_at, (size_t)256 * h.pal_stride)) return XX_IMAGE_ERR_CORRUPT;
        for (k = 0; k < 256; ++k) {
            const uint8_t *e = d + h.palette_at + k * h.pal_stride;
            pal[k] = ((uint32_t)e[0] << 24) | ((uint32_t)e[1] << 16) | ((uint32_t)e[2] << 8) | (h.pal_stride == 4 ? gd_alpha(e[3]) : 255U);
        }
        if (h.transparent >= 0 && h.transparent < 256) pal[h.transparent] &= 0xFFFFFF00U;
        memcpy(img->palette, pal, sizeof(pal));
        img->palette_count = 256;
    }
    f = xx_image_add_frame(img, h.w, h.h);
    if (!f) return XX_IMAGE_ERR_MEMORY;
    if (!h.gd2) {
        size_t count = (size_t)h.w * h.h, i;
        if (!xx_image_in_range(n, h.data_at, count * bpp)) return XX_IMAGE_ERR_CORRUPT;
        for (i = 0; i < count; ++i) gd_pixel(&h, pal, d + h.data_at + i * bpp, f->rgba + i * 4);
    } else {
        size_t raw_at = h.data_at;
        unsigned cx, cy;
        for (cy = 0; cy < h.ncy; ++cy) {
            for (cx = 0; cx < h.ncx; ++cx) {
                unsigned x0 = cx * h.cs, y0 = cy * h.cs, cw, chh, x, y;
                size_t need;
                const uint8_t *src;
                uint8_t *buf = NULL;
                cw = h.w - x0 < h.cs ? h.w - x0 : h.cs;
                chh = h.h - y0 < h.cs ? h.h - y0 : h.cs;
                need = (size_t)cw * chh * bpp;
                if (h.compressed) {
                    size_t idx = h.index_at + ((size_t)cy * h.ncx + cx) * 8U, got = 0;
                    uint32_t off = xx_image_rd_u32be(d + idx), len = xx_image_rd_u32be(d + idx + 4);
                    if (!xx_image_in_range(n, off, len)) return XX_IMAGE_ERR_CORRUPT;
                    st = xx_image_zlib_inflate(d + off, len, need, need, &buf, &got);
                    if (st != XX_IMAGE_OK) return st;
                    if (got < need) {
                        free(buf);
                        return XX_IMAGE_ERR_CORRUPT;
                    }
                    src = buf;
                } else {
                    if (!xx_image_in_range(n, raw_at, need)) return XX_IMAGE_ERR_CORRUPT;
                    src = d + raw_at;
                    raw_at += need;
                }
                for (y = 0; y < chh; ++y)
                    for (x = 0; x < cw; ++x)
                        gd_pixel(&h, pal, src + ((size_t)y * cw + x) * bpp, f->rgba + ((size_t)(y0 + y) * h.w + x0 + x) * 4);
                free(buf);
            }
        }
    }
    img->info.color_model = h.truecolor ? XX_IMAGE_COLOR_RGBA : XX_IMAGE_COLOR_INDEXED;
    img->info.channels = h.truecolor ? 4 : 1;
    img->info.bits_per_sample = 8;
    img->info.bits_per_pixel = h.truecolor ? 32 : 8;
    img->info.palette_entries = h.truecolor ? 0 : 256;
    img->info.has_alpha = h.truecolor || h.transparent >= 0;
    img->info.is_compressed = h.compressed;
    XX_IMAGE_SET_STR(img->info.compression, h.compressed ? "zlib chunks" : "none");
    if (h.gd2) {
        char v[8];
        v[0] = (char)('0' + h.version);
        v[1] = 0;
        XX_IMAGE_SET_STR(img->info.version, v);
    }
    if (!o->skip_metadata) {
        xx_image_add_prop_bool(img, "GD", "true color", h.truecolor);
        xx_image_add_prop_int(img, "GD", "transparent", h.transparent);
        if (h.gd2) {
            xx_image_add_prop_uint(img, "GD", "gd2 version", h.version);
            xx_image_add_prop_uint(img, "GD", "chunk size", h.cs);
            xx_image_add_prop_uint(img, "GD", "gd2 format", h.fmt);
        }
    }
    return XX_IMAGE_OK;
}

static int gd_probe_gd(const uint8_t *d, size_t n)
{
    return (n >= 4 && memcmp(d, "gd2\0", 4) == 0) ? 0 : gd_probe(d, n);
}

static int gd_probe_gd2(const uint8_t *d, size_t n)
{
    return (n >= 4 && memcmp(d, "gd2\0", 4) == 0) ? gd_probe(d, n) : 0;
}

const xx_image_codec xx_image_codec_gd = {
    "gd",
    "libgd image",
    "gd",
    "image/x-gd",
    XX_IMAGE_CODEC_LOAD | XX_IMAGE_CODEC_INFO,
    XX_FILE_TYPE_LIBGD_GD,
    gd_probe_gd,
    gd_load,
    NULL
};

const xx_image_codec xx_image_codec_gd2 = {
    "gd2",
    "libgd gd2 image",
    "gd2",
    "image/x-gd2",
    XX_IMAGE_CODEC_LOAD | XX_IMAGE_CODEC_INFO,
    XX_FILE_TYPE_LIBGD_GD2,
    gd_probe_gd2,
    gd_load,
    NULL
};
