/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * Khoros VIFF 1.0, implicit locations and unencoded planar samples.
 * The descriptor grammar is shared with the existing xx_khoros_viff.c
 * reader. Signed/float scientific samples are displayed by a global linear
 * minimum/maximum stretch; bytes and byte colour maps are copied exactly.
 */
#include "xxfclib/formats/image/xx_image_codec.h"
#include <math.h>
#include <string.h>

static uint32_t viff_u32(const uint8_t *p, bool le)
{
    return le ? xx_image_rd_u32le(p) : xx_image_rd_u32be(p);
}

static int viff_probe(const uint8_t *d, size_t n)
{
    bool le;
    if (n < 1024 || d[0] != 0xab || d[1] != 1 || d[2] != 1 || d[3] != 3 ||
        (d[4] != 2 && d[4] != 4 && d[4] != 8)) return 0;
    le = d[4] != 2;
    return viff_u32(d + 520, le) && viff_u32(d + 524, le) &&
        viff_u32(d + 548, le) == 1 && viff_u32(d + 556, le) &&
        viff_u32(d + 560, le) ? 100 : 0;
}

static double viff_sample(const uint8_t *p, unsigned type, bool le)
{
    uint32_t u;
    if (type == 1) return *p;
    if (type == 2) return (int16_t)(le ? xx_image_rd_u16le(p) : xx_image_rd_u16be(p));
    u = viff_u32(p, le);
    if (type == 4) return (int32_t)u;
    if (type == 5) { float v; memcpy(&v, &u, 4); return v; }
    else {
        uint64_t bits = le ? (uint64_t)viff_u32(p + 4, true) << 32 | u : (uint64_t)u << 32 | viff_u32(p + 4, false);
        double v; memcpy(&v, &bits, 8); return v;
    }
}

static xx_image_status viff_load(const uint8_t *d, size_t n, const xx_image_load_options *o, xx_image *img)
{
    uint32_t w, h, bands, type, bytes, map, rows, cols, count;
    size_t pos = 1024, map_at = 0, np, framebytes;
    bool le;
    xx_image_status st;
    if (!viff_probe(d, n)) return XX_IMAGE_ERR_FORMAT;
    le = d[4] != 2;
    w = viff_u32(d + 520, le); h = viff_u32(d + 524, le);
    count = viff_u32(d + 556, le); bands = viff_u32(d + 560, le); type = viff_u32(d + 564, le);
    map = viff_u32(d + 572, le); rows = viff_u32(d + 580, le); cols = viff_u32(d + 584, le);
    bytes = type == 1 ? 1 : type == 2 ? 2 : type == 4 || type == 5 ? 4 : type == 9 ? 8 : 0;
    if (!bytes || (bands != 1 && bands != 3 && bands != 4) || viff_u32(d + 528, le) ||
        viff_u32(d + 552, le) || viff_u32(d + 568, le) || (d[4] == 4 && (type == 5 || type == 9))) return XX_IMAGE_ERR_UNSUPPORTED;
    st = xx_image_check_dimensions(w, h, o);
    if (st != XX_IMAGE_OK) return st;
    np = (size_t)w * h;
    if (np > (1U << 28) || count > 1024 || (uint64_t)np * count > (1U << 28) ||
        (uint64_t)np * count > xx_image_codec_max_pixels(o)) return XX_IMAGE_ERR_LIMIT;
    if ((uint64_t)np * bands * bytes > SIZE_MAX) return XX_IMAGE_ERR_LIMIT;
    framebytes = np * bands * bytes;
    if (map) {
        if (map != 1 || bands != 1 || type != 1 || viff_u32(d + 576, le) != 1 ||
            !rows || rows > 4 || !cols || cols > 256 || viff_u32(d + 588, le) ||
            viff_u32(d + 592, le) != 1 || viff_u32(d + 596, le)) return XX_IMAGE_ERR_UNSUPPORTED;
        if (!xx_image_in_range(n, pos, (size_t)rows * cols)) return XX_IMAGE_ERR_CORRUPT;
        map_at = pos; pos += (size_t)rows * cols;
    } else if (viff_u32(d + 576, le) || rows || cols || viff_u32(d + 588, le) || viff_u32(d + 596, le)) return XX_IMAGE_ERR_UNSUPPORTED;
    if ((uint64_t)framebytes * count > n - pos) return XX_IMAGE_ERR_CORRUPT;
    img->info.frame_count = count;
    for (uint32_t k = 0; k < count && (!o->first_frame_only || k == 0); ++k) {
        const uint8_t *src = d + pos + (size_t)k * framebytes;
        double lo = 0, hi = 255;
        xx_image_frame *f;
        if (type != 1) {
            lo = hi = viff_sample(src, type, le);
            for (size_t i = 0; i < np * bands; ++i) {
                double v = viff_sample(src + i * bytes, type, le);
                if (!isfinite(v)) return XX_IMAGE_ERR_CORRUPT;
                if (v < lo) lo = v;
                if (v > hi) hi = v;
            }
        }
        f = xx_image_add_frame(img, w, h);
        if (!f) return XX_IMAGE_ERR_MEMORY;
        for (size_t i = 0; i < np; ++i) {
            uint8_t *p = f->rgba + i * 4;
            if (map) {
                unsigned index = src[i];
                if (index >= cols) return XX_IMAGE_ERR_CORRUPT;
                if (rows <= 2) p[0] = p[1] = p[2] = d[map_at + index];
                else for (unsigned c = 0; c < 3; ++c) p[c] = d[map_at + (size_t)c * cols + index];
                p[3] = rows == 2 || rows == 4 ? d[map_at + (size_t)(rows - 1) * cols + index] : 255;
            } else {
                for (unsigned c = 0; c < bands; ++c) {
                    double v = viff_sample(src + ((size_t)c * np + i) * bytes, type, le);
                    if (type != 1) {
                        /* Division first avoids overflow for very large finite ranges. */
                        double range = hi - lo;
                        v = hi == lo ? 0 : isfinite(range) ? ((v - lo) / range) * 255 :
                            ((v * 0.5 - lo * 0.5) / (hi * 0.5 - lo * 0.5)) * 255;
                    }
                    p[c] = (uint8_t)(v <= 0 ? 0 : v >= 255 ? 255 : v + 0.5);
                }
                if (bands == 1) p[1] = p[2] = p[0];
                if (bands != 4) p[3] = 255;
            }
        }
    }
    img->info.color_model = map ? XX_IMAGE_COLOR_INDEXED : bands == 1 ? XX_IMAGE_COLOR_GRAY : XX_IMAGE_COLOR_RGB;
    img->info.channels = map ? rows : bands;
    img->info.bits_per_sample = bytes * 8; img->info.bits_per_pixel = bands * bytes * 8;
    img->info.has_alpha = map ? rows == 2 || rows == 4 : bands == 4;
    img->info.palette_entries = map ? cols : 0;
    XX_IMAGE_SET_STR(img->info.compression, "none");
    if (!o->skip_metadata && type != 1) xx_image_add_prop_text(img, "VIFF", "display", "global minimum/maximum stretch to RGBA8");
    return XX_IMAGE_OK;
}

const xx_image_codec xx_image_codec_khoros_viff = {"khoros_viff", "Khoros VIFF", "viff;xv", "image/x-viff",
    XX_IMAGE_CODEC_LOAD | XX_IMAGE_CODEC_ALPHA | XX_IMAGE_CODEC_MULTIFRAME | XX_IMAGE_CODEC_INFO,
    XX_FILE_TYPE_KHOROS_VIFF, viff_probe, viff_load, NULL};
