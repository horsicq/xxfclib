/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Sega Dreamcast / Naomi PVR texture (PowerVR2, "PVRT").
 *
 * Optional "GBIX" chunk (size, global index), then "PVRT": data size, pixel
 * format (0 ARGB1555, 1 RGB565, 2 ARGB4444, 3 YUV422, 4 bump, 5 4-bit and
 * 6 8-bit palette index), data format, two reserved bytes, width, height
 * (all little-endian) and the pixel data.
 *
 * Data formats loaded: square twiddled (1), with mipmaps (2, 0x12), VQ (3),
 * VQ with mipmaps (4), 4-bit and 8-bit palette indices (5 .. 8), rectangle
 * (9), twiddled rectangle (0x0D), small VQ (0x10) and small VQ with mipmaps
 * (0x11).  Twiddled data is in Morton order with the y bit below the x bit;
 * a twiddled rectangle is a row or column of twiddled squares.  A VQ texture
 * has a code book of 2x2 pixel entries and one index per 2x2 block.  With
 * mipmaps the levels are stored from 1x1 upwards; only the largest is loaded.
 * Five and six-bit channels are widened by bit replication.
 *
 * Palette-index textures keep their palette in another file (.pvp): the
 * indices are shown as grey levels.  Not supported: YUV422 and bump-map
 * pixel formats, the "stride" data format (0x0B) and bitmap formats 0x0E+.
 */

#include "../xx_image_blocks.h"

#include <string.h>

static size_t pvr2_chunk(const uint8_t *d, size_t n, bool *found)
{
    size_t at = 0;
    *found = false;
    if (n < 16) return 0;
    if (memcmp(d, "GBIX", 4) == 0) {
        uint32_t size = xx_image_rd_u32le(d + 4);
        if (size < 4 || size > 64 || !xx_image_in_range(n, 8, size)) return 0;
        at = 8 + (size_t)size;
    }
    if (!xx_image_in_range(n, at, 16) || memcmp(d + at, "PVRT", 4) != 0) return 0;
    *found = true;
    return at;
}

static bool pvr2_pow2(uint32_t v)
{
    return v && !(v & (v - 1));
}

static int pvr2_probe(const uint8_t *d, size_t n)
{
    bool found;
    size_t at = pvr2_chunk(d, n, &found);
    uint32_t w, h;
    if (!found) return 0;
    w = xx_image_rd_u16le(d + at + 12);
    h = xx_image_rd_u16le(d + at + 14);
    if (!w || !h || w > 8192 || h > 8192) return 0;
    if (d[at + 8] > 8 || d[at + 9] == 0 || d[at + 9] > 0x12) return 0;
    return 100;
}

static uint32_t pvr2_pixel(unsigned pixel_format, uint32_t v)
{
    uint32_t r, g, b, a = 255;
    switch (pixel_format) {
    case 0: /* ARGB1555 */
        a = (v & 0x8000U) ? 255U : 0U;
        r = (v >> 10) & 31;
        g = (v >> 5) & 31;
        b = v & 31;
        r = (r << 3) | (r >> 2);
        g = (g << 3) | (g >> 2);
        b = (b << 3) | (b >> 2);
        break;
    case 1: /* RGB565 */
        r = (v >> 11) & 31;
        g = (v >> 5) & 63;
        b = v & 31;
        r = (r << 3) | (r >> 2);
        g = (g << 2) | (g >> 4);
        b = (b << 3) | (b >> 2);
        break;
    default: /* ARGB4444 */
        a = ((v >> 12) & 15) * 17U;
        r = ((v >> 8) & 15) * 17U;
        g = ((v >> 4) & 15) * 17U;
        b = (v & 15) * 17U;
        break;
    }
    return (r << 24) | (g << 16) | (b << 8) | a;
}

/* Morton index of (x, y) inside a square: y in the even bits, x in the odd bits. */
static uint32_t pvr2_twiddle(uint32_t x, uint32_t y)
{
    uint32_t r = 0;
    for (unsigned i = 0; i < 16; ++i) r |= ((y >> i) & 1U) << (2 * i) | ((x >> i) & 1U) << (2 * i + 1);
    return r;
}

/* Index of pixel (x, y) of a w x h twiddled texture (squares of min(w, h) side by side or stacked). */
static uint32_t pvr2_index(uint32_t x, uint32_t y, uint32_t w, uint32_t h)
{
    uint32_t s = w < h ? w : h;
    uint32_t square = w < h ? y / s : x / s;
    return square * s * s + pvr2_twiddle(x % s, y % s);
}

