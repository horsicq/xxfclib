/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * Kodak Cineon V4.5, unsigned pixel- or channel-interleaved image samples.
 * Returns stored code values (no printing-density/log colour transform).
 */
#include "xxfclib/formats/image/xx_image_codec.h"
#include <string.h>

static uint32_t cin_u32(const uint8_t *p, bool le)
{
    return le ? xx_image_rd_u32le(p) : xx_image_rd_u32be(p);
}
static int cin_probe(const uint8_t *d, size_t n)
{
    bool le;
    if (n < 1024 || (xx_image_rd_u32be(d) != 0x802a5fd7U && xx_image_rd_u32le(d) != 0x802a5fd7U)) return 0;
    le = d[0] == 0xd7;
    return !memcmp(d + 24, "V4.5", 4) && d[192] <= 7 && d[193] >= 1 && d[193] <= 8 &&
           cin_u32(d + 4, le) >= 1024 && cin_u32(d + 200, le) && cin_u32(d + 204, le) ? 100 : 0;
}
static unsigned cin_sample(const uint8_t *p, size_t i, unsigned bits, unsigned packing, bool le)
{
    unsigned value;
    if (!packing) {
        size_t bit = i * bits;
        unsigned off = (unsigned)(bit % 32);
        uint32_t v = cin_u32(p + 4 * (bit / 32), le);
        if (off + bits <= 32) value = (v >> (32 - off - bits)) & ((1U << bits) - 1);
        else {
            unsigned tail = off + bits - 32;
            value = ((v << tail) | (cin_u32(p + 4 * (bit / 32 + 1), le) >> (32 - tail))) & ((1U << bits) - 1);
        }
    } else {
        unsigned cell = packing <= 2 ? 8 : packing <= 4 ? 16 : 32;
        unsigned per = cell / bits;
        size_t pos = (i / per) * (cell / 8);
        uint32_t v = cell == 8 ? p[pos] : cell == 16 ?
            (le ? xx_image_rd_u16le(p + pos) : xx_image_rd_u16be(p + pos)) : cin_u32(p + pos, le);
        unsigned shift = ((packing & 1) ? cell : per * bits) - bits * ((unsigned)(i % per) + 1);
        value = (v >> shift) & ((1U << bits) - 1);
    }
    return bits >= 8 ? value >> (bits - 8) : value * 255 / ((1U << bits) - 1);
}
static xx_image_status cin_load(const uint8_t *d, size_t n, const xx_image_load_options *o, xx_image *img)
{
    bool le;
    unsigned channels, bits, packing, interleave, orientation, sense, cell, per;
    uint32_t w, h, start, pad, endpad, ow, oh;
    uint64_t row, stride, plane, total, fields;
    xx_image_status st;
    xx_image_frame *f;
    if (!cin_probe(d, n)) return XX_IMAGE_ERR_FORMAT;
    le = d[0] == 0xd7; channels = d[193]; bits = d[198];
    w = cin_u32(d + 200, le); h = cin_u32(d + 204, le);
    st = xx_image_check_dimensions(w, h, o);
    if (st != XX_IMAGE_OK) return st;
    if ((uint64_t)w * h > UINT64_C(268435456)) return XX_IMAGE_ERR_LIMIT;
    if (channels != 1 && channels != 3 && channels != 4) return XX_IMAGE_ERR_UNSUPPORTED;
    if (bits != 1 && bits != 8 && bits != 10 && bits != 12 && bits != 16) return XX_IMAGE_ERR_UNSUPPORTED;
    for (unsigned c = 0; c < channels; ++c) {
        const uint8_t *p = d + 196 + c * 28;
        if (p[2] != bits || cin_u32(p + 4, le) != w || cin_u32(p + 8, le) != h) return XX_IMAGE_ERR_UNSUPPORTED;
        /* Universal R,G,B,A designators in channel order. Other metrics and
         * channel orders need an explicit colour interpretation. */
        if (p[0] || p[1] != c) return XX_IMAGE_ERR_UNSUPPORTED;
    }
    orientation = d[192]; interleave = d[680]; packing = d[681]; sense = d[683];
    if ((interleave != 0 && interleave != 2) || packing > 6 || d[682] || sense > 1) return XX_IMAGE_ERR_UNSUPPORTED;
    cell = packing <= 2 ? 8 : packing <= 4 ? 16 : 32;
    if (packing && bits > cell) return XX_IMAGE_ERR_UNSUPPORTED;
    per = packing ? cell / bits : 1;
    fields = (uint64_t)w * (interleave == 0 ? channels : 1);
    row = packing ? ((fields + per - 1) / per) * (cell / 8) : ((fields * bits + 31) / 32) * 4;
    pad = cin_u32(d + 684, le); endpad = cin_u32(d + 688, le);
    stride = row + pad; plane = stride * h + endpad;
    total = plane * (interleave == 2 ? channels : 1);
    start = cin_u32(d + 4, le);
    if (stride > SIZE_MAX || plane > SIZE_MAX || total > SIZE_MAX || !xx_image_in_range(n, start, (size_t)total)) return XX_IMAGE_ERR_CORRUPT;
    ow = orientation < 4 ? w : h; oh = orientation < 4 ? h : w;
    f = xx_image_add_frame(img, ow, oh);
    if (!f) return XX_IMAGE_ERR_MEMORY;
    for (uint32_t y = 0; y < h; ++y) {
        for (uint32_t x = 0; x < w; ++x) {
            uint32_t dx, dy;
            uint8_t *p, v[4] = {0, 0, 0, 255};
            if (orientation < 4) { dx = orientation & 1 ? w - 1 - x : x; dy = orientation & 2 ? h - 1 - y : y; }
            else { dx = orientation & 1 ? h - 1 - y : y; dy = orientation & 2 ? w - 1 - x : x; }
            p = f->rgba + ((size_t)dy * ow + dx) * 4;
            for (unsigned c = 0; c < channels; ++c) {
                const uint8_t *r = d + start + (size_t)y * (size_t)stride + (interleave == 2 ? (size_t)c * (size_t)plane : 0);
                unsigned value = cin_sample(r, interleave == 2 ? x : (size_t)x * channels + c, bits, packing, le);
                v[c] = (uint8_t)(sense && c < 3 ? 255 - value : value);
            }
            if (channels == 1) v[1] = v[2] = v[0];
            memcpy(p, v, 4);
        }
    }
    img->info.channels = channels; img->info.bits_per_sample = bits;
    img->info.bits_per_pixel = channels * bits; img->info.has_alpha = channels == 4;
    img->info.color_model = channels == 1 ? XX_IMAGE_COLOR_GRAY : channels == 4 ? XX_IMAGE_COLOR_RGBA : XX_IMAGE_COLOR_RGB;
    XX_IMAGE_SET_STR(img->info.compression, "none");
    XX_IMAGE_SET_STR(img->info.color_space, "Cineon code values");
    if (!o->skip_metadata) {
        xx_image_add_prop_uint(img, "Cineon", "orientation", orientation);
        xx_image_add_prop_uint(img, "Cineon", "packing", packing);
        xx_image_add_prop_uint(img, "Cineon", "interleave", interleave);
    }
    return XX_IMAGE_OK;
}

const xx_image_codec xx_image_codec_cineon = {"cineon", "Kodak Cineon", "cin;cineon", "image/x-cineon",
    XX_IMAGE_CODEC_LOAD | XX_IMAGE_CODEC_ALPHA | XX_IMAGE_CODEC_INFO, XX_FILE_TYPE_CINEON, cin_probe, cin_load, NULL};
