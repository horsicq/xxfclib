/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * Aseprite file specification: flat normal raster layers and animation cels.
 */
#include "xxfclib/formats/image/xx_image_codec.h"
#include <stdlib.h>
#include <string.h>

#define AS_LAYERS 1024U
#define AS_CELLS 262144U
#define AS_WORK 268435456ULL
typedef struct as_layer { unsigned flags, opacity; } as_layer;
typedef struct as_cel {
    uint8_t *pixels;
    uint32_t w, h;
    int x, y;
    unsigned opacity, present, owned;
} as_cel;

static unsigned as_mul(unsigned a, unsigned b)
{
    unsigned t = a * b + 128;
    return (t + (t >> 8)) >> 8;
}
static void as_over(uint8_t *d, const uint8_t *s, unsigned opacity)
{
    unsigned a = as_mul(s[3], opacity), out = a + d[3] - as_mul(a, d[3]);
    if (!a) return;
    if (!d[3]) { memcpy(d, s, 3); d[3] = (uint8_t)a; return; }
    for (unsigned k = 0; k < 3; ++k) {
        /* Aseprite normal blend uses integer straight-alpha interpolation. */
        int v = d[k] + ((int)s[k] - d[k]) * (int)a / (int)out;
        d[k] = (uint8_t)v;
    }
    d[3] = (uint8_t)out;
}
static int as_probe(const uint8_t *d, size_t n)
{
    return n >= 128 && xx_image_rd_u16le(d + 4) == 0xa5e0 && xx_image_rd_u32le(d) >= 128 &&
           xx_image_rd_u16le(d + 6) && xx_image_rd_u16le(d + 8) && xx_image_rd_u16le(d + 10) &&
           (xx_image_rd_u16le(d + 12) == 8 || xx_image_rd_u16le(d + 12) == 16 || xx_image_rd_u16le(d + 12) == 32) ? 100 : 0;
}
static xx_image_status as_load(const uint8_t *d, size_t n, const xx_image_load_options *o, xx_image *img)
{
    as_layer layers[AS_LAYERS];
    as_cel *cels = NULL;
    uint32_t palette[256] = {0};
    unsigned palette_valid[256] = {0};
    uint32_t frames, decode_frames, w, h, depth, count_layers = 0, flags, transparent;
    size_t pos = 128, slots = 0;
    uint64_t work = 0, storage = 0;
    bool compressed = false;
    bool modern_palette = false;
    xx_image_status st = XX_IMAGE_ERR_CORRUPT;
    if (!as_probe(d, n)) return XX_IMAGE_ERR_FORMAT;
    if (xx_image_rd_u32le(d) != n) return XX_IMAGE_ERR_CORRUPT;
    frames = xx_image_rd_u16le(d + 6); w = xx_image_rd_u16le(d + 8); h = xx_image_rd_u16le(d + 10);
    decode_frames = o && o->first_frame_only ? 1 : frames;
    depth = xx_image_rd_u16le(d + 12); flags = xx_image_rd_u32le(d + 14); transparent = d[28];
    if (flags & ~7U) return XX_IMAGE_ERR_UNSUPPORTED;
    st = xx_image_check_dimensions(w, h, o);
    if (st != XX_IMAGE_OK) return st;
    if (decode_frames > 256 || (uint64_t)w * h * decode_frames > AS_WORK / 4) return XX_IMAGE_ERR_LIMIT;
    /* A fixed bounded table permits linked cels without expanding duplicates. */
    slots = (size_t)decode_frames * AS_LAYERS;
    if (slots > AS_CELLS) return XX_IMAGE_ERR_LIMIT;
    cels = (as_cel *)calloc(slots, sizeof(*cels));
    if (!cels) return XX_IMAGE_ERR_MEMORY;
    st = XX_IMAGE_ERR_CORRUPT;
    for (uint32_t fi = 0; fi < decode_frames; ++fi) {
        size_t end;
        uint32_t chunks, fsize, duration;
        if (!xx_image_in_range(n, pos, 16)) goto done;
        fsize = xx_image_rd_u32le(d + pos);
        if (fsize < 16 || !xx_image_in_range(n, pos, fsize) || xx_image_rd_u16le(d + pos + 4) != 0xf1fa) goto done;
        chunks = xx_image_rd_u32le(d + pos + 12);
        if (!chunks) chunks = xx_image_rd_u16le(d + pos + 6);
        duration = xx_image_rd_u16le(d + pos + 8);
        if (!duration) duration = xx_image_rd_u16le(d + 18);
        if (chunks > 65536 || (work += chunks) > AS_WORK) { st = XX_IMAGE_ERR_LIMIT; goto done; }
        end = pos + fsize; pos += 16;
        for (uint32_t ci = 0; ci < chunks; ++ci) {
            uint32_t len; unsigned type; size_t q, ce;
            if (!xx_image_in_range(end, pos, 6)) goto done;
            len = xx_image_rd_u32le(d + pos); type = xx_image_rd_u16le(d + pos + 4);
            if (len < 6 || !xx_image_in_range(end, pos, len)) goto done;
            q = pos + 6; ce = pos + len;
            if (type == 0x2004) {
                unsigned lf, kind, child, blend, names;
                if (fi || ce - q < 18 || count_layers == AS_LAYERS) goto unsupported;
                lf = xx_image_rd_u16le(d + q); kind = xx_image_rd_u16le(d + q + 2);
                child = xx_image_rd_u16le(d + q + 4); blend = xx_image_rd_u16le(d + q + 10);
                names = xx_image_rd_u16le(d + q + 16);
                if (kind || child || blend || (lf & ~127U) || (lf & 64U)) goto unsupported;
                if (ce - q != 18U + names + ((flags & 4U) ? 16U : 0U)) goto done;
                layers[count_layers].flags = lf;
                layers[count_layers++].opacity = (flags & 1U) ? d[q + 12] : 255;
            } else if (type == 0x2005) {
                unsigned li, kind; as_cel *c; size_t bytes;
                if (ce - q < 16) goto done;
                li = xx_image_rd_u16le(d + q); kind = xx_image_rd_u16le(d + q + 7);
                if (li >= count_layers) goto done;
                c = cels + (size_t)fi * AS_LAYERS + li;
                if (c->present) goto done;
                if (xx_image_rd_u16le(d + q + 9)) goto unsupported; /* cel z-index */
                c->x = (int16_t)xx_image_rd_u16le(d + q + 2); c->y = (int16_t)xx_image_rd_u16le(d + q + 4);
                c->opacity = d[q + 6]; c->present = 1;
                if (kind == 1) {
                    unsigned link; as_cel *src;
                    if (ce - q != 18) goto done;
                    link = xx_image_rd_u16le(d + q + 16);
                    if (link >= fi) goto done;
                    src = cels + (size_t)link * AS_LAYERS + li;
                    if (!src->present || !src->pixels) goto done;
                    c->pixels = src->pixels; c->w = src->w; c->h = src->h;
                } else if (kind == 0 || kind == 2) {
                    size_t got = 0;
                    if (ce - q < 20) goto done;
                    c->w = xx_image_rd_u16le(d + q + 16); c->h = xx_image_rd_u16le(d + q + 18);
                    if (!c->w || !c->h) goto done;
                    if ((uint64_t)c->w * c->h > xx_image_codec_max_pixels(o)) { st = XX_IMAGE_ERR_LIMIT; goto done; }
                    bytes = (size_t)c->w * c->h * (depth / 8);
                    if ((storage += bytes) > AS_WORK) { st = XX_IMAGE_ERR_LIMIT; goto done; }
                    c->owned = 1;
                    if (kind == 0) {
                        if (ce - q - 20 != bytes) goto done;
                        c->pixels = (uint8_t *)malloc(bytes);
                        if (!c->pixels) { st = XX_IMAGE_ERR_MEMORY; goto done; }
                        memcpy(c->pixels, d + q + 20, bytes);
                    } else {
                        compressed = true;
                        st = xx_image_zlib_inflate(d + q + 20, ce - q - 20, bytes, bytes, &c->pixels, &got);
                        if (st != XX_IMAGE_OK) goto done;
                        if (got != bytes) { free(c->pixels); c->pixels = NULL; st = XX_IMAGE_ERR_CORRUPT; goto done; }
                    }
                    st = XX_IMAGE_ERR_CORRUPT;
                } else goto unsupported;
            } else if (type == 0x2019) {
                uint32_t total, first, last;
                if (ce - q < 20) goto done;
                total = xx_image_rd_u32le(d + q); first = xx_image_rd_u32le(d + q + 4); last = xx_image_rd_u32le(d + q + 8); q += 20;
                if (!total || total > 256 || first > last || last >= total) goto done;
                if (!modern_palette) {
                    memset(palette, 0, sizeof(palette));
                    memset(palette_valid, 0, sizeof(palette_valid));
                    modern_palette = true;
                }
                for (uint32_t i = first; i <= last; ++i) {
                    unsigned pf;
                    if (ce - q < 6) goto done;
                    pf = xx_image_rd_u16le(d + q); palette[i] = xx_image_get_rgba(d + q + 2); palette_valid[i] = 1; q += 6;
                    if (pf & ~1U) goto unsupported;
                    if (pf & 1U) { unsigned l; if (ce - q < 2) goto done; l = xx_image_rd_u16le(d + q); q += 2; if (l > ce - q) goto done; q += l; }
                }
                if (q != ce) goto done;
            } else if (type == 0x0004 || type == 0x0011) {
                unsigned packets, index = 0;
                if (ce - q < 2) goto done;
                packets = xx_image_rd_u16le(d + q); q += 2;
                for (unsigned p = 0; p < packets; ++p) {
                    unsigned num;
                    if (ce - q < 2) goto done;
                    index += d[q++]; num = d[q++]; if (!num) num = 256;
                    if (index + num > 256 || ce - q < num * 3U) goto done;
                    for (unsigned k = 0; k < num; ++k) {
                        unsigned r = d[q++], g = d[q++], b = d[q++];
                        if (type == 0x0011) { if ((r | g | b) > 63) goto done; r = (r << 2) | (r >> 4); g = (g << 2) | (g >> 4); b = (b << 2) | (b >> 4); }
                        if (!modern_palette) { palette[index] = (r << 24) | (g << 16) | (b << 8) | 255U; palette_valid[index] = 1; }
                        ++index;
                    }
                }
                if (q != ce) goto done;
            } else if (type == 0x2006 || type == 0x2007 || type == 0x2023) goto unsupported;
            /* Profiles/tags/slices/user data do not change raster rendering. */
            else if (type != 0x2008 && type != 0x2016 && type != 0x2017 && type != 0x2018 && type != 0x2020 && type != 0x2022) goto unsupported;
            pos = ce;
        }
        if (pos != end || !count_layers) goto done;
        {
            xx_image_frame *f = xx_image_add_frame(img, w, h);
            if (!f) { st = XX_IMAGE_ERR_MEMORY; goto done; }
            f->delay_ms = duration;
            f->blend = 1; /* the flattened canvas of this frame: replaces the previous one */
            for (unsigned li = 0; li < count_layers; ++li) {
                as_cel *c = cels + (size_t)fi * AS_LAYERS + li;
                unsigned opacity = as_mul(layers[li].opacity, c->opacity);
                if (!c->present || !(layers[li].flags & 1U) || !opacity) continue;
                if ((work += (uint64_t)c->w * c->h) > AS_WORK) { st = XX_IMAGE_ERR_LIMIT; goto done; }
                for (uint32_t y = 0; y < c->h; ++y) for (uint32_t x = 0; x < c->w; ++x) {
                    int dx = c->x + (int)x, dy = c->y + (int)y;
                    const uint8_t *s = c->pixels + ((size_t)y * c->w + x) * (depth / 8);
                    uint8_t pixel[4];
                    if (dx < 0 || dy < 0 || (unsigned)dx >= w || (unsigned)dy >= h) continue;
                    if (depth == 32) memcpy(pixel, s, 4);
                    else if (depth == 16) { pixel[0] = pixel[1] = pixel[2] = s[0]; pixel[3] = s[1]; }
                    else { if (!palette_valid[*s]) goto unsupported; xx_image_put_rgba(pixel, palette[*s]); if (*s == transparent && !(layers[li].flags & 8U)) pixel[3] = 0; }
                    as_over(f->rgba + ((size_t)dy * w + dx) * 4, pixel, opacity);
                }
            }
        }
    }
    if (decode_frames == frames && pos != n) goto done;
    img->info.color_model = depth == 8 ? XX_IMAGE_COLOR_INDEXED : depth == 16 ? XX_IMAGE_COLOR_GRAY_ALPHA : XX_IMAGE_COLOR_RGBA;
    img->info.channels = depth / 8; img->info.bits_per_sample = 8; img->info.bits_per_pixel = depth;
    img->info.has_alpha = true; img->info.is_animated = frames > 1; img->info.frame_count = frames; img->info.layer_count = count_layers;
    img->info.is_compressed = compressed;
    if (depth == 8) {
        memcpy(img->palette, palette, sizeof(palette));
        for (unsigned i = 0; i < 256; ++i) if (palette_valid[i]) img->palette_count = i + 1;
        img->info.palette_entries = img->palette_count;
    }
    XX_IMAGE_SET_STR(img->info.compression, "raw/zlib"); st = XX_IMAGE_OK;
    goto done;
unsupported:
    st = XX_IMAGE_ERR_UNSUPPORTED;
done:
    for (size_t i = 0; i < slots; ++i) if (cels[i].owned) free(cels[i].pixels);
    free(cels);
    return st;
}

const xx_image_codec xx_image_codec_aseprite = {"aseprite", "Aseprite", "aseprite;ase", "image/x-aseprite",
    XX_IMAGE_CODEC_LOAD | XX_IMAGE_CODEC_ALPHA | XX_IMAGE_CODEC_MULTIFRAME | XX_IMAGE_CODEC_INFO,
    XX_FILE_TYPE_ASEPRITE, as_probe, as_load, NULL};
