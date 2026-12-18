/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Palm OS bitmap (.palm, BitmapType v0..v3) codec, load only.
 *
 * Every bitmap of a bitmap family (the nextDepthOffset / nextBitmapOffset
 * chain; the 16-byte v1 "pixelSize 0xFF" separator before high-density
 * bitmaps is skipped) is one frame, in chain order.
 *  - v0..v2 header: 16 bytes (width, height, rowBytes, flags, pixelSize,
 *    version, nextDepthOffset in 4-byte words, transparentIndex,
 *    compressionType, reserved); v3: 24 bytes (..., pixelSize, version, size,
 *    pixelFormat, unused, compressionType, density, transparentValue,
 *    nextBitmapOffset in bytes).
 *  - 1/2/4/8 bpp indexed, 16 bpp direct RGB565 (big-endian; v3 pixelFormat 2
 *    little-endian).
 *  - Colour table (flag 0x4000): u16 count, entries {index, r, g, b}.  Without
 *    one: 1/2/4 bpp are gray ramps from white (0) to black (max), 8 bpp is the
 *    Palm OS system palette.
 *  - Compression (flag 0x8000; v1 is always scanline): scanline (0), RLE (1),
 *    PackBits (2, 16-bit units for 16 bpp); a u16 (v3: u32) size precedes the
 *    data in v2/v3.
 *  - Transparency (flag 0x2000): index (v2 transparentIndex, v3
 *    transparentValue) or, for 16 bpp, the colour (v2 direct info, v3 value).
 */

#include "xxfclib/formats/image/xx_image_codec.h"

#include <stdlib.h>
#include <string.h>

#define PALM_FLAG_COMPRESSED 0x8000U
#define PALM_FLAG_COLORTABLE 0x4000U
#define PALM_FLAG_TRANSPARENT 0x2000U
#define PALM_FLAG_DIRECT 0x0400U
#define PALM_MAX_BITMAPS 64

static const uint8_t palm_special[15][3] = {{17, 17, 17},    {34, 34, 34},    {68, 68, 68}, {85, 85, 85},  {119, 119, 119},
                                            {136, 136, 136}, {170, 170, 170}, {187, 187, 187}, {221, 221, 221}, {238, 238, 238},
                                            {192, 192, 192}, {128, 0, 0},     {128, 0, 128}, {0, 128, 0},   {0, 128, 128}};

/* Palm OS 8-bit system palette as 0xRRGGBBAA. */
static uint32_t palm_sys8(uint32_t i)
{
    uint32_t r, g, b;
    if (i < 216) {
        uint32_t half = i / 108, j = i % 108;
        r = 255 - 51 * (j / 18);
        b = 255 - 51 * ((j % 18) / 6 + 3 * half);
        g = 255 - 51 * (j % 6);
    } else if (i < 231) {
        r = palm_special[i - 216][0];
        g = palm_special[i - 216][1];
        b = palm_special[i - 216][2];
    } else {
        r = g = b = 0;
    }
    return (r << 24) | (g << 16) | (b << 8) | 0xFF;
}

static int palm_header_ok(const uint8_t *d, size_t n, size_t at)
{
    uint16_t w, h, rb, flags;
    uint8_t bpp, ver;
    if (!xx_image_in_range(n, at, 16)) return 0;
    w = xx_image_rd_u16be(d + at);
    h = xx_image_rd_u16be(d + at + 2);
    rb = xx_image_rd_u16be(d + at + 4);
    flags = xx_image_rd_u16be(d + at + 6);
    bpp = d[at + 8];
    ver = d[at + 9];
    if (ver > 3) return 0;
    if (bpp == 0 && ver == 0) bpp = 1;
    if (bpp == 0xFF && ver == 1) return 1; /* density separator */
    if (bpp != 1 && bpp != 2 && bpp != 4 && bpp != 8 && bpp != 16) return 0;
    if (w == 0 || h == 0 || rb == 0 || (rb & 1)) return 0;
    if ((uint32_t)rb * 8 < (uint32_t)w * bpp) return 0;
    if (ver == 0 && (bpp != 1 || (flags & 0x3FFF) != 0)) return 0;
    if (ver == 3 && d[at + 10] != 24) return 0;
    if (ver < 2 && bpp == 16) return 0;
    return 1;
}

