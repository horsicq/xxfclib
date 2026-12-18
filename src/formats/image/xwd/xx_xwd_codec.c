/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * X11 XWD version 7: ZPixmap, XYBitmap and XYPixmap.
 */
#include "xxfclib/formats/image/xx_image_codec.h"
#include <stdlib.h>
#include <string.h>

typedef struct xwd_color { uint32_t pixel, rgba; } xwd_color;
static uint32_t xwd_u32(const uint8_t *p, bool le)
{
    return le ? xx_image_rd_u32le(p) : xx_image_rd_u32be(p);
}
static unsigned xwd_u16(const uint8_t *p, bool le)
{
    return le ? xx_image_rd_u16le(p) : xx_image_rd_u16be(p);
}
static int xwd_probe(const uint8_t *d, size_t n)
{
    bool le;
    uint32_t hs, format, depth, bpp;
    if (n < 100 || (xx_image_rd_u32be(d + 4) != 7 && xx_image_rd_u32le(d + 4) != 7)) return 0;
    le = d[4] == 7;
    hs = xwd_u32(d, le); format = xwd_u32(d + 8, le);
    depth = xwd_u32(d + 12, le); bpp = xwd_u32(d + 44, le);
    return hs >= 100 && hs <= n && format <= 2 && depth >= 1 && depth <= 32 &&
        xwd_u32(d + 16, le) && xwd_u32(d + 20, le) && xwd_u32(d + 28, le) <= 1 &&
        xwd_u32(d + 36, le) <= 1 && xwd_u32(d + 52, le) <= 5 &&
        (bpp == 1 || bpp == 4 || bpp == 8 || bpp == 16 || bpp == 24 || bpp == 32) ? 90 : 0;
}
static int xwd_compare(const void *a, const void *b)
{
    uint32_t x = ((const xwd_color *)a)->pixel, y = ((const xwd_color *)b)->pixel;
    return x < y ? -1 : x > y;
}
static uint32_t xwd_compact(uint32_t value, uint32_t mask)
{
    uint32_t out = 0, bit = 1;
    while (mask) {
        uint32_t low = mask & (0U - mask);
        if (value & low) out |= bit;
        mask &= mask - 1;
        if (mask) bit <<= 1;
    }
    return out;
}
static unsigned xwd_scale(uint32_t value, uint32_t mask)
{
    uint32_t max = xwd_compact(mask, mask);
    return max ? (unsigned)(((uint64_t)xwd_compact(value, mask) * 255 + max / 2) / max) : 0;
}
static unsigned xwd_bit(const uint8_t *p, size_t bit, unsigned unit, unsigned byteorder, unsigned bitorder)
{
    size_t byte = (bit / unit) * (unit / 8);
    unsigned within = (unsigned)(bit % unit), b = within / 8;
    if (byteorder != bitorder) b = unit / 8 - 1 - b;
    return (p[byte + b] >> (bitorder ? 7 - within % 8 : within % 8)) & 1;
}
static xx_image_status xwd_load(const uint8_t *d, size_t n, const xx_image_load_options *o, xx_image *img)
{
    bool le;
    uint32_t hs, format, depth, w, h, xoff, byteorder, bitorder, unit, bpp, stride, visual, nc, masks[3];
    uint64_t start, bytes, minimum;
    xwd_color *colors = NULL;
    uint8_t *direct = NULL, *direct_valid = NULL;
    uint32_t direct_size[3] = {0, 0, 0};
    size_t direct_offset[3] = {0, 0, 0};
    const uint8_t *raster;
    xx_image_frame *f;
    xx_image_status st;
    if (!xwd_probe(d, n)) return XX_IMAGE_ERR_FORMAT;
    le = d[4] == 7;
    hs = xwd_u32(d, le); format = xwd_u32(d + 8, le); depth = xwd_u32(d + 12, le);
    w = xwd_u32(d + 16, le); h = xwd_u32(d + 20, le); xoff = xwd_u32(d + 24, le);
    byteorder = xwd_u32(d + 28, le); unit = xwd_u32(d + 32, le); bitorder = xwd_u32(d + 36, le);
    bpp = xwd_u32(d + 44, le); stride = xwd_u32(d + 48, le); visual = xwd_u32(d + 52, le);
    nc = xwd_u32(d + 76, le);
    st = xx_image_check_dimensions(w, h, o);
    if (st != XX_IMAGE_OK) return st;
    if ((uint64_t)w * h > UINT64_C(268435456)) return XX_IMAGE_ERR_LIMIT;
    if (nc > 1048576) return XX_IMAGE_ERR_LIMIT;
    if ((unit != 8 && unit != 16 && unit != 32) || (format == 2 && depth > bpp) ||
        (format < 2 && bpp != 1) || (format == 0 && depth != 1)) return XX_IMAGE_ERR_CORRUPT;
    if (format < 2 || bpp == 1) {
        minimum = byteorder == bitorder ? ((uint64_t)w + xoff + 7) / 8 :
            (((uint64_t)w + xoff + unit - 1) / unit) * (unit / 8);
    } else minimum = (((uint64_t)w + xoff) * bpp + 7) / 8;
    bytes = (uint64_t)stride * h;
    if (format == 1 && bytes > SIZE_MAX / depth) return XX_IMAGE_ERR_CORRUPT;
    if (format == 1) bytes *= depth;
    start = (uint64_t)hs + (uint64_t)nc * 12;
    if (minimum > stride || bytes > SIZE_MAX || start > SIZE_MAX ||
        !xx_image_in_range(n, (size_t)start, (size_t)bytes)) return XX_IMAGE_ERR_CORRUPT;
    raster = d + (size_t)start;
    for (unsigned c = 0; c < 3; ++c) masks[c] = xwd_u32(d + 56 + 4 * c, le);
    if (visual >= 4) {
        uint32_t all = masks[0] | masks[1] | masks[2];
        unsigned maskbits = format == 2 ? bpp : depth;
        if (!masks[0] || !masks[1] || !masks[2] || (masks[0] & masks[1]) || (masks[0] & masks[2]) ||
            (masks[1] & masks[2]) || (maskbits < 32 && (all >> maskbits))) return XX_IMAGE_ERR_CORRUPT;
    }
    if (visual == 5) {
        size_t total = 0;
        if (!nc) return XX_IMAGE_ERR_CORRUPT;
        for (unsigned c = 0; c < 3; ++c) {
            uint32_t max = xwd_compact(masks[c], masks[c]);
            if (max > 65535) return XX_IMAGE_ERR_UNSUPPORTED;
            direct_size[c] = max + 1; direct_offset[c] = total; total += max + 1;
        }
        direct = (uint8_t *)calloc(total, 2);
        if (!direct) return XX_IMAGE_ERR_MEMORY;
        direct_valid = direct + total;
    } else if (visual < 4 && nc) {
        colors = (xwd_color *)malloc((size_t)nc * sizeof(*colors));
        if (!colors) return XX_IMAGE_ERR_MEMORY;
    } else if (visual == 2 || visual == 3) return XX_IMAGE_ERR_CORRUPT;
    for (uint32_t k = 0; k < nc; ++k) {
        const uint8_t *p = d + hs + (size_t)k * 12;
        uint32_t pixel = xwd_u32(p, le);
        unsigned rgb[3];
        for (unsigned c = 0; c < 3; ++c) rgb[c] = xwd_u16(p + 4 + 2 * c, le) >> 8;
        if (colors) {
            colors[k].pixel = pixel;
            colors[k].rgba = (rgb[0] << 24) | (rgb[1] << 16) | (rgb[2] << 8) | 255;
        }
        if (direct) {
            for (unsigned c = 0; c < 3; ++c) {
                if (p[10] & (1U << c)) {
                    size_t at = direct_offset[c] + xwd_compact(pixel, masks[c]);
                    direct[at] = (uint8_t)rgb[c]; direct_valid[at] = 1;
                }
            }
        }
    }
    if (colors) qsort(colors, nc, sizeof(*colors), xwd_compare);
    f = xx_image_add_frame(img, w, h);
    if (!f) { free(colors); free(direct); return XX_IMAGE_ERR_MEMORY; }
    for (uint32_t y = 0; y < h; ++y) {
        const uint8_t *row = raster + (size_t)y * stride;
        for (uint32_t x = 0; x < w; ++x) {
            uint32_t pixel = 0;
            size_t sx = (size_t)x + xoff;
            uint8_t *p = f->rgba + ((size_t)y * w + x) * 4;
            if (format < 2) {
                unsigned planes = format == 1 ? depth : 1;
                for (unsigned c = 0; c < planes; ++c)
                    pixel = (pixel << 1) | xwd_bit(row + (size_t)c * stride * h, sx, unit, byteorder, bitorder);
            } else if (bpp == 1) pixel = xwd_bit(row, sx, unit, byteorder, bitorder);
            else if (bpp == 4) pixel = (row[sx / 2] >> ((sx & 1) == byteorder ? 0 : 4)) & 15;
            else {
                const uint8_t *q = row + sx * (bpp / 8);
                for (unsigned c = 0; c < bpp / 8; ++c) pixel |= (uint32_t)q[c] << (8 * (byteorder ? bpp / 8 - 1 - c : c));
            }
            p[3] = 255;
            if (visual >= 4) {
                for (unsigned c = 0; c < 3; ++c) {
                    if (direct) {
                        size_t at = direct_offset[c] + xwd_compact(pixel, masks[c]);
                        if (!direct_valid[at]) { free(colors); free(direct); return XX_IMAGE_ERR_CORRUPT; }
                        p[c] = direct[at];
                    } else p[c] = (uint8_t)xwd_scale(pixel, masks[c]);
                }
            } else if (colors) {
                xwd_color key, *found;
                key.pixel = pixel; key.rgba = 0;
                found = (xwd_color *)bsearch(&key, colors, nc, sizeof(*colors), xwd_compare);
                if (!found) { free(colors); free(direct); return XX_IMAGE_ERR_CORRUPT; }
                xx_image_put_rgba(p, found->rgba);
            } else {
                uint32_t max = depth == 32 ? UINT32_MAX : (1U << depth) - 1;
                p[0] = p[1] = p[2] = (uint8_t)(((uint64_t)(pixel & max) * 255 + max / 2) / max);
                /* The uncolormapped monochrome convention is zero = white. */
                if (depth == 1) p[0] = p[1] = p[2] = (uint8_t)(255 - p[0]);
            }
        }
    }
    if (colors && nc <= 256) {
        img->palette_count = nc;
        for (uint32_t k = 0; k < nc; ++k) img->palette[k] = colors[k].rgba;
    }
    free(colors); free(direct);
    img->info.channels = visual >= 4 ? 3 : 1;
    img->info.bits_per_pixel = bpp; img->info.palette_entries = nc;
    img->info.color_model = visual >= 4 ? XX_IMAGE_COLOR_RGB : nc ? XX_IMAGE_COLOR_INDEXED : XX_IMAGE_COLOR_GRAY;
    XX_IMAGE_SET_STR(img->info.compression, "none");
    if (!o->skip_metadata) {
        xx_image_add_prop_uint(img, "XWD", "pixmap-format", format);
        xx_image_add_prop_uint(img, "XWD", "visual-class", visual);
        if (hs > 100) xx_image_add_prop_textn(img, "XWD", "window-name", (const char *)d + 100, hs - 100);
    }
    return XX_IMAGE_OK;
}

const xx_image_codec xx_image_codec_xwd = {"xwd", "X Window Dump", "xwd", "image/x-xwindowdump",
    XX_IMAGE_CODEC_LOAD | XX_IMAGE_CODEC_INDEXED | XX_IMAGE_CODEC_INFO, XX_FILE_TYPE_XWD, xwd_probe, xwd_load, NULL};
