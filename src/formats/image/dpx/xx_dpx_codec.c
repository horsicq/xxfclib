/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * SMPTE 268 DPX: unsigned RGB(A), ABGR, luminance and component elements.
 * Stored code values are returned without a log/transfer-function conversion.
 */
#include "xxfclib/formats/image/xx_image_codec.h"
#include <string.h>

typedef struct dpx_element {
    size_t start, stride;
    unsigned descriptor, depth, packing, channels;
} dpx_element;

static uint32_t dpx_u32(const uint8_t *p, bool le)
{
    return le ? xx_image_rd_u32le(p) : xx_image_rd_u32be(p);
}
static unsigned dpx_u16(const uint8_t *p, bool le)
{
    return le ? xx_image_rd_u16le(p) : xx_image_rd_u16be(p);
}
static int dpx_probe(const uint8_t *d, size_t n)
{
    bool le;
    if (n < 1664 || (memcmp(d, "SDPX", 4) && memcmp(d, "XPDS", 4))) return 0;
    le = d[0] == 'X';
    return dpx_u16(d + 768, le) <= 7 && dpx_u16(d + 770, le) >= 1 &&
           dpx_u16(d + 770, le) <= 8 && dpx_u32(d + 772, le) && dpx_u32(d + 776, le) &&
           dpx_u32(d + 4, le) >= 1664 ? 100 : 0;
}

/* Packed samples are a stream of MSB-first fields in endian-ordered words. */
static unsigned dpx_sample(const uint8_t *p, size_t i, const dpx_element *e, bool le)
{
    unsigned b = e->depth;
    if (b == 8) return p[i];
    if (b == 16) return dpx_u16(p + 2 * i, le) >> 8;
    if (b == 10 && e->packing) {
        uint32_t v = dpx_u32(p + 4 * (i / 3), le);
        unsigned shift = (e->packing == 1 ? 22 : 20) - 10 * (unsigned)(i % 3);
        return (v >> (shift + 2)) & 255;
    }
    if (b == 12 && e->packing) {
        unsigned v = dpx_u16(p + 2 * i, le);
        return (v >> (e->packing == 1 ? 8 : 4)) & 255;
    }
    {
        size_t bit = i * b, word = bit / 32;
        unsigned offset = (unsigned)(bit % 32), value;
        uint32_t a = dpx_u32(p + word * 4, le);
        if (offset + b <= 32) value = (a >> (32 - offset - b)) & ((1U << b) - 1);
        else {
            unsigned tail = offset + b - 32;
            uint32_t z = dpx_u32(p + (word + 1) * 4, le);
            value = ((a << tail) | (z >> (32 - tail))) & ((1U << b) - 1);
        }
        return b == 1 ? value * 255 : value >> (b - 8);
    }
}

