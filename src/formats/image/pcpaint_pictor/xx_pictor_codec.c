/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * PC Paint / Pictor pictures (header in xx_pcpaint_pictor_format.h).  The
 * decoding rules follow the documented format as FFmpeg's pictor decoder
 * implements it (written here independently):
 *  - palette type 1: one byte selecting a CGA mode 4/5 palette (4 colours);
 *    2: CGA colour numbers; 3: EGA colour numbers (0..63, rgbRGB);
 *    4 / 5: 6-bit VGA triplets; else the default palette for the depth
 *    (2 colours black/white, 4 CGA mode 4, 16 CGA).  Unset entries are
 *    transparent black.
 *  - blocks: u16 block size, u16 unpacked size (ignored), u8 run marker,
 *    then bytes; marker, n (0: u16 n), value repeats value n times.  Values
 *    fill planes one after another (bits_per_plane bits, MSB first, each plane
 *    shifted to its position in the pixel index); rows run bottom-up.
 *  - block count 0: raw bottom-up rows of width bytes.
 * Load only.
 */

#include "xxfclib/formats/image/xx_image_codec.h"
#include "xx_pcpaint_pictor_format.h"

#include <stdlib.h>
#include <string.h>

static const uint32_t pic_cga[16] = {
    0x000000, 0x0000AA, 0x00AA00, 0x00AAAA, 0xAA0000, 0xAA00AA, 0xAA5500, 0xAAAAAA,
    0x555555, 0x5555FF, 0x55FF55, 0x55FFFF, 0xFF5555, 0xFF55FF, 0xFFFF55, 0xFFFFFF,
};

static const uint8_t pic_cga45[6][4] = {
    {0, 3, 5, 7}, {0, 2, 4, 6}, {0, 3, 4, 7}, {0, 11, 13, 15}, {0, 10, 12, 14}, {0, 11, 12, 15}, /* CGA mode 5: cyan, red, white */
};

/* EGA colour number rgbRGB -> 0xRRGGBB */
static uint32_t pic_ega(unsigned c)
{
    unsigned r = ((c & 4U) ? 0xAAU : 0) + ((c & 32U) ? 0x55U : 0);
    unsigned g = ((c & 2U) ? 0xAAU : 0) + ((c & 16U) ? 0x55U : 0);
    unsigned b = ((c & 1U) ? 0xAAU : 0) + ((c & 8U) ? 0x55U : 0);
    return (r << 16) | (g << 8) | b;
}

typedef struct pic_state {
    uint8_t *idx;
    uint32_t w, h;
    int x, y, plane, planes, bits;
} pic_state;

/* bits_per_plane < 8: returns false once every plane is filled */
static bool pic_set(pic_state *s, unsigned value, uint32_t run)
{
    int shift = s->plane * s->bits;
    unsigned mask = ((1U << s->bits) - 1U) << shift;
    value <<= shift;
    while (run > 0) {
        int j;
        for (j = 8 - s->bits; j >= 0; j -= s->bits) {
            s->idx[(size_t)s->y * s->w + (size_t)s->x] |= (uint8_t)((value >> j) & mask);
            s->x += 1;
            if ((uint32_t)s->x == s->w) {
                s->x = 0;
                s->y -= 1;
                if (s->y < 0) {
                    s->y = (int)s->h - 1;
                    s->plane += 1;
                    if (s->plane >= s->planes) return false;
                    value <<= s->bits;
                    mask <<= s->bits;
                }
            }
        }
        run--;
    }
    return true;
}

/* 8 bits per plane: returns false when the bottom-up fill passed row 0 */
static bool pic_set8(pic_state *s, unsigned value, uint32_t run)
{
    while (run > 0) {
        uint8_t *row = s->idx + (size_t)s->y * s->w;
        if ((uint32_t)s->x + run >= s->w) {
            uint32_t k = s->w - (uint32_t)s->x;
            memset(row + s->x, (int)value, k);
            run -= k;
            s->x = 0;
            s->y -= 1;
            if (s->y < 0) return false;
        } else {
            memset(row + s->x, (int)value, run);
            s->x += (int)run;
            return true;
        }
    }
    return true;
}

