/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Apple Icon Image (.icns) codec, load only.
 *
 * Every icon element of the file becomes one frame, in file order:
 *  - PNG entries (icp4..ic14, ic04/ic05/icsb/icsB/sb24/SB24) through the png codec;
 *  - "ARGB" entries (ic04, ic05, icsb): four planes A, R, G, B, each in the icns
 *    run-length code;
 *  - 24-bit RGB is32/il32/ih32/it32 (it32 has 4 zero bytes first): planar
 *    run-length code, or raw RGB (w*h*3) / XRGB (w*h*4) when the length says so;
 *    alpha from the matching s8mk/l8mk/h8mk/t8mk mask, opaque without one;
 *  - 1-bit ICON, ICN#, ics#, icm#, ich# (# = icon + 1-bit mask; 1 = black);
 *  - 4-bit and 8-bit icl4/ics4/icm4/ich4, icl8/ics8/icm8/ich8 with the classic
 *    Mac OS system palettes, alpha from the 1-bit mask of the same size.
 * JPEG 2000 entries are not decoded (property "JPEG2000 entries skipped").
 * Masks, TOC, icnV, name, info and the nested "slct"/dark-mode icns are skipped.
 *
 * Run-length code: a byte b < 0x80 copies the next b + 1 bytes; b >= 0x80
 * repeats the next byte b - 125 times.
 */

#include "xxfclib/formats/image/xx_image_codec.h"

#include <stdio.h>
#include <string.h>

#define ICNS_KIND_RGB 1    /* is32 family */
#define ICNS_KIND_MASK8 2  /* s8mk family */
#define ICNS_KIND_BW 3     /* ICON / ICN# family */
#define ICNS_KIND_4 4
#define ICNS_KIND_8 5
#define ICNS_KIND_PNG 6    /* PNG, JPEG 2000 or ARGB by content */

typedef struct icns_type {
    char tag[5];
    int kind;
    uint16_t w, h;
    bool has_mask; /* BW: second half is a mask */
} icns_type;

static const icns_type icns_types[] = {
    {"is32", ICNS_KIND_RGB, 16, 16, false},   {"il32", ICNS_KIND_RGB, 32, 32, false},   {"ih32", ICNS_KIND_RGB, 48, 48, false},
    {"it32", ICNS_KIND_RGB, 128, 128, false}, {"s8mk", ICNS_KIND_MASK8, 16, 16, false}, {"l8mk", ICNS_KIND_MASK8, 32, 32, false},
    {"h8mk", ICNS_KIND_MASK8, 48, 48, false}, {"t8mk", ICNS_KIND_MASK8, 128, 128, false}, {"ICON", ICNS_KIND_BW, 32, 32, false},
    {"ICN#", ICNS_KIND_BW, 32, 32, true},     {"ics#", ICNS_KIND_BW, 16, 16, true},     {"icm#", ICNS_KIND_BW, 16, 12, true},
    {"ich#", ICNS_KIND_BW, 48, 48, true},     {"icl4", ICNS_KIND_4, 32, 32, false},     {"ics4", ICNS_KIND_4, 16, 16, false},
    {"icm4", ICNS_KIND_4, 16, 12, false},     {"ich4", ICNS_KIND_4, 48, 48, false},     {"icl8", ICNS_KIND_8, 32, 32, false},
    {"ics8", ICNS_KIND_8, 16, 16, false},     {"icm8", ICNS_KIND_8, 16, 12, false},     {"ich8", ICNS_KIND_8, 48, 48, false},
    {"ic04", ICNS_KIND_PNG, 16, 16, false},   {"ic05", ICNS_KIND_PNG, 32, 32, false},   {"icsb", ICNS_KIND_PNG, 18, 18, false},
    {"icsB", ICNS_KIND_PNG, 36, 36, false},   {"sb24", ICNS_KIND_PNG, 24, 24, false},   {"SB24", ICNS_KIND_PNG, 48, 48, false},
    {"icp4", ICNS_KIND_PNG, 16, 16, false},   {"icp5", ICNS_KIND_PNG, 32, 32, false},   {"icp6", ICNS_KIND_PNG, 64, 64, false},
    {"ic07", ICNS_KIND_PNG, 128, 128, false}, {"ic08", ICNS_KIND_PNG, 256, 256, false}, {"ic09", ICNS_KIND_PNG, 512, 512, false},
    {"ic10", ICNS_KIND_PNG, 1024, 1024, false}, {"ic11", ICNS_KIND_PNG, 32, 32, false}, {"ic12", ICNS_KIND_PNG, 64, 64, false},
    {"ic13", ICNS_KIND_PNG, 256, 256, false}, {"ic14", ICNS_KIND_PNG, 512, 512, false},
};