static int palm_probe(const uint8_t *d, size_t n)
{
    uint16_t w, h, rb;
    uint8_t bpp, ver;
    size_t need;
    /* No magic: the full header must be consistent and the pixels present. */
    if (!palm_header_ok(d, n, 0) || d[8] == 0xFF) return 0;
    w = xx_image_rd_u16be(d);
    h = xx_image_rd_u16be(d + 2);
    rb = xx_image_rd_u16be(d + 4);
    bpp = d[8] ? d[8] : 1;
    ver = d[9];
    if (rb != (((uint32_t)w * bpp + 15) / 16) * 2) return 0; /* writers use the minimal word-aligned row */
    if (ver < 3 && xx_image_rd_u16be(d + 14) != 0) return 0; /* reserved */
    need = ver == 3 ? 24 : 16;
    if (xx_image_rd_u16be(d + 6) & PALM_FLAG_COMPRESSED) return need < n ? 30 : 0;
    if (!(xx_image_rd_u16be(d + 6) & PALM_FLAG_COLORTABLE) && n < need + (size_t)rb * h) return 0;
    return 30;
}

/* PackBits / RLE / scanline row decoders: fill @p row (rb bytes) from s[*in].
 * Return false when the input ends. */
static bool palm_row_rle(const uint8_t *s, size_t n, size_t *in, uint8_t *row, size_t rb)
{
    size_t j = 0;
    while (j < rb) {
        uint8_t cnt, v;
        if (*in + 2 > n) return false;
        cnt = s[*in];
        v = s[*in + 1];
        *in += 2;
        if (cnt == 0) return false; /* would not progress */
        for (unsigned k = 0; k < cnt && j < rb; ++k) row[j++] = v;
    }
    return true;
}

static bool palm_row_packbits(const uint8_t *s, size_t n, size_t *in, uint8_t *row, size_t rb, unsigned unit)
{
    size_t j = 0;
    while (j < rb) {
        int8_t c;
        if (*in >= n) return false;
        c = (int8_t)s[(*in)++];
        if (c >= 0) {
            size_t cnt = ((size_t)c + 1) * unit;
            if (cnt > n - *in) return false;
            for (size_t k = 0; k < cnt && j < rb; ++k) row[j++] = s[*in + k];
            *in += cnt;
        } else {
            size_t cnt = (size_t)(1 - (int)c);
            if (unit > n - *in) return false;
            for (size_t k = 0; k < cnt && j < rb; ++k)
                for (unsigned u = 0; u < unit && j < rb; ++u) row[j++] = s[*in + u];
            *in += unit;
        }
    }
    return true;
}

static bool palm_row_scanline(const uint8_t *s, size_t n, size_t *in, uint8_t *row, const uint8_t *prev, size_t rb)
{
    for (size_t j = 0; j < rb; j += 8) {
        uint8_t flags;
        if (*in >= n) return false;
        flags = s[(*in)++];
        for (size_t k = 0; k < 8 && j + k < rb; ++k) {
            if (flags & (0x80 >> k)) {
                if (*in >= n) return false;
                row[j + k] = s[(*in)++];
            } else {
                row[j + k] = prev[j + k];
            }
        }
    }
    return true;
}

