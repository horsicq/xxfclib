/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Autodesk Animator FLI / FLC (Animator Pro) animations as image frames.
 *
 * 128-byte header: u32 size, u16 magic (0xAF11 FLI, 0xAF12 FLC), u16 frames,
 * u16 width, u16 height, u16 depth (8), u16 flags, u32 speed (FLI: 1/70 s
 * as a u16, FLC: milliseconds); FLC: u32 offset of frame 1 at 80.  Every
 * frame is a 0xF1FA chunk (u32 size, u16 type, u16 sub-chunks, u16 delay,
 * reserved, width/height overrides) holding palette and pixel sub-chunks:
 *   4  COLOR_256  palette packets, 8-bit components
 *   11 COLOR_64   palette packets, 6-bit components (scaled v << 2, as
 *                 Pillow and FFmpeg do)
 *   12 DELTA_FLI  byte-oriented line deltas
 *   7  DELTA_FLC  word-oriented line deltas (SS2)
 *   13 BLACK      clear to colour 0
 *   15 BYTE_RUN   whole-frame run-length data
 *   16 FLI_COPY   uncompressed frame
 *   18 PSTAMP     thumbnail (ignored)
 * Each decoded frame is the full canvas; the extra "ring" frame some files
 * append after the last one is not returned.  Load only, little endian.
 */

#include "xxfclib/formats/image/xx_image_codec.h"

#include <stdlib.h>
#include <string.h>

#define FLI_MAGIC 0xAF11U
#define FLC_MAGIC 0xAF12U
#define FLI_MAX_FRAMES 65535U

static int flic_probe(const uint8_t *d, size_t n)
{
    unsigned magic, w, h, depth;
    if (n < 128) return 0;
    magic = xx_image_rd_u16le(d + 4);
    if (magic != FLI_MAGIC && magic != FLC_MAGIC) return 0;
    w = xx_image_rd_u16le(d + 8);
    h = xx_image_rd_u16le(d + 10);
    depth = xx_image_rd_u16le(d + 12);
    if (!w || !h || (depth != 8 && depth != 0)) return 0;
    return 80;
}

typedef struct flic_state {
    uint32_t w, h;
    uint8_t *pix;     /* w*h indices */
    uint32_t pal[256];
} flic_state;

static void flic_palette(flic_state *s, const uint8_t *p, size_t n, bool six_bit)
{
    size_t i = 0;
    unsigned packets, k, index = 0;
    if (n < 2) return;
    packets = xx_image_rd_u16le(p);
    i = 2;
    for (k = 0; k < packets; ++k) {
        unsigned count, c;
        if (n - i < 2) return;
        index += p[i];
        count = p[i + 1];
        i += 2;
        if (count == 0) count = 256;
        for (c = 0; c < count; ++c) {
            uint8_t r, g, b;
            if (n - i < 3 || index > 255) return;
            r = p[i];
            g = p[i + 1];
            b = p[i + 2];
            i += 3;
            if (six_bit) {
                r = (uint8_t)(r << 2);
                g = (uint8_t)(g << 2);
                b = (uint8_t)(b << 2);
            }
            s->pal[index++] = ((uint32_t)r << 24) | ((uint32_t)g << 16) | ((uint32_t)b << 8) | 0xFFU;
        }
    }
}

static void flic_brun(flic_state *s, const uint8_t *p, size_t n)
{
    size_t i = 0;
    uint32_t y;
    for (y = 0; y < s->h; ++y) {
        uint8_t *row = s->pix + (size_t)y * s->w;
        uint32_t x = 0;
        if (i >= n) return;
        ++i; /* packet count: unreliable for wide images, decode by width */
        while (x < s->w) {
            int c;
            if (i >= n) return;
            c = (int8_t)p[i++];
            if (c > 0) {
                uint32_t k = (uint32_t)c;
                if (i >= n) return;
                if (k > s->w - x) k = s->w - x;
                memset(row + x, p[i++], k);
                x += k;
            } else if (c < 0) {
                uint32_t k = (uint32_t)(-c);
                if (k > s->w - x) k = s->w - x;
                if (k > n - i) return;
                memcpy(row + x, p + i, k);
                i += k;
                x += k;
            }
        }
    }
}