/* Classic Mac OS 16-colour system palette (0xRRGGBB). */
static const uint32_t icns_pal4[16] = {0xFFFFFF, 0xFCF305, 0xFF6402, 0xDD0806, 0xF20884, 0x4600A5, 0x0000D4, 0x02ABEA,
                                       0x1FB714, 0x006411, 0x562C05, 0x90713A, 0xC0C0C0, 0x808080, 0x404040, 0x000000};

/* Classic Mac OS 256-colour system palette: the 6x6x6 cube without black
 * (215 entries, descending), then ramps of red, green, blue and gray
 * (EE DD BB AA 88 77 55 44 22 11) and black. */
static uint32_t icns_pal8(uint32_t i)
{
    static const uint8_t ramp[10] = {0xEE, 0xDD, 0xBB, 0xAA, 0x88, 0x77, 0x55, 0x44, 0x22, 0x11};
    if (i < 215) {
        uint32_t r = 255 - 51 * (i / 36), g = 255 - 51 * ((i / 6) % 6), b = 255 - 51 * (i % 6);
        return (r << 16) | (g << 8) | b;
    }
    if (i < 225) return (uint32_t)ramp[i - 215] << 16;
    if (i < 235) return (uint32_t)ramp[i - 225] << 8;
    if (i < 245) return ramp[i - 235];
    if (i < 255) return (uint32_t)ramp[i - 245] * 0x010101U;
    return 0;
}

static const icns_type *icns_find(const uint8_t *tag)
{
    for (size_t i = 0; i < sizeof(icns_types) / sizeof(icns_types[0]); ++i)
        if (memcmp(icns_types[i].tag, tag, 4) == 0) return &icns_types[i];
    return NULL;
}

/* Finds element @p tag; returns its data (after the 8-byte head) or NULL. */
static const uint8_t *icns_element(const uint8_t *d, size_t end, const char *tag, size_t *len)
{
    size_t pos = 8;
    while (pos + 8 <= end) {
        uint32_t l = xx_image_rd_u32be(d + pos + 4);
        if (l < 8 || l > end - pos) break;
        if (memcmp(d + pos, tag, 4) == 0) {
            *len = l - 8;
            return d + pos + 8;
        }
        pos += l;
    }
    return NULL;
}

/* Decodes one run-length coded plane of @p count bytes into dst[i * step];
 * returns bytes consumed or 0 when the input ends first. */
static size_t icns_unrle(const uint8_t *s, size_t n, uint8_t *dst, size_t step, size_t count)
{
    size_t in = 0, out = 0;
    while (out < count) {
        uint8_t b;
        if (in >= n) return 0;
        b = s[in++];
        if (b & 0x80) {
            size_t run = (size_t)b - 125;
            uint8_t v;
            if (in >= n) return 0;
            v = s[in++];
            for (size_t k = 0; k < run && out < count; ++k) dst[(out++) * step] = v;
        } else {
            size_t run = (size_t)b + 1;
            if (run > n - in) return 0;
            for (size_t k = 0; k < run && out < count; ++k) dst[(out++) * step] = s[in + k];
            in += run;
        }
    }
    return in;
}

static void icns_apply_mask8(const uint8_t *d, size_t end, const char *tag, xx_image_frame *f)
{
    size_t len = 0, count = (size_t)f->width * f->height;
    const uint8_t *m = icns_element(d, end, tag, &len);
    if (!m || len < count) return;
    for (size_t i = 0; i < count; ++i) f->rgba[i * 4 + 3] = m[i];
}

/* 1-bit mask of the same size from the '#' element, if any. */
static const uint8_t *icns_bw_mask(const uint8_t *d, size_t end, uint16_t w, uint16_t h)
{
    static const char *const tags[] = {"ics#", "ICN#", "icm#", "ich#"};
    size_t plane = ((size_t)w * h + 7) / 8;
    for (size_t i = 0; i < 4; ++i) {
        const icns_type *t = icns_find((const uint8_t *)tags[i]);
        size_t len = 0;
        const uint8_t *e;
        if (!t || t->w != w || t->h != h) continue;
        e = icns_element(d, end, tags[i], &len);
        if (e && len >= plane * 2) return e + plane;
    }
    return NULL;
}