static xx_image_status pic_load(const uint8_t *d, size_t n, const xx_image_load_options *o, xx_image *img)
{
    uint32_t w, h, pal[256];
    unsigned bits, planes, etype, esize, npal = 0, i;
    size_t at, count;
    pic_state s;
    xx_image_frame *f;
    xx_image_status st;
    if (!pic_header_ok(d, n)) return n < 17 ? XX_IMAGE_ERR_CORRUPT : XX_IMAGE_ERR_FORMAT;
    w = xx_image_rd_u16le(d + 2);
    h = xx_image_rd_u16le(d + 4);
    bits = d[10] & 15U;
    planes = (d[10] >> 4) + 1U;
    etype = xx_image_rd_u16le(d + 13);
    esize = xx_image_rd_u16le(d + 15);
    st = xx_image_check_dimensions(w, h, o);
    if (st != XX_IMAGE_OK) return st;
    memset(pal, 0, sizeof(pal));
    at = 17;
    if (etype == 1 && esize > 1 && d[at] < 6) {
        for (i = 0; i < 4; ++i) pal[i] = 0xFF000000U | pic_cga[pic_cga45[d[at]][i]];
        npal = 4;
    } else if (etype == 2) {
        npal = esize < 16 ? esize : 16;
        for (i = 0; i < npal; ++i) pal[i] = 0xFF000000U | pic_cga[d[at + i] > 15 ? 15 : d[at + i]];
    } else if (etype == 3) {
        npal = esize < 16 ? esize : 16;
        for (i = 0; i < npal; ++i) pal[i] = 0xFF000000U | pic_ega(d[at + i] > 63 ? 63 : d[at + i]);
    } else if (etype == 4 || etype == 5) {
        npal = esize / 3 < 256 ? esize / 3 : 256;
        for (i = 0; i < npal; ++i) {
            uint32_t v = ((uint32_t)d[at + i * 3] << 16) | ((uint32_t)d[at + i * 3 + 1] << 8) | d[at + i * 3 + 2];
            v <<= 2;
            v |= 0xFF000000U | ((v >> 6) & 0x30303U);
            pal[i] = v;
        }
    } else if (bits * planes == 1) {
        pal[0] = 0xFF000000U;
        pal[1] = 0xFFFFFFFFU;
        npal = 2;
    } else if (bits * planes == 2) {
        for (i = 0; i < 4; ++i) pal[i] = 0xFF000000U | pic_cga[pic_cga45[0][i]];
        npal = 4;
    } else {
        for (i = 0; i < 16; ++i) pal[i] = 0xFF000000U | pic_cga[i];
        npal = 16;
    }
    at += esize;
    count = (size_t)w * h;
    s.idx = (uint8_t *)calloc(count, 1);
    if (!s.idx) return XX_IMAGE_ERR_MEMORY;
    s.w = w;
    s.h = h;
    s.x = 0;
    s.y = (int)h - 1;
    s.plane = 0;
    s.planes = (int)planes;
    s.bits = (int)bits;
    if (xx_image_rd_u16le(d + at)) {
        unsigned val = 0;
        bool more = true;
        at += 2;
        while (more && n - at >= 6) {
            size_t left = n - at, bsize = xx_image_rd_u16le(d + at), stop = left - (bsize < left ? bsize : left);
            unsigned marker = d[at + 4];
            at += 5;
            while (s.plane < s.planes && n - at > stop) {
                uint32_t run = 1;
                val = d[at++];
                if (val == marker) {
                    if (at >= n) break;
                    run = d[at++];
                    if (run == 0) {
                        if (at + 2 > n) break;
                        run = xx_image_rd_u16le(d + at);
                        at += 2;
                    }
                    if (at >= n) break;
                    val = d[at++];
                }
                if (bits == 8) {
                    if (!pic_set8(&s, val, run)) {
                        more = false;
                        break;
                    }
                } else if (!pic_set(&s, val, run)) {
                    more = false;
                    break;
                }
            }
        }
        if (more && s.plane < s.planes - 1) {
            free(s.idx);
            return XX_IMAGE_ERR_CORRUPT;
        }
        if (more && s.plane < s.planes && (uint32_t)s.x < w) {
            uint32_t run = (uint32_t)(s.y + 1) * w - (uint32_t)s.x;
            if (bits == 8) pic_set8(&s, val, run);
            else pic_set(&s, val, run / (8U / bits));
        }
    } else {
        int y = (int)h - 1;
        at += 2;
        while (y >= 0 && at < n) {
            size_t k = n - at < w ? n - at : w;
            memcpy(s.idx + (size_t)y * w, d + at, k);
            at += w;
            y--;
        }
    }
    f = xx_image_add_frame(img, w, h);
    if (!f) {
        free(s.idx);
        return XX_IMAGE_ERR_MEMORY;
    }
    for (i = 0; i < count; ++i) {
        uint32_t c = pal[s.idx[i]];
        f->rgba[i * 4] = (uint8_t)(c >> 16);
        f->rgba[i * 4 + 1] = (uint8_t)(c >> 8);
        f->rgba[i * 4 + 2] = (uint8_t)c;
        f->rgba[i * 4 + 3] = (uint8_t)(c >> 24);
    }
    free(s.idx);
    for (i = 0; i < 256; ++i) img->palette[i] = (pal[i] << 8) | (pal[i] >> 24);
    img->palette_count = npal ? npal : 1;
    img->info.color_model = XX_IMAGE_COLOR_INDEXED;
    img->info.channels = 1;
    img->info.bits_per_sample = bits;
    img->info.bits_per_pixel = bits * planes;
    img->info.palette_entries = npal;
    img->info.is_compressed = xx_image_rd_u16le(d + 17 + esize) != 0;
    XX_IMAGE_SET_STR(img->info.compression, img->info.is_compressed ? "RLE" : "none");
    if (!o->skip_metadata) {
        xx_image_add_prop_uint(img, "Pictor", "planes", planes);
        xx_image_add_prop_uint(img, "Pictor", "bits per plane", bits);
        xx_image_add_prop_uint(img, "Pictor", "video mode", d[12]);
        xx_image_add_prop_uint(img, "Pictor", "palette type", etype);
        xx_image_add_prop_uint(img, "Pictor", "x offset", xx_image_rd_u16le(d + 6));
        xx_image_add_prop_uint(img, "Pictor", "y offset", xx_image_rd_u16le(d + 8));
    }
    return XX_IMAGE_OK;
}

const xx_image_codec xx_image_codec_pictor = {
    "pictor",
    "PC Paint / Pictor",
    "pic;clp",
    "image/x-pictor",
    XX_IMAGE_CODEC_LOAD | XX_IMAGE_CODEC_INFO,
    XX_FILE_TYPE_PCPAINT_PICTOR,
    pic_probe,
    pic_load,
    NULL
};