static void flic_delta_fli(flic_state *s, const uint8_t *p, size_t n)
{
    size_t i;
    uint32_t y, lines, l;
    if (n < 4) return;
    y = xx_image_rd_u16le(p);
    lines = xx_image_rd_u16le(p + 2);
    i = 4;
    for (l = 0; l < lines && y < s->h; ++l, ++y) {
        uint8_t *row = s->pix + (size_t)y * s->w;
        unsigned packets, k;
        uint32_t x = 0;
        if (i >= n) return;
        packets = p[i++];
        for (k = 0; k < packets; ++k) {
            int c;
            if (n - i < 2) return;
            x += p[i];
            c = (int8_t)p[i + 1];
            i += 2;
            if (c > 0) {
                uint32_t m = (uint32_t)c;
                if (m > n - i) return;
                if (x < s->w) memcpy(row + x, p + i, x + m > s->w ? s->w - x : m);
                i += m;
                x += m;
            } else if (c < 0) {
                uint32_t m = (uint32_t)(-c);
                if (i >= n) return;
                if (x < s->w) memset(row + x, p[i], x + m > s->w ? s->w - x : m);
                ++i;
                x += m;
            }
        }
    }
}

static void flic_delta_flc(flic_state *s, const uint8_t *p, size_t n)
{
    size_t i;
    uint32_t y = 0, lines, l;
    if (n < 2) return;
    lines = xx_image_rd_u16le(p);
    i = 2;
    for (l = 0; l < lines && y < s->h; ++l) {
        unsigned op, packets, k;
        uint8_t *row;
        uint32_t x = 0;
        int guard = 0;
        /* opcodes before the packet count: line skips and the last byte */
        for (;;) {
            if (n - i < 2) return;
            op = xx_image_rd_u16le(p + i);
            i += 2;
            if ((op & 0xC000U) == 0xC000U) {
                y += 0x10000U - op;
                if (y >= s->h) return;
            } else if ((op & 0xC000U) == 0x8000U) {
                if (s->w) s->pix[(size_t)y * s->w + s->w - 1] = (uint8_t)op;
            } else {
                break;
            }
            if (++guard > 65536) return;
        }
        packets = op;
        row = s->pix + (size_t)y * s->w;
        for (k = 0; k < packets; ++k) {
            int c;
            if (n - i < 2) return;
            x += p[i];
            c = (int8_t)p[i + 1];
            i += 2;
            if (c > 0) {
                uint32_t m = (uint32_t)c * 2U, j;
                if (m > n - i) return;
                for (j = 0; j < m; ++j)
                    if (x + j < s->w) row[x + j] = p[i + j];
                i += m;
                x += m;
            } else if (c < 0) {
                uint32_t m = (uint32_t)(-c), j;
                uint8_t a, b;
                if (n - i < 2) return;
                a = p[i];
                b = p[i + 1];
                i += 2;
                for (j = 0; j < m; ++j) {
                    if (x < s->w) row[x] = a;
                    if (x + 1 < s->w) row[x + 1] = b;
                    x += 2;
                }
            }
        }
        ++y;
    }
}

static xx_image_status flic_emit(xx_image *img, const flic_state *s, uint32_t delay)
{
    xx_image_frame *f = xx_image_add_frame(img, s->w, s->h);
    size_t i, count = (size_t)s->w * s->h;
    if (!f) return XX_IMAGE_ERR_MEMORY;
    for (i = 0; i < count; ++i) xx_image_put_rgba(f->rgba + i * 4, s->pal[s->pix[i]]);
    f->delay_ms = delay;
    f->blend = 1; /* the whole screen after this frame's deltas: replaces the previous frame */
    return XX_IMAGE_OK;
}

