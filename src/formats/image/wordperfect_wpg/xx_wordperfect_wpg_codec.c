/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * WordPerfect Graphics (.wpg) codec, load only: the embedded bitmaps of
 * WPG version 1 files.  Each bitmap record is a frame:
 *  - 0x0B bitmap type 1: width, height, depth, hres, vres, RLE data;
 *  - 0x14 bitmap type 2: rotation word (0x8000 mirror horizontally,
 *    0x2000 mirror vertically; other angles are reported, not applied),
 *    four corner words, then as type 1;
 *  - 0x0E colour map record (start index, end index, RGB triplets) sets the
 *    palette; without one 1 bpp is black/white and 2/4/8 bpp use the
 *    16-colour EGA palette followed by a 16-step gray ramp (the start of
 *    ImageMagick's default WPG palette), black beyond.
 * Depth 1, 2, 4, 8 (indexed) and 24 (RGB).  RLE: a byte b with bit 7 set
 * repeats the next byte b & 127 times (count 0: the next byte n repeats 0xFF
 * n times); else b copies b bytes (b = 0: the next byte n repeats the previous
 * row n times).  Rows are byte aligned, top row first.
 * Vector records are skipped; a file with no bitmap reports
 * XX_IMAGE_ERR_UNSUPPORTED.  WPG version 2 files are not decoded.
 */

#include "xxfclib/formats/image/xx_image_codec.h"

#include <stdlib.h>
#include <string.h>

#define WPG_MAX_RECORDS 100000U

static const uint8_t wpg_ega[16][3] = {{0, 0, 0},    {0, 0, 168},   {0, 168, 0},   {0, 168, 168},  {168, 0, 0},   {168, 0, 168},
                                       {168, 84, 0}, {168, 168, 168}, {84, 84, 84}, {84, 84, 252}, {84, 252, 84}, {84, 252, 252},
                                       {252, 84, 84}, {252, 84, 252}, {252, 252, 84}, {252, 252, 252}};
static const uint8_t wpg_gray[16] = {0, 20, 32, 44, 56, 68, 80, 96, 112, 128, 144, 160, 180, 200, 224, 252};

static int wpg_probe(const uint8_t *d, size_t n)
{
    if (n < 16 || memcmp(d, "\xffWPC", 4) != 0) return 0;
    if (d[8] != 1 || d[9] != 0x16) return 0;
    if (d[10] != 1 && d[10] != 2) return 0;
    return 100;
}

static bool wpg_length(const uint8_t *d, size_t n, size_t *p, uint32_t *len)
{
    uint32_t u;
    if (*p >= n) return false;
    u = d[(*p)++];
    if (u == 0xFF) {
        if (*p + 2 > n) return false;
        u = xx_image_rd_u16le(d + *p);
        *p += 2;
        if (u & 0x8000) {
            uint32_t hi = u & 0x7FFF;
            if (*p + 2 > n) return false;
            u = (hi << 16) | xx_image_rd_u16le(d + *p);
            *p += 2;
        }
    }
    *len = u;
    return true;
}

/* RLE-decodes into out (total bytes, stride per row); returns bytes produced. */
static size_t wpg_unrle(const uint8_t *s, size_t n, uint8_t *out, size_t total, size_t stride)
{
    size_t p = 0, x = 0;
    while (p < n && x < total) {
        uint8_t c = s[p++];
        uint32_t run = c & 0x7F;
        if (c & 0x80) {
            uint8_t v;
            if (p >= n) break;
            v = s[p++];
            if (run == 0) {
                run = v;
                v = 0xFF;
            }
            if (run > total - x) run = (uint32_t)(total - x);
            memset(out + x, v, run);
            x += run;
        } else if (run) {
            if (run > n - p) run = (uint32_t)(n - p);
            if (run > total - x) run = (uint32_t)(total - x);
            memcpy(out + x, s + p, run);
            p += run;
            x += run;
        } else {
            uint32_t rows;
            if (p >= n) break;
            rows = s[p++];
            /* repeat the previous complete row; only meaningful on a row boundary */
            if (x < stride || x % stride) break;
            for (uint32_t k = 0; k < rows && x + stride <= total; ++k) {
                memcpy(out + x, out + x - stride, stride);
                x += stride;
            }
        }
    }
    return x;
}

static xx_image_status wpg_bitmap(const uint8_t *b, size_t len, bool type2, const uint32_t *pal, bool have_pal, const xx_image_load_options *o, xx_image *img, uint64_t *used)
{
    size_t hdr = type2 ? 20 : 10, stride, total, got;
    uint32_t w, h, depth, rot = 0;
    uint8_t *raw;
    xx_image_frame *f;
    if (len < hdr) return XX_IMAGE_ERR_CORRUPT;
    if (type2) {
        rot = xx_image_rd_u16le(b);
        b += 10;
    }
    w = xx_image_rd_u16le(b);
    h = xx_image_rd_u16le(b + 2);
    depth = xx_image_rd_u16le(b + 4);
    if (depth != 1 && depth != 2 && depth != 4 && depth != 8 && depth != 24) return XX_IMAGE_ERR_UNSUPPORTED;
    if (xx_image_check_dimensions(w, h, o) != XX_IMAGE_OK || *used + (uint64_t)w * h > xx_image_codec_max_pixels(o)) return XX_IMAGE_ERR_LIMIT;
    stride = ((size_t)w * depth + 7) / 8;
    total = stride * h;
    raw = (uint8_t *)calloc(total ? total : 1, 1);
    if (!raw) return XX_IMAGE_ERR_MEMORY;
    got = wpg_unrle(b + 10, len - hdr, raw, total, stride);
    f = xx_image_add_frame(img, w, h);
    if (!f) {
        free(raw);
        return XX_IMAGE_ERR_MEMORY;
    }
    *used += (uint64_t)w * h;
    for (uint32_t y = 0; y < h; ++y) {
        uint32_t ty = (rot & 0x2000) ? h - 1 - y : y;
        const uint8_t *row = raw + (size_t)y * stride;
        for (uint32_t x = 0; x < w; ++x) {
            uint32_t tx = (rot & 0x8000) ? w - 1 - x : x;
            uint8_t *p = f->rgba + ((size_t)ty * w + tx) * 4;
            if (depth == 24) {
                p[0] = row[x * 3];
                p[1] = row[x * 3 + 1];
                p[2] = row[x * 3 + 2];
                p[3] = 255;
            } else {
                size_t bit = (size_t)x * depth;
                uint32_t v = ((uint32_t)row[bit / 8] >> (8 - depth - bit % 8)) & ((1U << depth) - 1);
                xx_image_put_rgba(p, depth == 1 && !have_pal ? (v ? 0xFFFFFFFFU : 0x000000FFU) : pal[v]);
            }
        }
    }
    free(raw);
    if (img->frame_count == 1) {
        img->info.bits_per_pixel = depth;
        img->info.color_model = depth == 24 ? XX_IMAGE_COLOR_RGB : depth == 1 ? XX_IMAGE_COLOR_BILEVEL : XX_IMAGE_COLOR_INDEXED;
        if (!o->skip_metadata && type2 && (rot & 0x0FFF)) xx_image_add_prop_uint(img, "WPG", "rotation (not applied)", rot & 0x0FFF);
    }
    return got < total ? XX_IMAGE_ERR_CORRUPT : XX_IMAGE_OK;
}

static xx_image_status wpg_load(const uint8_t *d, size_t n, const xx_image_load_options *o, xx_image *img)
{
    uint32_t pal[256], records = 0, vector = 0, bitmaps = 0;
    bool have_pal = false;
    size_t p;
    uint64_t used = 0;
    xx_image_status last = XX_IMAGE_OK;
    if (!wpg_probe(d, n)) return XX_IMAGE_ERR_FORMAT;
    if (d[10] != 1) return XX_IMAGE_ERR_UNSUPPORTED; /* WPG2 */
    for (uint32_t i = 0; i < 256; ++i) {
        if (i < 16) pal[i] = ((uint32_t)wpg_ega[i][0] << 24) | ((uint32_t)wpg_ega[i][1] << 16) | ((uint32_t)wpg_ega[i][2] << 8) | 0xFF;
        else if (i < 32) pal[i] = (uint32_t)wpg_gray[i - 16] * 0x01010100U | 0xFF;
        else pal[i] = 0xFF;
    }
    p = xx_image_rd_u32le(d + 4);
    if (p < 16) p = 16;
    while (p < n && records < WPG_MAX_RECORDS) {
        uint8_t type = d[p++];
        uint32_t len;
        const uint8_t *body;
        ++records;
        if (!wpg_length(d, n, &p, &len)) break;
        if (len > n - p) len = (uint32_t)(n - p); /* truncated: use what is there */
        body = d + p;
        p += len;
        if (type == 0x10) break; /* end of WPG data */
        if (type == 0x0E) {
            uint32_t start, end;
            if (len < 4) continue;
            start = xx_image_rd_u16le(body);
            end = xx_image_rd_u16le(body + 2);
            if (end > 256) end = 256;
            for (uint32_t k = start; k < end && 4 + (size_t)(k - start) * 3 + 3 <= len; ++k) {
                const uint8_t *e = body + 4 + (size_t)(k - start) * 3;
                pal[k] = ((uint32_t)e[0] << 24) | ((uint32_t)e[1] << 16) | ((uint32_t)e[2] << 8) | 0xFF;
            }
            have_pal = true;
        } else if (type == 0x0B || type == 0x14) {
            xx_image_status st;
            ++bitmaps;
            st = wpg_bitmap(body, len, type == 0x14, pal, have_pal, o, img, &used);
            if (st == XX_IMAGE_ERR_MEMORY) return st;
            if (st != XX_IMAGE_OK) last = st;
            if (o->first_frame_only && img->frame_count) break;
        } else if (type != 0x0F) {
            ++vector;
        }
    }
    if (img->frame_count == 0) return bitmaps ? (last != XX_IMAGE_OK ? last : XX_IMAGE_ERR_CORRUPT) : XX_IMAGE_ERR_UNSUPPORTED;
    if (have_pal) {
        memcpy(img->palette, pal, sizeof(pal));
        img->palette_count = 256;
    }
    img->info.channels = 4;
    img->info.frame_count = (uint32_t)img->frame_count;
    img->info.is_compressed = true;
    XX_IMAGE_SET_STR(img->info.compression, "WPG RLE");
    XX_IMAGE_SET_STR(img->info.version, "1");
    if (!o->skip_metadata) {
        xx_image_add_prop_uint(img, "WPG", "bitmaps", bitmaps);
        xx_image_add_prop_uint(img, "WPG", "other records (not rendered)", vector);
    }
    return XX_IMAGE_OK;
}

const xx_image_codec xx_image_codec_wpg = {"wpg", "WordPerfect Graphics (bitmaps)", "wpg", "image/x-wpg",
                                           XX_IMAGE_CODEC_LOAD | XX_IMAGE_CODEC_MULTIFRAME | XX_IMAGE_CODEC_INFO,
                                           XX_FILE_TYPE_WORDPERFECT_WPG, wpg_probe, wpg_load, NULL};