/* Decodes the bitmap at @p at; *next receives the next bitmap's offset (0 = none). */
static xx_image_status palm_bitmap(const uint8_t *d, size_t n, size_t at, const xx_image_load_options *o, xx_image *img, size_t *next, uint64_t *used)
{
    uint16_t w, h, rb, flags;
    uint8_t bpp, ver, comp = 0xFF, pixfmt = 0;
    size_t hdr, p, data_end;
    uint32_t pal[256];
    int32_t trans_index = -1;
    int32_t trans_565 = -1;
    bool compressed;
    uint8_t *raw = NULL, *prev = NULL;
    xx_image_frame *f;
    xx_image_status st = XX_IMAGE_OK;

    *next = 0;
    w = xx_image_rd_u16be(d + at);
    h = xx_image_rd_u16be(d + at + 2);
    rb = xx_image_rd_u16be(d + at + 4);
    flags = xx_image_rd_u16be(d + at + 6);
    bpp = d[at + 8] ? d[at + 8] : 1;
    ver = d[at + 9];
    if (ver == 3) {
        uint32_t nb;
        if (!xx_image_in_range(n, at, 24)) return XX_IMAGE_ERR_CORRUPT;
        hdr = 24;
        pixfmt = d[at + 11];
        comp = d[at + 13];
        nb = xx_image_rd_u32be(d + at + 20);
        if (nb) *next = at + nb;
        if (flags & PALM_FLAG_TRANSPARENT) {
            uint32_t tv = xx_image_rd_u32be(d + at + 16);
            if (bpp == 16) trans_565 = (int32_t)(tv & 0xFFFF);
            else trans_index = (int32_t)(tv & 0xFF);
        }
    } else {
        uint16_t nd = xx_image_rd_u16be(d + at + 10);
        hdr = 16;
        if (nd) *next = at + (size_t)nd * 4;
        if (ver >= 2) {
            comp = d[at + 13];
            if ((flags & PALM_FLAG_TRANSPARENT) && bpp <= 8) trans_index = d[at + 12];
        } else {
            comp = 0; /* v1 compression is scanline */
        }
    }
    compressed = (flags & PALM_FLAG_COMPRESSED) != 0;
    if (xx_image_check_dimensions(w, h, o) != XX_IMAGE_OK || *used + (uint64_t)w * h > xx_image_codec_max_pixels(o)) return XX_IMAGE_ERR_LIMIT;

    /* palette */
    for (uint32_t i = 0; i < 256; ++i) {
        if (bpp == 8) {
            pal[i] = palm_sys8(i);
        } else if (bpp < 8) {
            uint32_t max = (1U << bpp) - 1;
            uint32_t g = i <= max ? 255 - (i * 255) / max : 0;
            pal[i] = (g << 24) | (g << 16) | (g << 8) | 0xFF;
        } else {
            pal[i] = 0xFF;
        }
    }
    p = at + hdr;
    if (flags & PALM_FLAG_COLORTABLE) {
        uint16_t cnt;
        if (!xx_image_in_range(n, p, 2)) return XX_IMAGE_ERR_CORRUPT;
        cnt = xx_image_rd_u16be(d + p);
        p += 2;
        if (cnt > 256 || !xx_image_in_range(n, p, (size_t)cnt * 4)) return XX_IMAGE_ERR_CORRUPT;
        for (uint32_t i = 0; i < cnt; ++i) {
            const uint8_t *e = d + p + i * 4;
            /* entry index field is informational; the position is the index */
            pal[i] = ((uint32_t)e[1] << 24) | ((uint32_t)e[2] << 16) | ((uint32_t)e[3] << 8) | 0xFF;
        }
        p += (size_t)cnt * 4;
        if (bpp <= 8) {
            img->palette_count = cnt;
            memcpy(img->palette, pal, sizeof(uint32_t) * cnt);
        }
    }
    if (bpp == 16 && ver == 2 && (flags & PALM_FLAG_DIRECT)) {
        /* BitmapDirectInfoType: redBits, greenBits, blueBits, reserved, transparent {index, r, g, b} */
        if (!xx_image_in_range(n, p, 8)) return XX_IMAGE_ERR_CORRUPT;
        if (flags & PALM_FLAG_TRANSPARENT) {
            uint32_t r = d[p + 5], g = d[p + 6], b = d[p + 7];
            trans_565 = (int32_t)(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
        }
        p += 8;
    }

    data_end = n;
    if (compressed && ver >= 2) {
        size_t csize;
        if (ver == 3) {
            if (!xx_image_in_range(n, p, 4)) return XX_IMAGE_ERR_CORRUPT;
            csize = xx_image_rd_u32be(d + p);
            p += 4;
        } else {
            if (!xx_image_in_range(n, p, 2)) return XX_IMAGE_ERR_CORRUPT;
            csize = xx_image_rd_u16be(d + p); /* an upper bound: some writers count the size word itself */
            p += 2;
        }
        if (csize <= n - p) data_end = p + csize;
    } else if (compressed && ver == 1) {
        /* v1 has a u16 size too */
        if (!xx_image_in_range(n, p, 2)) return XX_IMAGE_ERR_CORRUPT;
        {
            size_t csize = xx_image_rd_u16be(d + p);
            p += 2;
            if (csize <= n - p) data_end = p + csize;
        }
    }

    raw = (uint8_t *)malloc((size_t)rb);
    prev = (uint8_t *)calloc((size_t)rb, 1);
    if (!raw || !prev) {
        free(raw);
        free(prev);
        return XX_IMAGE_ERR_MEMORY;
    }
    f = xx_image_add_frame(img, w, h);
    if (!f) {
        free(raw);
        free(prev);
        return XX_IMAGE_ERR_MEMORY;
    }
    *used += (uint64_t)w * h;
    for (uint32_t y = 0; y < h; ++y) {
        uint8_t *dst = f->rgba + (size_t)y * w * 4;
        bool ok;
        if (!compressed || comp == 0xFF) {
            ok = xx_image_in_range(data_end, p, rb);
            if (ok) {
                memcpy(raw, d + p, rb);
                p += rb;
            }
        } else if (comp == 0) {
            ok = palm_row_scanline(d, data_end, &p, raw, prev, rb);
        } else if (comp == 1) {
            ok = palm_row_rle(d, data_end, &p, raw, rb);
        } else if (comp == 2) {
            ok = palm_row_packbits(d, data_end, &p, raw, rb, bpp == 16 ? 2 : 1);
        } else {
            st = XX_IMAGE_ERR_UNSUPPORTED;
            break;
        }
        if (!ok) {
            st = XX_IMAGE_ERR_CORRUPT; /* rows decoded so far stay */
            break;
        }
        for (uint32_t x = 0; x < w; ++x) {
            uint8_t *px = dst + (size_t)x * 4;
            if (bpp == 16) {
                uint32_t v = pixfmt == 2 ? xx_image_rd_u16le(raw + x * 2) : xx_image_rd_u16be(raw + x * 2);
                uint32_t r = v >> 11, g = (v >> 5) & 63, b = v & 31;
                px[0] = (uint8_t)((r << 3) | (r >> 2));
                px[1] = (uint8_t)((g << 2) | (g >> 4));
                px[2] = (uint8_t)((b << 3) | (b >> 2));
                px[3] = (trans_565 >= 0 && (int32_t)v == trans_565) ? 0 : 255;
            } else {
                size_t bit = (size_t)x * bpp;
                uint32_t v = ((uint32_t)raw[bit / 8] >> (8 - bpp - bit % 8)) & ((1U << bpp) - 1);
                xx_image_put_rgba(px, pal[v]);
                if (trans_index >= 0 && (int32_t)v == trans_index) px[3] = 0;
            }
        }
        memcpy(prev, raw, rb);
    }
    free(raw);
    free(prev);
    img->info.bits_per_pixel = bpp;
    if (trans_index >= 0 || trans_565 >= 0) img->info.has_alpha = true;
    if (compressed) img->info.is_compressed = true;
    if (!img->info.compression[0] || img->frame_count == 1) {
        XX_IMAGE_SET_STR(img->info.compression, !compressed ? "none" : comp == 0 ? "scanline" : comp == 1 ? "rle" : comp == 2 ? "packbits" : "unknown");
    }
    return st;
}

static xx_image_status palm_load(const uint8_t *d, size_t n, const xx_image_load_options *o, xx_image *img)
{
    size_t at = 0;
    uint64_t used = 0;
    xx_image_status st = XX_IMAGE_OK, first = XX_IMAGE_OK;
    unsigned count = 0;
    if (!palm_header_ok(d, n, 0) || d[8] == 0xFF) return XX_IMAGE_ERR_FORMAT;
    while (count < PALM_MAX_BITMAPS) {
        size_t next = 0;
        if (!palm_header_ok(d, n, at)) break;
        if (d[at + 8] == 0xFF) {
            at += 16; /* separator before the high-density family */
            ++count;
            continue;
        }
        st = palm_bitmap(d, n, at, o, img, &next, &used);
        if (count == 0) first = st;
        if (st == XX_IMAGE_ERR_MEMORY || st == XX_IMAGE_ERR_LIMIT) return st;
        ++count;
        if (o->first_frame_only || next == 0 || next <= at || next >= n) break;
        at = next;
    }
    if (img->frame_count == 0) return first != XX_IMAGE_OK ? first : XX_IMAGE_ERR_CORRUPT;
    img->info.color_model = img->info.bits_per_pixel == 16 ? XX_IMAGE_COLOR_RGB : XX_IMAGE_COLOR_INDEXED;
    img->info.frame_count = (uint32_t)img->frame_count;
    img->info.version[0] = (char)('0' + d[9]);
    img->info.version[1] = 0;
    if (!o->skip_metadata) {
        xx_image_add_prop_uint(img, "Palm", "version", d[9]);
        xx_image_add_prop_uint(img, "Palm", "bitmaps", img->frame_count);
        xx_image_add_prop_uint(img, "Palm", "flags", xx_image_rd_u16be(d + 6));
    }
    return XX_IMAGE_OK;
}

const xx_image_codec xx_image_codec_palm = {"palm", "Palm OS Bitmap", "palm;pdb_bitmap", "image/palm",
                                            XX_IMAGE_CODEC_LOAD | XX_IMAGE_CODEC_MULTIFRAME | XX_IMAGE_CODEC_INFO,
                                            XX_FILE_TYPE_PALM_BITMAP, palm_probe, palm_load, NULL};
