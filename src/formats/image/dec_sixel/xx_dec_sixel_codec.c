/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * DEC SIXEL graphics codec, load only (DEC VT330/VT340 Text Programming,
 * "Sixel Graphics").
 *
 * Each DCS sequence "ESC P p1;p2;p3 q ... ESC \" (or 8-bit DCS 0x90 / ST 0x9C)
 * is one frame.  Sixel data characters '?'..'~' set six vertical pixels (bit 0
 * on top) in the current colour; "!n" repeats the next character n times;
 * "$" returns to the left margin, "-" moves to the next six-pixel band;
 * "#c" selects colour register c, "#c;u;x;y;z" defines it (u = 2: RGB in
 * percent, u = 1: HLS with DEC hue: 0 = blue, 120 = red, 240 = green);
 * '"' Pan;Pad;Ph;Pv gives the raster size.  Registers start with the VT340
 * 16-colour palette, the rest black.  Size: the raster size grown to the
 * drawn extent.  Pixels never drawn are transparent when p2 = 1, else the
 * colour of register 0.  The pixel aspect ratio (p1, Pan/Pad) is reported,
 * not applied.
 */

#include "xxfclib/formats/image/xx_image_codec.h"

#include <stdlib.h>
#include <string.h>

#define SIX_REGS 1024
#define SIX_MAX_SIDE 32768U

static const uint8_t six_vt340[16][3] = {{0, 0, 0},    {20, 20, 80}, {80, 13, 13}, {20, 80, 20}, {80, 20, 80}, {20, 80, 80}, {80, 80, 20}, {53, 53, 53},
                                         {26, 26, 26}, {33, 33, 60}, {60, 26, 26}, {33, 60, 33}, {60, 33, 60}, {33, 60, 60}, {60, 60, 33}, {80, 80, 80}};

static uint8_t six_pct(uint32_t p)
{
    if (p > 100) p = 100;
    return (uint8_t)((p * 255 + 50) / 100);
}

static uint32_t six_hue_to_c(double m1, double m2, double h)
{
    double v;
    if (h < 0) h += 360;
    if (h >= 360) h -= 360;
    if (h < 60) v = m1 + (m2 - m1) * h / 60;
    else if (h < 180) v = m2;
    else if (h < 240) v = m1 + (m2 - m1) * (240 - h) / 60;
    else v = m1;
    v = v * 255 + 0.5;
    return v < 0 ? 0 : v > 255 ? 255 : (uint32_t)v;
}

/* DEC HLS (hue 0 = blue) to 0xRRGGBB. */
static uint32_t six_hls(uint32_t hue, uint32_t lum, uint32_t sat)
{
    double h = (double)((hue % 360 + 240) % 360); /* DEC 0 (blue) -> 240 */
    double l = (lum > 100 ? 100 : lum) / 100.0, s = (sat > 100 ? 100 : sat) / 100.0, m1, m2;
    if (s == 0) {
        uint32_t g = (uint32_t)(l * 255 + 0.5);
        return (g << 16) | (g << 8) | g;
    }
    m2 = l <= 0.5 ? l * (1 + s) : l + s - l * s;
    m1 = 2 * l - m2;
    return (six_hue_to_c(m1, m2, h + 120) << 16) | (six_hue_to_c(m1, m2, h) << 8) | six_hue_to_c(m1, m2, h - 120);
}

/* Reads a decimal number at s[*i] (none: 0); stops growing past 10^7. */
static uint32_t six_num(const uint8_t *s, size_t n, size_t *i, bool *present)
{
    uint32_t v = 0;
    *present = false;
    while (*i < n && s[*i] >= '0' && s[*i] <= '9') {
        if (v < 10000000U) v = v * 10 + (uint32_t)(s[*i] - '0');
        ++*i;
        *present = true;
    }
    return v;
}

/* Finds the next DCS introducer at or after @p from; returns the offset of the
 * first byte after 'q' and the three parameters, or 0 when none. */
static size_t six_find_dcs(const uint8_t *d, size_t n, size_t from, uint32_t p[3])
{
    for (size_t i = from; i < n; ++i) {
        size_t j;
        int k = 0;
        if (d[i] == 0x90) j = i + 1;
        else if (d[i] == 0x1B && i + 1 < n && d[i + 1] == 'P') j = i + 2;
        else continue;
        p[0] = p[1] = p[2] = 0;
        while (j < n && ((d[j] >= '0' && d[j] <= '9') || d[j] == ';')) {
            if (d[j] == ';') {
                if (k < 2) ++k;
            } else if (p[k] < 1000) {
                p[k] = p[k] * 10 + (uint32_t)(d[j] - '0');
            }
            ++j;
        }
        if (j < n && d[j] == 'q') return j + 1;
    }
    return 0;
}

