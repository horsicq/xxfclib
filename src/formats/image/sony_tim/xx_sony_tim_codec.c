/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * PlayStation TIM v0. Rectangle/block validation follows xx_sony_tim.c.
 * Each CLUT row is an alternative colourway, exposed as a frame. STP is
 * a hardware blend-mode selector, not standalone coverage; only word 0 is
 * transparent. Nonzero colours are opaque without an external blend mode.
 */
#include "xxfclib/formats/image/xx_image_codec.h"

static int tim_probe(const uint8_t *d, size_t n)
{
    uint32_t flags;
    if (n < 20 || xx_image_rd_u32le(d) != 16) return 0;
    flags = xx_image_rd_u32le(d + 4);
    return !(flags & ~15U) && (flags & 7) <= 3 &&
        (((flags & 7) < 2) == !!(flags & 8)) &&
        xx_image_rd_u32le(d + 8) >= 12 && xx_image_rd_u16le(d + 16) &&
        xx_image_rd_u16le(d + 18) ? 95 : 0;
}

static void tim_color(uint8_t *p, uint16_t v)
{
    unsigned r = v & 31, g = (v >> 5) & 31, b = (v >> 10) & 31;
    p[0] = (uint8_t)((r << 3) | (r >> 2));
    p[1] = (uint8_t)((g << 3) | (g >> 2));
    p[2] = (uint8_t)((b << 3) | (b >> 2));
    p[3] = v ? 255 : 0;
}

static xx_image_status tim_load(const uint8_t *d, size_t n, const xx_image_load_options *o, xx_image *img)
{
    uint32_t flags, mode, palettes = 1, colors = 0, words, h, w;
    size_t pos = 8, clut = 0, pixels, stride;
    xx_image_status st;
    if (!tim_probe(d, n)) return XX_IMAGE_ERR_FORMAT;
    flags = xx_image_rd_u32le(d + 4);
    mode = flags & 7;
    if (flags & 8) {
        uint32_t size = xx_image_rd_u32le(d + pos);
        uint32_t x = xx_image_rd_u16le(d + pos + 4), y = xx_image_rd_u16le(d + pos + 6);
        colors = xx_image_rd_u16le(d + pos + 8);
        palettes = xx_image_rd_u16le(d + pos + 10);
        if (colors != (mode == 0 ? 16U : 256U) || !palettes || x + colors > 1024 || y + palettes > 512 ||
            size != 12U + (uint64_t)colors * palettes * 2 || !xx_image_in_range(n, pos, size)) return XX_IMAGE_ERR_CORRUPT;
        clut = pos + 12;
        pos += size;
    }
    if (!xx_image_in_range(n, pos, 12)) return XX_IMAGE_ERR_CORRUPT;
    words = xx_image_rd_u16le(d + pos + 8);
    h = xx_image_rd_u16le(d + pos + 10);
    if (!words || !h || xx_image_rd_u16le(d + pos + 4) + words > 1024 ||
        xx_image_rd_u16le(d + pos + 6) + h > 512) return XX_IMAGE_ERR_CORRUPT;
    stride = (size_t)words * 2;
    pixels = pos + 12;
    if (xx_image_rd_u32le(d + pos) != 12U + (uint64_t)stride * h ||
        !xx_image_in_range(n, pixels, stride * h)) return XX_IMAGE_ERR_CORRUPT;
    w = mode == 0 ? words * 4 : mode == 1 ? words * 2 : mode == 2 ? words : (uint32_t)(stride / 3);
    st = xx_image_check_dimensions(w, h, o);
    if (st != XX_IMAGE_OK) return st;
    /* A large CLUT must not amplify a small file into unbounded frames. */
    if ((uint64_t)w * h * (o->first_frame_only ? 1 : palettes) > UINT64_C(268435456) ||
        (uint64_t)w * h * (o->first_frame_only ? 1 : palettes) > xx_image_codec_max_pixels(o)) return XX_IMAGE_ERR_LIMIT;
    img->info.frame_count = palettes;
    for (uint32_t k = 0; k < palettes && (!o->first_frame_only || k == 0); ++k) {
        xx_image_frame *f = xx_image_add_frame(img, w, h);
        if (!f) return XX_IMAGE_ERR_MEMORY;
        for (uint32_t y = 0; y < h; ++y) {
            const uint8_t *src = d + pixels + (size_t)y * stride;
            for (uint32_t x = 0; x < w; ++x) {
                uint8_t *p = f->rgba + ((size_t)y * w + x) * 4;
                if (mode == 3) { p[0] = src[x * 3]; p[1] = src[x * 3 + 1]; p[2] = src[x * 3 + 2]; p[3] = 255; }
                else {
                    uint16_t v;
                    if (mode < 2) {
                        unsigned index = mode == 0 ? ((src[x / 2] >> ((x & 1) * 4)) & 15) : src[x];
                        v = xx_image_rd_u16le(d + clut + ((size_t)k * colors + index) * 2);
                    } else v = xx_image_rd_u16le(src + x * 2);
                    tim_color(p, v);
                }
            }
        }
    }
    img->info.color_model = mode < 2 ? XX_IMAGE_COLOR_INDEXED : XX_IMAGE_COLOR_RGB;
    img->info.channels = mode == 3 ? 3 : 4;
    img->info.bits_per_pixel = mode == 0 ? 4 : mode == 1 ? 8 : mode == 2 ? 16 : 24;
    img->info.bits_per_sample = mode == 3 ? 8 : 5;
    img->info.has_alpha = mode != 3;
    img->info.palette_entries = colors;
    XX_IMAGE_SET_STR(img->info.compression, "none");
    if (!o->skip_metadata) xx_image_add_prop_text(img, "TIM", "STP", "hardware blend selector; nonzero pixels decoded opaque");
    return XX_IMAGE_OK;
}

const xx_image_codec xx_image_codec_sony_tim = {"sony_tim", "PlayStation TIM", "tim", "image/x-sony-tim",
    XX_IMAGE_CODEC_LOAD | XX_IMAGE_CODEC_ALPHA | XX_IMAGE_CODEC_MULTIFRAME | XX_IMAGE_CODEC_INFO,
    XX_FILE_TYPE_SONY_TIM, tim_probe, tim_load, NULL};