static xx_image_status icns_rgb(const uint8_t *e, size_t len, const icns_type *t, const uint8_t *d, size_t end, xx_image *img)
{
    size_t count = (size_t)t->w * t->h;
    xx_image_frame *f;
    char mask[5];
    if (memcmp(t->tag, "it32", 4) == 0) {
        if (len < 4) return XX_IMAGE_ERR_CORRUPT;
        e += 4;
        len -= 4;
    }
    f = xx_image_add_frame(img, t->w, t->h);
    if (!f) return XX_IMAGE_ERR_MEMORY;
    for (size_t i = 0; i < count; ++i) f->rgba[i * 4 + 3] = 255;
    if (len == count * 4) {
        for (size_t i = 0; i < count; ++i) memcpy(f->rgba + i * 4, e + i * 4 + 1, 3);
    } else if (len == count * 3) {
        for (size_t i = 0; i < count; ++i) memcpy(f->rgba + i * 4, e + i * 3, 3);
    } else {
        size_t used = 0;
        for (int c = 0; c < 3; ++c) {
            size_t k = icns_unrle(e + used, len - used, f->rgba + c, 4, count);
            if (!k) return XX_IMAGE_ERR_CORRUPT; /* the frame stays, partly decoded */
            used += k;
        }
    }
    mask[0] = t->tag[1] == 't' ? 't' : t->tag[1] == 'h' ? 'h' : t->tag[1] == 'l' ? 'l' : 's';
    memcpy(mask + 1, "8mk", 4);
    icns_apply_mask8(d, end, mask, f);
    return XX_IMAGE_OK;
}

static xx_image_status icns_argb(const uint8_t *e, size_t len, const icns_type *t, xx_image *img)
{
    size_t count = (size_t)t->w * t->h, used = 4;
    static const int order[4] = {3, 0, 1, 2};
    xx_image_frame *f = xx_image_add_frame(img, t->w, t->h);
    if (!f) return XX_IMAGE_ERR_MEMORY;
    for (int c = 0; c < 4; ++c) {
        size_t k = icns_unrle(e + used, len - used, f->rgba + order[c], 4, count);
        if (!k) return XX_IMAGE_ERR_CORRUPT;
        used += k;
    }
    return XX_IMAGE_OK;
}

static xx_image_status icns_indexed(const uint8_t *e, size_t len, const icns_type *t, const uint8_t *d, size_t end, xx_image *img)
{
    size_t count = (size_t)t->w * t->h;
    unsigned bits = t->kind == ICNS_KIND_BW ? 1 : t->kind == ICNS_KIND_4 ? 4 : 8;
    size_t plane = (count * bits + 7) / 8;
    const uint8_t *mask = NULL;
    xx_image_frame *f;
    if (len < plane) return XX_IMAGE_ERR_CORRUPT;
    if (t->kind == ICNS_KIND_BW) {
        if (t->has_mask && len >= plane * 2) mask = e + plane;
    } else {
        mask = icns_bw_mask(d, end, t->w, t->h);
    }
    f = xx_image_add_frame(img, t->w, t->h);
    if (!f) return XX_IMAGE_ERR_MEMORY;
    for (size_t i = 0; i < count; ++i) {
        size_t bit = i * bits;
        uint32_t v = ((uint32_t)e[bit / 8] >> (8 - bits - (bit % 8))) & ((1U << bits) - 1);
        uint32_t rgb = bits == 1 ? (v ? 0x000000U : 0xFFFFFFU) : bits == 4 ? icns_pal4[v] : icns_pal8(v);
        uint8_t *p = f->rgba + i * 4;
        p[0] = (uint8_t)(rgb >> 16);
        p[1] = (uint8_t)(rgb >> 8);
        p[2] = (uint8_t)rgb;
        p[3] = mask ? (((mask[i / 8] >> (7 - i % 8)) & 1) ? 255 : 0) : 255;
    }
    return XX_IMAGE_OK;
}

static xx_image_status icns_png(const uint8_t *e, size_t len, const xx_image_load_options *o, xx_image *img)
{
    const xx_image_codec *png = xx_image_codec_find("png");
    xx_image inner;
    xx_image_status st;
    xx_image_load_options io = *o;
    if (!png) return XX_IMAGE_ERR_UNSUPPORTED;
    io.first_frame_only = true;
    io.skip_metadata = true;
    io.keep_source = false;
    st = xx_image_load_memory(e, len, png, &io, &inner);
    if (st == XX_IMAGE_OK) {
        const xx_image_frame *s = &inner.frames[0];
        xx_image_frame *f = xx_image_add_frame(img, s->width, s->height);
        if (f) memcpy(f->rgba, s->rgba, (size_t)s->width * s->height * 4);
        else st = XX_IMAGE_ERR_MEMORY;
    }
    xx_image_free(&inner);
    return st;
}