static int six_probe(const uint8_t *d, size_t n)
{
    uint32_t p[3];
    size_t lim = n < 64 ? n : 64, at;
    size_t i = 0;
    /* only whitespace or other escape sequences may precede the DCS */
    while (i < lim && (d[i] == ' ' || d[i] == '\r' || d[i] == '\n' || d[i] == '\t')) ++i;
    if (i >= lim || (d[i] != 0x1B && d[i] != 0x90)) return 0;
    at = six_find_dcs(d, lim, i, p);
    return at ? 90 : 0;
}

typedef struct six_state {
    uint32_t *pal;
    uint32_t maxx, maxy; /* extent drawn: one past the last set pixel */
    uint32_t ph, pv, pan, pad;
    size_t end;          /* offset after the sequence */
    uint64_t budget;     /* pixel writes left in the drawing pass (hostile repeats) */
} six_state;

/* One pass over the sixel data from @p start.  With @p f NULL only measures. */
static void six_pass(const uint8_t *d, size_t n, size_t start, six_state *s, xx_image_frame *f, uint8_t *set)
{
    size_t i = start;
    uint32_t x = 0, y = 0, color = 0, repeat = 1;
    bool present;
    while (i < n) {
        uint8_t c = d[i];
        if (c == 0x1B || c == 0x9C || c == 0x18 || c == 0x1A) {
            if (c == 0x1B && i + 1 < n && d[i + 1] == '\\') i += 2;
            else if (c != 0x1B) ++i;
            break;
        }
        ++i;
        if (c >= '?' && c <= '~') {
            uint32_t bits = (uint32_t)(c - '?');
            uint32_t cnt = repeat;
            repeat = 1;
            if (bits && y < SIX_MAX_SIDE) {
                uint32_t top = 0;
                for (uint32_t b = 0; b < 6; ++b)
                    if (bits & (1U << b)) top = b + 1;
                if (x < SIX_MAX_SIDE) {
                    uint32_t xe = x + cnt > SIX_MAX_SIDE ? SIX_MAX_SIDE : x + cnt;
                    if (xe > s->maxx) s->maxx = xe;
                    if (y + top > s->maxy) s->maxy = y + top;
                    if (f && s->budget >= (uint64_t)(xe - x) * 6) {
                        uint32_t col = s->pal[color];
                        s->budget -= (uint64_t)(xe - x) * 6;
                        for (uint32_t b = 0; b < 6; ++b) {
                            if (!(bits & (1U << b)) || y + b >= f->height) continue;
                            for (uint32_t xx = x; xx < xe && xx < f->width; ++xx) {
                                size_t at = (size_t)(y + b) * f->width + xx;
                                uint8_t *p = f->rgba + at * 4;
                                p[0] = (uint8_t)(col >> 16);
                                p[1] = (uint8_t)(col >> 8);
                                p[2] = (uint8_t)col;
                                p[3] = 255;
                                set[at] = 1;
                            }
                        }
                    }
                }
            }
            x = x + cnt > SIX_MAX_SIDE ? SIX_MAX_SIDE : x + cnt;
        } else if (c == '!') {
            repeat = six_num(d, n, &i, &present);
            if (repeat == 0) repeat = 1;
        } else if (c == '$') {
            x = 0;
        } else if (c == '-') {
            x = 0;
            if (y < SIX_MAX_SIDE) y += 6;
        } else if (c == '#') {
            uint32_t v[5] = {0, 0, 0, 0, 0};
            int k = 0;
            v[0] = six_num(d, n, &i, &present);
            while (k < 4 && i < n && d[i] == ';') {
                ++i;
                v[++k] = six_num(d, n, &i, &present);
            }
            color = v[0] % SIX_REGS;
            if (k >= 4) {
                if (v[1] == 2) s->pal[color] = ((uint32_t)six_pct(v[2]) << 16) | ((uint32_t)six_pct(v[3]) << 8) | six_pct(v[4]);
                else if (v[1] == 1) s->pal[color] = six_hls(v[2], v[3], v[4]);
            }
        } else if (c == '"') {
            uint32_t v[4] = {0, 0, 0, 0};
            int k = 0;
            v[0] = six_num(d, n, &i, &present);
            while (k < 3 && i < n && d[i] == ';') {
                ++i;
                v[++k] = six_num(d, n, &i, &present);
            }
            if (!f) {
                s->pan = v[0];
                s->pad = v[1];
                s->ph = v[2] > SIX_MAX_SIDE ? SIX_MAX_SIDE : v[2];
                s->pv = v[3] > SIX_MAX_SIDE ? SIX_MAX_SIDE : v[3];
            }
        }
        /* anything else (line breaks, spaces) is ignored */
    }
    s->end = i;
}

