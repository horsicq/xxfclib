/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * IFF DEEP images (layout in xx_iff_deep_format.h) with 8-bit elements of
 * types 1..4 (R, G, B, alpha; other element types are skipped; no alpha
 * element = opaque).  Compression 0 (raw rows of pixels), 1 (RLE: signed
 * opcode n >= 0 copies n + 1 pixels, n < 0 repeats the next pixel -n + 1
 * times) and 5 (TVDC: per row and element a nibble stream; a non-zero table
 * entry is added to the running value and stored, a zero entry is followed
 * by a nibble giving a repeat count - 1 of the running value; every element
 * row restarts from 0 at a byte boundary).  Huffman and JPEG bodies return
 * XX_IMAGE_ERR_UNSUPPORTED.  Load only.
 */

#include "xxfclib/formats/image/xx_image_codec.h"
#include "xx_iff_deep_format.h"

#include <stdlib.h>
#include <string.h>

#define DEEP_MAX_EL 16U

static void deep_store(uint8_t *px, const int *map, unsigned nel, const uint8_t *src)
{
    unsigned k;
    for (k = 0; k < nel; ++k)
        if (map[k] >= 0) px[map[k]] = src[k];
}

static xx_image_status deep_load(const uint8_t *d, size_t n, const xx_image_load_options *o, xx_image *img)
{
    const uint8_t *g, *pel, *body, *tv;
    uint32_t glen, plen, blen, tlen, w, h, nel, k, x = 0, y = 0;
    unsigned comp;
    int map[DEEP_MAX_EL];
    bool alpha = false;
    xx_image_frame *f;
    xx_image_status st;
    size_t count, i, at = 0;
    if (!deep_header_ok(d, n)) return n < 28 ? XX_IMAGE_ERR_CORRUPT : XX_IMAGE_ERR_FORMAT;
    g = xx_iff_chunk(d, n, "DGBL", &glen);
    w = xx_image_rd_u16be(g);
    h = xx_image_rd_u16be(g + 2);
    comp = xx_image_rd_u16be(g + 4);
    pel = xx_iff_chunk(d, n, "DPEL", &plen);
    if (!pel || plen < 4) return XX_IMAGE_ERR_CORRUPT;
    nel = xx_image_rd_u32be(pel);
    if (nel < 1 || nel > DEEP_MAX_EL || plen < 4 + 4 * nel) return XX_IMAGE_ERR_CORRUPT;
    for (k = 0; k < nel; ++k) {
        unsigned type = xx_image_rd_u16be(pel + 4 + 4 * k), bits = xx_image_rd_u16be(pel + 6 + 4 * k);
        if (bits != 8) return XX_IMAGE_ERR_UNSUPPORTED;
        map[k] = (type >= 1 && type <= 4) ? (int)type - 1 : -1;
        if (type == 4) alpha = true;
    }
    if (comp != 0 && comp != 1 && comp != 5) return XX_IMAGE_ERR_UNSUPPORTED;
    st = xx_image_check_dimensions(w, h, o);
    if (st != XX_IMAGE_OK) return st;
    body = xx_iff_chunk(d, n, "DBOD", &blen);
    if (!body) return XX_IMAGE_ERR_CORRUPT;
    f = xx_image_add_frame(img, w, h);
    if (!f) return XX_IMAGE_ERR_MEMORY;
    count = (size_t)w * h;
    for (i = 0; i < count; ++i) f->rgba[i * 4 + 3] = alpha ? 0 : 255;
    if (comp == 0) {
        for (i = 0; i < count && (i + 1) * nel <= blen; ++i) deep_store(f->rgba + i * 4, map, nel, body + i * nel);
    } else if (comp == 1) {
        i = 0;
        while (i < count && at < blen) {
            int op = (int8_t)body[at++];
            size_t run = op >= 0 ? (size_t)op + 1U : (size_t)(-op) + 1U, r;
            if (op >= 0) {
                for (r = 0; r < run && i < count; ++r, ++i) {
                    if (at + nel > blen) {
                        i = count;
                        break;
                    }
                    deep_store(f->rgba + i * 4, map, nel, body + at);
                    at += nel;
                }
            } else {
                if (at + nel > blen) break;
                for (r = 0; r < run && i < count; ++r, ++i) deep_store(f->rgba + i * 4, map, nel, body + at);
                at += nel;
            }
        }
    } else {
        int16_t table[16];
        size_t nib = 0, nibs = (size_t)blen * 2U;
        unsigned plane = 0;
        uint8_t value = 0;
        tv = xx_iff_chunk(d, n, "TVDC", &tlen);
        if (!tv || tlen < 32) return XX_IMAGE_ERR_CORRUPT;
        for (k = 0; k < 16; ++k) table[k] = (int16_t)xx_image_rd_u16be(tv + 2 * k);
#define DEEP_NIB(q) (((q) & 1U) ? (body[(q) >> 1] & 15U) : (body[(q) >> 1] >> 4))
        while (nib < nibs) {
            int delta = table[DEEP_NIB(nib)];
            nib++;
            if (delta) {
                value = (uint8_t)(value + delta);
                if (map[plane] >= 0) f->rgba[((size_t)y * w + x) * 4 + (unsigned)map[plane]] = value;
                x++;
            } else {
                uint32_t rep, j;
                if (nib >= nibs) break;
                rep = DEEP_NIB(nib) + 1U;
                nib++;
                if (rep > w - x) rep = w - x;
                for (j = 0; j < rep; ++j, ++x)
                    if (map[plane] >= 0) f->rgba[((size_t)y * w + x) * 4 + (unsigned)map[plane]] = value;
            }
            if (x >= w) {
                x = 0;
                value = 0;
                nib = (nib + 1U) & ~(size_t)1U;
                if (++plane >= nel) {
                    plane = 0;
                    if (++y >= h) break;
                }
            }
        }
#undef DEEP_NIB
    }
    img->info.color_model = alpha ? XX_IMAGE_COLOR_RGBA : XX_IMAGE_COLOR_RGB;
    img->info.has_alpha = alpha;
    img->info.channels = nel;
    img->info.bits_per_sample = 8;
    img->info.bits_per_pixel = 8 * nel;
    img->info.is_compressed = comp != 0;
    XX_IMAGE_SET_STR(img->info.compression, comp == 0 ? "none" : comp == 1 ? "RLE" : "TVDC");
    if (!o->skip_metadata) {
        xx_image_add_prop_uint(img, "DEEP", "compression", comp);
        xx_image_add_prop_uint(img, "DEEP", "elements", nel);
    }
    return XX_IMAGE_OK;
}

const xx_image_codec xx_image_codec_iff_deep = {
    "iff_deep",
    "IFF DEEP image",
    "deep;dp",
    "image/x-iff-deep",
    XX_IMAGE_CODEC_LOAD | XX_IMAGE_CODEC_INFO,
    XX_FILE_TYPE_IFF_DEEP,
    deep_probe,
    deep_load,
    NULL
};
