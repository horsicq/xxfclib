/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Shared helpers of the Atari ST picture codecs (NEOchrome, Degas, Crack Art,
 * Spectrum 512, Doodle, Tiny): the ST/STE palette word and the interleaved
 * bit-plane screen layout.
 *
 * Screen: 32000 bytes, 200 (400 in high resolution) lines of 160 (80) bytes.
 * Every 16-pixel group of a line is stored as one big-endian word per bit plane,
 * the planes of a group next to each other: low resolution 320x200 with 4
 * planes, medium 640x200 with 2 planes, high 640x400 with 1 plane.  Plane 0 is
 * the least significant bit of the colour index.
 *
 * Palette word 0x0RGB: ST machines use bits 0-2 of each nibble; the STE adds
 * the 4th (least significant) colour bit in bit 3 of the nibble.  A palette
 * with no bit 3 set is scaled from 3 bits (0..7 -> 0..255), otherwise from
 * the STE's 4 bits.  Monochrome (high resolution): pixel 0 is white and 1 is
 * black when bit 0 of palette entry 0 is set (the GEM default), inverted
 * otherwise.
 */
#ifndef XX_ATARI_ST_H
#define XX_ATARI_ST_H

#include <string.h>

#include "xxfclib/formats/image/xx_image_codec.h"

#define XX_ST_SCREEN_SIZE 32000U

static inline bool xx_st_palette_valid(const uint8_t *pal, unsigned count)
{
    unsigned i;
    for (i = 0; i < count; ++i)
        if (pal[i * 2] & 0xF0U) return false;
    return true;
}

static inline bool xx_st_palette_is_ste(const uint8_t *pal, unsigned count)
{
    unsigned i;
    for (i = 0; i < count; ++i)
        if ((xx_image_rd_u16be(pal + i * 2) & 0x0888U) != 0) return true;
    return false;
}

static inline uint8_t xx_st_channel(unsigned nibble, bool ste)
{
    if (ste) {
        unsigned v = ((nibble & 7U) << 1) | ((nibble >> 3) & 1U);
        return (uint8_t)(v * 17U);
    }
    return (uint8_t)(((nibble & 7U) * 255U + 3U) / 7U);
}

static inline uint32_t xx_st_color(unsigned word, bool ste)
{
    return ((uint32_t)xx_st_channel(word >> 8, ste) << 24) | ((uint32_t)xx_st_channel(word >> 4, ste) << 16) |
           ((uint32_t)xx_st_channel(word, ste) << 8) | 0xFFU;
}

/* count big-endian palette words -> 0xRRGGBBAA */
static inline void xx_st_palette(const uint8_t *pal, unsigned count, uint32_t *out)
{
    bool ste = xx_st_palette_is_ste(pal, count);
    unsigned i;
    for (i = 0; i < count; ++i) out[i] = xx_st_color(xx_image_rd_u16be(pal + i * 2), ste);
}

static inline void xx_st_resolution_size(unsigned res, uint32_t *w, uint32_t *h, unsigned *planes)
{
    *w = res == 0 ? 320U : 640U;
    *h = res == 2 ? 400U : 200U;
    *planes = res == 0 ? 4U : (res == 1 ? 2U : 1U);
}

/* Monochrome palette from palette word 0 (see the file comment). */
static inline void xx_st_mono_palette(unsigned word0, uint32_t *out)
{
    if (word0 & 1U) {
        out[0] = 0xFFFFFFFFU;
        out[1] = 0x000000FFU;
    } else {
        out[0] = 0x000000FFU;
        out[1] = 0xFFFFFFFFU;
    }
}

/* Interleaved screen of resolution res (0..2) -> RGBA rows; scr holds 32000
 * bytes (lines lines of the screen are converted, lines <= the resolution's
 * height). */