static void six_reset_palette(uint32_t *pal)
{
    for (uint32_t k = 0; k < SIX_REGS; ++k)
        pal[k] = k < 16 ? ((uint32_t)six_pct(six_vt340[k][0]) << 16) | ((uint32_t)six_pct(six_vt340[k][1]) << 8) | six_pct(six_vt340[k][2]) : 0;
}

static xx_image_status six_load(const uint8_t *d, size_t n, const xx_image_load_options *o, xx_image *img)
{
    uint32_t *pal = (uint32_t *)malloc(SIX_REGS * sizeof(uint32_t));
    uint8_t *set = NULL;
    size_t pos = 0;
    uint64_t used = 0;
    xx_image_status st = XX_IMAGE_OK;
    uint32_t p[3] = {0, 0, 0}, first_p[3] = {0, 0, 0};
    six_state first_s;
    if (!pal) return XX_IMAGE_ERR_MEMORY;
    memset(&first_s, 0, sizeof(first_s));
    if (!six_probe(d, n)) {
        free(pal);
        return XX_IMAGE_ERR_FORMAT;
    }
    for (;;) {
        size_t start = six_find_dcs(d, n, pos, p);
        six_state s;
        uint32_t w, h, bg;
        xx_image_frame *f;
        if (!start) break;
        memset(&s, 0, sizeof(s));
        s.pal = pal;
        six_reset_palette(pal);
        six_pass(d, n, start, &s, NULL, NULL);
        w = s.ph > s.maxx ? s.ph : s.maxx;
        h = s.pv > s.maxy ? s.pv : s.maxy;
        pos = s.end > start ? s.end : start;
        if (w == 0 || h == 0) continue;
        if (xx_image_check_dimensions(w, h, o) != XX_IMAGE_OK || used + (uint64_t)w * h > xx_image_codec_max_pixels(o)) {
            st = XX_IMAGE_ERR_LIMIT;
            break;
        }
        bg = pal[0]; /* register 0 after the whole sequence */
        f = xx_image_add_frame(img, w, h);
        set = (uint8_t *)calloc((size_t)w * h, 1);
        if (!f || !set) {
            st = XX_IMAGE_ERR_MEMORY;
            break;
        }
        used += (uint64_t)w * h;
        six_reset_palette(pal);
        s.budget = (uint64_t)w * h * 32 + 1000000; /* a real image overdraws far less */
        six_pass(d, n, start, &s, f, set);
        if (p[1] != 1) {
            for (size_t k = 0; k < (size_t)w * h; ++k) {
                if (set[k]) continue;
                f->rgba[k * 4] = (uint8_t)(bg >> 16);
                f->rgba[k * 4 + 1] = (uint8_t)(bg >> 8);
                f->rgba[k * 4 + 2] = (uint8_t)bg;
                f->rgba[k * 4 + 3] = 255;
            }
        }
        free(set);
        set = NULL;
        if (img->frame_count == 1) {
            first_s = s;
            memcpy(first_p, p, sizeof(first_p));
        }
        if (o->first_frame_only) break;
    }
    free(set);
    free(pal);
    if (img->frame_count == 0) return st != XX_IMAGE_OK ? st : XX_IMAGE_ERR_CORRUPT;
    img->info.color_model = XX_IMAGE_COLOR_INDEXED;
    img->info.channels = 4;
    img->info.bits_per_pixel = 8;
    img->info.has_alpha = first_p[1] == 1;
    img->info.frame_count = (uint32_t)img->frame_count;
    XX_IMAGE_SET_STR(img->info.compression, "sixel");
    if (!o->skip_metadata) {
        xx_image_add_prop_uint(img, "SIXEL", "P1 aspect", first_p[0]);
        xx_image_add_prop_uint(img, "SIXEL", "P2 background", first_p[1]);
        xx_image_add_prop_uint(img, "SIXEL", "raster Pan", first_s.pan);
        xx_image_add_prop_uint(img, "SIXEL", "raster Pad", first_s.pad);
        xx_image_add_prop_uint(img, "SIXEL", "raster Ph", first_s.ph);
        xx_image_add_prop_uint(img, "SIXEL", "raster Pv", first_s.pv);
    }
    return XX_IMAGE_OK;
}

const xx_image_codec xx_image_codec_sixel = {"sixel", "DEC SIXEL", "six;sixel", "image/x-sixel",
                                             XX_IMAGE_CODEC_LOAD | XX_IMAGE_CODEC_MULTIFRAME | XX_IMAGE_CODEC_INFO,
                                             XX_FILE_TYPE_DEC_SIXEL, six_probe, six_load, NULL};