static int icns_probe(const uint8_t *d, size_t n)
{
    uint32_t len;
    if (n < 8 || memcmp(d, "icns", 4) != 0) return 0;
    len = xx_image_rd_u32be(d + 4);
    if (len < 8) return 0;
    if (n >= 16) {
        uint32_t l = xx_image_rd_u32be(d + 12);
        if (l < 8) return 0;
    }
    return 100;
}

static xx_image_status icns_load(const uint8_t *d, size_t n, const xx_image_load_options *o, xx_image *img)
{
    size_t end, pos = 8;
    uint32_t skipped_jp2 = 0, failed = 0, elements = 0;
    xx_image_status last = XX_IMAGE_OK;
    uint64_t budget = xx_image_codec_max_pixels(o), used = 0;
    if (!icns_probe(d, n)) return XX_IMAGE_ERR_FORMAT;
    end = xx_image_rd_u32be(d + 4);
    if (end > n) end = n; /* truncated file: decode what is there */
    while (pos + 8 <= end) {
        uint32_t l = xx_image_rd_u32be(d + pos + 4);
        const icns_type *t;
        const uint8_t *e;
        size_t len;
        xx_image_status st = XX_IMAGE_OK;
        size_t before = img->frame_count;
        if (l < 8 || l > end - pos) break;
        ++elements;
        t = icns_find(d + pos);
        e = d + pos + 8;
        len = l - 8;
        pos += l;
        if (!t || t->kind == ICNS_KIND_MASK8) continue;
        if (used + (uint64_t)t->w * t->h > budget) return XX_IMAGE_ERR_LIMIT;
        if (t->kind == ICNS_KIND_RGB) {
            st = icns_rgb(e, len, t, d, end, img);
        } else if (t->kind == ICNS_KIND_PNG) {
            if (len >= 8 && memcmp(e, "\x89PNG\r\n\x1a\n", 8) == 0) {
                st = icns_png(e, len, o, img);
            } else if (len >= 4 && memcmp(e, "ARGB", 4) == 0) {
                st = icns_argb(e, len, t, img);
            } else if ((len >= 12 && memcmp(e, "\0\0\0\x0cjP  ", 8) == 0) || (len >= 4 && memcmp(e, "\xff\x4f\xff\x51", 4) == 0)) {
                ++skipped_jp2;
                continue;
            } else {
                st = XX_IMAGE_ERR_UNSUPPORTED;
            }
        } else {
            st = icns_indexed(e, len, t, d, end, img);
        }
        if (img->frame_count > before) used += (uint64_t)img->frames[img->frame_count - 1].width * img->frames[img->frame_count - 1].height;
        if (st != XX_IMAGE_OK) {
            ++failed;
            last = st;
            if (st == XX_IMAGE_ERR_MEMORY) return st;
        }
        if (o->first_frame_only && img->frame_count > 0) break;
    }
    if (img->frame_count == 0) {
        if (skipped_jp2) return XX_IMAGE_ERR_UNSUPPORTED;
        return last != XX_IMAGE_OK ? last : XX_IMAGE_ERR_CORRUPT;
    }
    img->info.color_model = XX_IMAGE_COLOR_RGBA;
    img->info.channels = 4;
    img->info.bits_per_pixel = 32;
    img->info.bits_per_sample = 8;
    img->info.has_alpha = true;
    img->info.frame_count = (uint32_t)img->frame_count;
    XX_IMAGE_SET_STR(img->info.compression, "icns");
    if (!o->skip_metadata) {
        xx_image_add_prop_uint(img, "ICNS", "elements", elements);
        xx_image_add_prop_uint(img, "ICNS", "icons decoded", img->frame_count);
        if (skipped_jp2) xx_image_add_prop_uint(img, "ICNS", "JPEG2000 entries skipped", skipped_jp2);
        if (failed) xx_image_add_prop_uint(img, "ICNS", "entries failed", failed);
    }
    return XX_IMAGE_OK;
}

const xx_image_codec xx_image_codec_icns = {"icns", "Apple Icon Image", "icns", "image/icns",
                                            XX_IMAGE_CODEC_LOAD | XX_IMAGE_CODEC_MULTIFRAME | XX_IMAGE_CODEC_INFO,
                                            XX_FILE_TYPE_ICNS, icns_probe, icns_load, NULL};