static inline void xx_st_screen_to_rgba(const uint8_t *scr, unsigned res, const uint32_t *pal, uint8_t *rgba, uint32_t lines)
{
    uint32_t w, h, x, y;
    unsigned planes, p;
    size_t line_bytes;
    xx_st_resolution_size(res, &w, &h, &planes);
    if (lines > h) lines = h;
    line_bytes = (size_t)w * planes / 8U;
    for (y = 0; y < lines; ++y) {
        const uint8_t *row = scr + (size_t)y * line_bytes;
        uint8_t *dst = rgba + (size_t)y * w * 4U;
        for (x = 0; x < w; ++x) {
            const uint8_t *grp = row + (size_t)(x >> 4) * planes * 2U;
            unsigned bit = 15U - (x & 15U), c = 0;
            for (p = 0; p < planes; ++p) c |= ((xx_image_rd_u16be(grp + p * 2U) >> bit) & 1U) << p;
            xx_image_put_rgba(dst + (size_t)x * 4U, pal[c]);
        }
    }
}

/* PackBits (ByteRun1) into dst[0..cap); returns bytes consumed from src, or
 * 0 when src ends before cap bytes are produced. */
static inline size_t xx_st_unpackbits(const uint8_t *src, size_t n, uint8_t *dst, size_t cap)
{
    size_t i = 0, o = 0;
    while (o < cap) {
        int c;
        if (i >= n) return 0;
        c = (int8_t)src[i++];
        if (c >= 0) {
            size_t k = (size_t)c + 1U;
            if (k > cap - o || k > n - i) return 0;
            memcpy(dst + o, src + i, k);
            i += k;
            o += k;
        } else if (c != -128) {
            size_t k = (size_t)(1 - c);
            if (i >= n || k > cap - o) return 0;
            memset(dst + o, src[i++], k);
            o += k;
        }
    }
    return i;
}

/* Bytes of src a PackBits stream needs to produce cap bytes, 0 when it is
 * shorter (no output: for probes). */
static inline size_t xx_st_packbits_measure(const uint8_t *src, size_t n, size_t cap)
{
    size_t i = 0, o = 0;
    while (o < cap) {
        int c;
        if (i >= n) return 0;
        c = (int8_t)src[i++];
        if (c >= 0) {
            size_t k = (size_t)c + 1U;
            if (k > cap - o || k > n - i) return 0;
            i += k;
            o += k;
        } else if (c != -128) {
            size_t k = (size_t)(1 - c);
            if (i >= n || k > cap - o) return 0;
            ++i;
            o += k;
        }
    }
    return i;
}

/* Common info fields of an ST picture. */
static inline void xx_st_set_info(xx_image *img, unsigned res, const char *compression)
{
    uint32_t w, h;
    unsigned planes;
    xx_st_resolution_size(res, &w, &h, &planes);
    img->info.color_model = planes == 1 ? XX_IMAGE_COLOR_BILEVEL : XX_IMAGE_COLOR_INDEXED;
    img->info.bits_per_pixel = planes;
    img->info.bits_per_sample = planes;
    img->info.channels = 1;
    img->info.palette_entries = 1U << planes;
    img->info.frame_count = 1;
    XX_IMAGE_SET_STR(img->info.compression, compression);
    XX_IMAGE_SET_STR(img->info.pixel_format, res == 0 ? "ST low 4 planes" : (res == 1 ? "ST medium 2 planes" : "ST high 1 plane"));
}

/* Decodes a complete 32000-byte screen into a new frame. */
static inline xx_image_status xx_st_emit_screen(xx_image *img, const uint8_t *scr, unsigned res, const uint8_t *pal_words, const xx_image_load_options *o)
{
    uint32_t w, h, pal[16];
    unsigned planes;
    xx_image_frame *f;
    xx_image_status st;
    xx_st_resolution_size(res, &w, &h, &planes);
    st = xx_image_check_dimensions(w, h, o);
    if (st != XX_IMAGE_OK) return st;
    if (planes == 1) xx_st_mono_palette(pal_words ? xx_image_rd_u16be(pal_words) : 1U, pal);
    else xx_st_palette(pal_words, 1U << planes, pal);
    f = xx_image_add_frame(img, w, h);
    if (!f) return XX_IMAGE_ERR_MEMORY;
    xx_st_screen_to_rgba(scr, res, pal, f->rgba, h);
    img->palette_count = 1U << planes;
    memcpy(img->palette, pal, sizeof(uint32_t) * img->palette_count);
    return XX_IMAGE_OK;
}

#endif /* XX_ATARI_ST_H */
