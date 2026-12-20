/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * X11 Xcursor file codec, load only (format of libXcursor, xcursor.h).
 *
 * "Xcur", header size, version, ntoc, then ntoc table entries (type, subtype,
 * position).  Every image chunk (type 0xfffd0002; subtype = nominal size) is a
 * frame, in table order: 36-byte chunk header (header size, type, subtype,
 * version, width, height, xhot, yhot, delay ms) followed by width*height
 * premultiplied ARGB little-endian 32-bit pixels, converted to straight RGBA.
 * Images of every nominal size are frames; a cursor animation is the run of
 * images of one size.  Comments (0xfffe0001) are added as properties.
 */

#include "xxfclib/formats/image/xx_image_codec.h"

#include <stdio.h>
#include <string.h>

#define XCUR_IMAGE 0xfffd0002U
#define XCUR_COMMENT 0xfffe0001U
#define XCUR_MAX_TOC 65536U
#define XCUR_MAX_SIDE 0x7fffU

static int xcur_probe(const uint8_t *d, size_t n)
{
    uint32_t hs, ntoc;
    if (n < 16 || memcmp(d, "Xcur", 4) != 0) return 0;
    hs = xx_image_rd_u32le(d + 4);
    ntoc = xx_image_rd_u32le(d + 12);
    if (hs < 16 || hs > 1024 || ntoc == 0 || ntoc > XCUR_MAX_TOC) return 0;
    return 100;
}

static uint8_t xcur_unpremul(uint32_t c, uint32_t a)
{
    uint32_t v;
    if (a == 0) return 0;
    v = (c * 255 + a / 2) / a;
    return (uint8_t)(v > 255 ? 255 : v);
}

static xx_image_status xcur_load(const uint8_t *d, size_t n, const xx_image_load_options *o, xx_image *img)
{
    uint32_t hs, ntoc, images = 0, comments = 0;
    uint64_t budget = xx_image_codec_max_pixels(o), used = 0;
    xx_image_status st = XX_IMAGE_OK;
    if (!xcur_probe(d, n)) return XX_IMAGE_ERR_FORMAT;
    hs = xx_image_rd_u32le(d + 4);
    ntoc = xx_image_rd_u32le(d + 12);
    for (uint32_t i = 0; i < ntoc; ++i) {
        size_t e = (size_t)hs + (size_t)i * 12;
        uint32_t type, subtype, at;
        if (!xx_image_in_range(n, e, 12)) {
            st = XX_IMAGE_ERR_CORRUPT;
            break;
        }
        type = xx_image_rd_u32le(d + e);
        subtype = xx_image_rd_u32le(d + e + 4);
        at = xx_image_rd_u32le(d + e + 8);
        if (type == XCUR_IMAGE) {
            uint32_t chs, w, h, xhot, yhot, delay;
            size_t px;
            xx_image_frame *f;
            ++images;
            if (!xx_image_in_range(n, at, 36)) {
                st = XX_IMAGE_ERR_CORRUPT;
                continue;
            }
            chs = xx_image_rd_u32le(d + at);
            w = xx_image_rd_u32le(d + at + 16);
            h = xx_image_rd_u32le(d + at + 20);
            xhot = xx_image_rd_u32le(d + at + 24);
            yhot = xx_image_rd_u32le(d + at + 28);
            delay = xx_image_rd_u32le(d + at + 32);
            if (chs < 36 || xx_image_rd_u32le(d + at + 4) != XCUR_IMAGE || w == 0 || h == 0 || w > XCUR_MAX_SIDE || h > XCUR_MAX_SIDE) {
                st = XX_IMAGE_ERR_CORRUPT;
                continue;
            }
            if (xx_image_check_dimensions(w, h, o) != XX_IMAGE_OK || used + (uint64_t)w * h > budget) {
                st = XX_IMAGE_ERR_LIMIT;
                break;
            }
            px = (size_t)at + chs;
            if (!xx_image_in_range(n, px, (size_t)w * h * 4)) {
                st = XX_IMAGE_ERR_CORRUPT;
                continue;
            }
            f = xx_image_add_frame(img, w, h);
            if (!f) return XX_IMAGE_ERR_MEMORY;
            used += (uint64_t)w * h;
            f->delay_ms = delay;
            f->blend = 1; /* each image is a whole cursor: animation steps replace each other */
            for (size_t k = 0; k < (size_t)w * h; ++k) {
                uint32_t v = xx_image_rd_u32le(d + px + k * 4);
                uint32_t a = v >> 24;
                uint8_t *p = f->rgba + k * 4;
                p[0] = xcur_unpremul((v >> 16) & 0xFF, a);
                p[1] = xcur_unpremul((v >> 8) & 0xFF, a);
                p[2] = xcur_unpremul(v & 0xFF, a);
                p[3] = (uint8_t)a;
            }
            if (!o->skip_metadata) {
                char key[48];
                snprintf(key, sizeof(key), "frame %u", (unsigned)(img->frame_count - 1));
                xx_image_add_prop_uint(img, "Xcursor", key, subtype);
                snprintf(key, sizeof(key), "frame %u hotspot x", (unsigned)(img->frame_count - 1));
                xx_image_add_prop_uint(img, "Xcursor", key, xhot);
                snprintf(key, sizeof(key), "frame %u hotspot y", (unsigned)(img->frame_count - 1));
                xx_image_add_prop_uint(img, "Xcursor", key, yhot);
            }
            if (o->first_frame_only) break;
        } else if (type == XCUR_COMMENT) {
            ++comments;
            if (!o->skip_metadata && xx_image_in_range(n, at, 20)) {
                uint32_t len = xx_image_rd_u32le(d + at + 16);
                uint32_t chs = xx_image_rd_u32le(d + at);
                if (chs >= 20 && xx_image_in_range(n, (size_t)at + chs, len)) xx_image_add_prop_textn(img, "Xcursor", "comment", (const char *)d + at + chs, len);
            }
        }
    }
    if (img->frame_count == 0) return st != XX_IMAGE_OK ? st : XX_IMAGE_ERR_CORRUPT;
    img->info.color_model = XX_IMAGE_COLOR_RGBA;
    img->info.channels = 4;
    img->info.bits_per_pixel = 32;
    img->info.bits_per_sample = 8;
    img->info.has_alpha = true;
    img->info.is_animated = img->frame_count > 1 && img->frames[0].delay_ms != 0;
    img->info.frame_count = (uint32_t)img->frame_count;
    XX_IMAGE_SET_STR(img->info.compression, "none");
    XX_IMAGE_SET_STR(img->info.pixel_format, "premultiplied ARGB32");
    if (!o->skip_metadata) {
        xx_image_add_prop_uint(img, "Xcursor", "images", images);
        xx_image_add_prop_uint(img, "Xcursor", "comments", comments);
    }
    return XX_IMAGE_OK;
}

const xx_image_codec xx_image_codec_xcursor = {"xcursor", "X11 Xcursor", "xcursor;xcur", "image/x-xcursor",
                                               XX_IMAGE_CODEC_LOAD | XX_IMAGE_CODEC_MULTIFRAME | XX_IMAGE_CODEC_INFO,
                                               XX_FILE_TYPE_XCURSOR, xcur_probe, xcur_load, NULL};