static xx_image_status pvr2_load(const uint8_t *d, size_t n, const xx_image_load_options *o, xx_image *img)
{
    static const char *const pixel_names[7] = {"ARGB1555", "RGB565", "ARGB4444", "YUV422", "bump", "4-bit index", "8-bit index"};
    bool found, vq = false, mips = false, twiddled = true;
    unsigned index_bits = 0; /* 4 / 8: palette-index data */
    size_t at = pvr2_chunk(d, n, &found), data_at;
    uint32_t w, h, pf, df, codebook = 0;
    uint64_t skip = 0, need;
    xx_image_frame *f;
    xx_image_status st;
    const uint8_t *p, *cb = NULL;
    if (!found || !pvr2_probe(d, n)) return XX_IMAGE_ERR_FORMAT;
    pf = d[at + 8];
    df = d[at + 9];
    w = xx_image_rd_u16le(d + at + 12);
    h = xx_image_rd_u16le(d + at + 14);
    data_at = at + 16;
    switch (df) {
    case 0x01: break;
    case 0x02: case 0x12: mips = true; break;
    case 0x03: vq = true; codebook = 256; break;
    case 0x04: vq = true; mips = true; codebook = 256; break;
    case 0x05: index_bits = 4; break;
    case 0x06: index_bits = 4; mips = true; break;
    case 0x07: index_bits = 8; break;
    case 0x08: index_bits = 8; mips = true; break;
    case 0x09: twiddled = false; break;
    case 0x0D: break;
    case 0x10: vq = true; codebook = w <= 16 ? 16 : (w <= 32 ? 32 : (w <= 64 ? 128 : 256)); break;
    case 0x11: vq = true; mips = true; codebook = w <= 16 ? 16 : (w <= 32 ? 64 : 256); break;
    default: return XX_IMAGE_ERR_UNSUPPORTED;
    }
    if (!index_bits && pf > 2) return XX_IMAGE_ERR_UNSUPPORTED; /* YUV422, bump */
    if (twiddled && (!pvr2_pow2(w) || !pvr2_pow2(h))) return XX_IMAGE_ERR_CORRUPT;
    if ((vq || mips) && w != h) return XX_IMAGE_ERR_CORRUPT;
    if (vq && w < 2) return XX_IMAGE_ERR_CORRUPT;
    st = xx_image_check_dimensions(w, h, o);
    if (st != XX_IMAGE_OK) return st;

    if (vq) {
        if (!xx_image_in_range(n, data_at, (size_t)codebook * 8)) return XX_IMAGE_ERR_CORRUPT;
        cb = d + data_at;
        data_at += (size_t)codebook * 8;
    }
    if (mips) { /* the smaller levels come first */
        unsigned bpp = vq ? 2U : (index_bits ? index_bits : 16U);
        if (df == 0x02) skip = bpp >> 3;        /* the 1x1 level takes the room of two pixels */
        else if (df == 0x12) skip = (3 * bpp) >> 3; /* ... of four pixels */
        for (uint32_t s = 1; s < w; s <<= 1) {
            uint64_t level = ((uint64_t)s * s * bpp) >> 3;
            skip += level ? level : 1;
        }
    }
    need = vq ? (uint64_t)(w / 2) * (h / 2) : (index_bits == 4 ? ((uint64_t)w * h + 1) / 2 : (index_bits == 8 ? (uint64_t)w * h : (uint64_t)w * h * 2));
    if (skip > n - data_at || need > n - data_at - skip) return XX_IMAGE_ERR_CORRUPT;
    p = d + data_at + (size_t)skip;
    f = xx_image_add_frame(img, w, h);
    if (!f) return XX_IMAGE_ERR_MEMORY;

    for (uint32_t y = 0; y < h; ++y) {
        for (uint32_t x = 0; x < w; ++x) {
            uint32_t c;
            if (vq) {
                uint32_t entry = p[pvr2_twiddle(x >> 1, y >> 1)];
                if (entry >= codebook) entry = codebook - 1; /* small code books: a damaged index */
                c = pvr2_pixel(pf, xx_image_rd_u16le(cb + (size_t)entry * 8 + (size_t)(((x & 1U) << 1) | (y & 1U)) * 2));
            } else if (index_bits) {
                uint32_t i = pvr2_index(x, y, w, h), v;
                if (index_bits == 4) v = ((p[i >> 1] >> ((i & 1U) * 4)) & 15U) * 17U;
                else v = p[i];
                c = (v << 24) | (v << 16) | (v << 8) | 255U;
            } else {
                uint32_t i = twiddled ? pvr2_index(x, y, w, h) : y * w + x;
                c = pvr2_pixel(pf, xx_image_rd_u16le(p + (size_t)i * 2));
            }
            xx_image_put_rgba(f->rgba + ((size_t)y * w + x) * 4, c);
        }
    }
    img->info.has_alpha = !index_bits && (pf == 0 || pf == 2);
    img->info.is_compressed = vq;
    img->info.is_lossy = vq;
    XX_IMAGE_SET_STR(img->info.pixel_format, pf < 7 ? pixel_names[pf] : "unknown");
    XX_IMAGE_SET_STR(img->info.compression, vq ? "vector quantisation" : "none");
    if (!o->skip_metadata) {
        const char *g = "PVR";
        xx_image_add_prop_text(img, g, "pixel format", pf < 7 ? pixel_names[pf] : "unknown");
        xx_image_add_prop_uint(img, g, "data format", df);
        xx_image_add_prop_bool(img, g, "twiddled", twiddled);
        xx_image_add_prop_bool(img, g, "mipmaps", mips);
        if (vq) xx_image_add_prop_uint(img, g, "code book entries", codebook);
        if (index_bits) xx_image_add_prop_text(img, g, "palette", "external (.pvp): grey levels shown");
        if (at >= 12) xx_image_add_prop_uint(img, g, "global index", xx_image_rd_u32le(d + 8));
    }
    return XX_IMAGE_OK;
}

const xx_image_codec xx_image_codec_pvr2 = {"pvr2", "Sega Dreamcast PVR texture", "pvr", "image/x-sega-pvr", XX_IMAGE_CODEC_LOAD | XX_IMAGE_CODEC_INFO,
                                            634 /* XX_FILE_TYPE_SEGA_PVR2 */, pvr2_probe, pvr2_load, NULL};