static xx_image_status flic_load(const uint8_t *d, size_t n, const xx_image_load_options *o, xx_image *img)
{
    flic_state s;
    unsigned magic, frames, k;
    uint32_t speed, delay;
    size_t at;
    xx_image_status st;
    bool any = false;
    if (n < 128) return XX_IMAGE_ERR_CORRUPT;
    if (!flic_probe(d, n)) return XX_IMAGE_ERR_FORMAT;
    magic = xx_image_rd_u16le(d + 4);
    frames = xx_image_rd_u16le(d + 6);
    memset(&s, 0, sizeof(s));
    s.w = xx_image_rd_u16le(d + 8);
    s.h = xx_image_rd_u16le(d + 10);
    st = xx_image_check_dimensions(s.w, s.h, o);
    if (st != XX_IMAGE_OK) return st;
    speed = magic == FLI_MAGIC ? xx_image_rd_u16le(d + 16) : xx_image_rd_u32le(d + 16);
    delay = magic == FLI_MAGIC ? (speed * 1000U + 35U) / 70U : speed;
    at = 128;
    if (magic == FLC_MAGIC && xx_image_rd_u32le(d + 80) >= 128 && xx_image_rd_u32le(d + 80) < n) at = xx_image_rd_u32le(d + 80);
    s.pix = (uint8_t *)calloc((size_t)s.w * s.h, 1);
    if (!s.pix) return XX_IMAGE_ERR_MEMORY;
    for (k = 0; k < 256; ++k) s.pal[k] = (k << 24) | (k << 16) | (k << 8) | 0xFFU; /* gray until a palette chunk */
    if (frames == 0) frames = 1;
    for (k = 0; k < frames && k < FLI_MAX_FRAMES;) {
        uint32_t size, chunks, c;
        unsigned type;
        size_t sub;
        uint32_t fdelay = delay;
        if (!xx_image_in_range(n, at, 6)) break;
        size = xx_image_rd_u32le(d + at);
        type = xx_image_rd_u16le(d + at + 4);
        if (size < 6) break;
        if (!xx_image_in_range(n, at, size)) size = (uint32_t)(n - at); /* truncated: decode what is there */
        if (type != 0xF1FAU) { /* prefix chunk (0xF100) or unknown: skip */
            at += size;
            continue;
        }
        if (size < 16) {
            at += size;
            ++k;
            continue;
        }
        chunks = xx_image_rd_u16le(d + at + 6);
        if (xx_image_rd_u16le(d + at + 8)) fdelay = magic == FLI_MAGIC ? (xx_image_rd_u16le(d + at + 8) * 1000U + 35U) / 70U : xx_image_rd_u16le(d + at + 8);
        sub = at + 16;
        for (c = 0; c < chunks; ++c) {
            uint32_t csize;
            unsigned ctype;
            const uint8_t *p;
            size_t pn;
            if (!xx_image_in_range(at + size, sub, 6)) break;
            csize = xx_image_rd_u32le(d + sub);
            ctype = xx_image_rd_u16le(d + sub + 4);
            if (csize < 6) break;
            if (!xx_image_in_range(at + size, sub, csize)) csize = (uint32_t)(at + size - sub);
            p = d + sub + 6;
            pn = csize - 6;
            switch (ctype) {
            case 4: flic_palette(&s, p, pn, false); break;
            case 11: flic_palette(&s, p, pn, true); break;
            case 12: flic_delta_fli(&s, p, pn); break;
            case 7: flic_delta_flc(&s, p, pn); break;
            case 13: memset(s.pix, 0, (size_t)s.w * s.h); break;
            case 15: flic_brun(&s, p, pn); break;
            case 16:
                if (pn >= (size_t)s.w * s.h) memcpy(s.pix, p, (size_t)s.w * s.h);
                else memcpy(s.pix, p, pn);
                break;
            default: break;
            }
            sub += csize;
        }
        st = flic_emit(img, &s, fdelay);
        if (st != XX_IMAGE_OK) {
            free(s.pix);
            return st;
        }
        any = true;
        ++k;
        at += size;
        if (o->first_frame_only) break;
        /* all frames together stay within the pixel limit */
        if ((uint64_t)(img->frame_count + 1) * s.w * s.h > xx_image_codec_max_pixels(o)) break;
    }
    free(s.pix);
    if (!any) return XX_IMAGE_ERR_CORRUPT;
    img->width = s.w;
    img->height = s.h;
    memcpy(img->palette, s.pal, sizeof(s.pal));
    img->palette_count = 256;
    img->info.color_model = XX_IMAGE_COLOR_INDEXED;
    img->info.bits_per_pixel = 8;
    img->info.bits_per_sample = 8;
    img->info.channels = 1;
    img->info.palette_entries = 256;
    img->info.is_animated = frames > 1;
    img->info.is_compressed = true;
    img->info.frame_count = frames;
    XX_IMAGE_SET_STR(img->info.compression, "FLIC RLE / delta");
    XX_IMAGE_SET_STR(img->info.version, magic == FLI_MAGIC ? "FLI" : "FLC");
    if (!o->skip_metadata) {
        xx_image_add_prop_uint(img, "FLIC", "frames", frames);
        xx_image_add_prop_uint(img, "FLIC", "speed", speed);
        xx_image_add_prop_uint(img, "FLIC", "flags", xx_image_rd_u16le(d + 14));
    }
    return XX_IMAGE_OK;
}

const xx_image_codec xx_image_codec_flic = {
    "flic",
    "Autodesk Animator FLI/FLC",
    "fli;flc",
    "video/x-flic",
    XX_IMAGE_CODEC_LOAD | XX_IMAGE_CODEC_MULTIFRAME | XX_IMAGE_CODEC_INFO,
    XX_FILE_TYPE_AUTODESK_FLIC,
    flic_probe,
    flic_load,
    NULL
};