static xx_image_status dpx_load(const uint8_t *d, size_t n, const xx_image_load_options *o, xx_image *img)
{
    bool le, alpha = false, color = false;
    unsigned orientation, count, channels = 0, depth = 0, seen = 0;
    uint32_t w, h, ow, oh, image_offset;
    dpx_element elements[8];
    xx_image_frame *f;
    xx_image_status st;
    if (!dpx_probe(d, n)) return XX_IMAGE_ERR_FORMAT;
    le = d[0] == 'X';
    w = dpx_u32(d + 772, le); h = dpx_u32(d + 776, le);
    st = xx_image_check_dimensions(w, h, o);
    if (st != XX_IMAGE_OK) return st;
    if ((uint64_t)w * h > UINT64_C(268435456)) return XX_IMAGE_ERR_LIMIT;
    orientation = dpx_u16(d + 768, le); count = dpx_u16(d + 770, le);
    image_offset = dpx_u32(d + 4, le);
    if (image_offset > n) return XX_IMAGE_ERR_CORRUPT;
    for (unsigned j = 0; j < count; ++j) {
        const uint8_t *p = d + 780 + 72 * j;
        dpx_element *e = elements + j;
        uint64_t fields, row, stride, total;
        uint32_t pad = dpx_u32(p + 32, le), endpad = dpx_u32(p + 36, le);
        e->descriptor = p[20]; e->depth = p[23]; e->packing = dpx_u16(p + 24, le);
        if (dpx_u32(p, le) || dpx_u16(p + 26, le)) return XX_IMAGE_ERR_UNSUPPORTED;
        if (e->descriptor >= 1 && e->descriptor <= 4) {
            unsigned bit = 1U << (e->descriptor - 1);
            if (seen & bit) return XX_IMAGE_ERR_UNSUPPORTED;
            seen |= bit; e->channels = 1;
            if (e->descriptor == 4) alpha = true; else color = true;
        } else if (count == 1 && (e->descriptor == 6 || e->descriptor == 8)) e->channels = 1;
        else if (count == 1 && e->descriptor >= 50 && e->descriptor <= 52) {
            e->channels = e->descriptor == 50 ? 3 : 4; color = true;
            alpha = e->channels == 4;
        } else return XX_IMAGE_ERR_UNSUPPORTED;
        if ((e->depth != 1 && e->depth != 8 && e->depth != 10 && e->depth != 12 && e->depth != 16) || e->packing > 2)
            return XX_IMAGE_ERR_UNSUPPORTED;
        fields = (uint64_t)w * e->channels;
        if (e->depth == 8) row = (fields + 3) & ~UINT64_C(3);
        else if (e->depth == 16 || (e->depth == 12 && e->packing)) row = fields * 2;
        else if (e->depth == 10 && e->packing) row = ((fields + 2) / 3) * 4;
        else row = ((fields * e->depth + 31) / 32) * 4;
        row = (row + 3) & ~UINT64_C(3);
        /* 0xffffffff is DPX's undefined padding sentinel. */
        if (pad == UINT32_MAX) pad = 0;
        if (endpad == UINT32_MAX) endpad = 0;
        stride = row + pad; total = stride * h + endpad;
        e->start = dpx_u32(p + 28, le);
        if (!e->start || e->start == UINT32_MAX) e->start = image_offset;
        if (e->start < image_offset || stride > SIZE_MAX || total > SIZE_MAX ||
            !xx_image_in_range(n, e->start, (size_t)total)) return XX_IMAGE_ERR_CORRUPT;
        e->stride = (size_t)stride;
        channels += e->channels;
        if (e->depth > depth) depth = e->depth;
    }
    if (count > 1 && (seen & 7) != 7) return XX_IMAGE_ERR_UNSUPPORTED;
    ow = orientation < 4 ? w : h; oh = orientation < 4 ? h : w;
    f = xx_image_add_frame(img, ow, oh);
    if (!f) return XX_IMAGE_ERR_MEMORY;
    for (size_t i = 0; i < (size_t)ow * oh; ++i) f->rgba[4 * i + 3] = 255;
    for (unsigned j = 0; j < count; ++j) {
        const dpx_element *e = elements + j;
        for (uint32_t y = 0; y < h; ++y) {
            const uint8_t *row = d + e->start + (size_t)y * e->stride;
            for (uint32_t x = 0; x < w; ++x) {
                uint32_t dx, dy;
                uint8_t v[4], *p;
                if (orientation < 4) { dx = orientation & 1 ? w - 1 - x : x; dy = orientation & 2 ? h - 1 - y : y; }
                else { dx = orientation & 1 ? h - 1 - y : y; dy = orientation & 2 ? w - 1 - x : x; }
                p = f->rgba + ((size_t)dy * ow + dx) * 4;
                for (unsigned c = 0; c < e->channels; ++c) v[c] = (uint8_t)dpx_sample(row, (size_t)x * e->channels + c, e, le);
                if (e->descriptor >= 1 && e->descriptor <= 4) p[e->descriptor - 1] = v[0];
                else if (e->channels == 1) p[0] = p[1] = p[2] = v[0];
                else if (e->descriptor == 52) { p[0] = v[3]; p[1] = v[2]; p[2] = v[1]; p[3] = v[0]; }
                else { memcpy(p, v, e->channels); }
            }
        }
    }
    img->info.channels = channels; img->info.bits_per_sample = depth;
    img->info.bits_per_pixel = channels * depth; img->info.has_alpha = alpha;
    img->info.color_model = alpha ? XX_IMAGE_COLOR_RGBA : color ? XX_IMAGE_COLOR_RGB : XX_IMAGE_COLOR_GRAY;
    XX_IMAGE_SET_STR(img->info.compression, "none");
    if (!o->skip_metadata) {
        xx_image_add_prop_uint(img, "DPX", "orientation", orientation);
        xx_image_add_prop_uint(img, "DPX", "elements", count);
        xx_image_add_prop_uint(img, "DPX", "transfer", d[801]);
        xx_image_add_prop_textn(img, "DPX", "version", (const char *)d + 8, 8);
    }
    return XX_IMAGE_OK;
}

const xx_image_codec xx_image_codec_dpx = {"dpx", "Digital Picture Exchange", "dpx", "image/x-dpx",
    XX_IMAGE_CODEC_LOAD | XX_IMAGE_CODEC_ALPHA | XX_IMAGE_CODEC_INFO, XX_FILE_TYPE_DPX, dpx_probe, dpx_load, NULL};
