/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Acorn RISC OS sprite file (filetype &FF9) codec, load only.
 *
 * The file is a sprite area without its first word: sprite count, offset of
 * the first sprite, offset of the free space (offsets count from the missing
 * word).  Every sprite whose pixel type is decoded here is one frame, in area
 * order; the others (CMYK, 24 bpp packed, RISC OS 5 extended mode words) are
 * counted in the property "sprites skipped".
 *  - Old sprites (mode < 256): the bpp comes from the screen mode table, the
 *    left/right wastage from first/last bit used; the mask has the image's bpp
 *    and row layout, 0 = transparent.
 *  - New sprites (mode word bit 0 set, type in bits 27..30): 1/2/4/8/16/32 bpp,
 *    a 1 bpp mask (bit 31 set: an 8 bpp alpha mask) whose rows start at the
 *    first visible pixel.
 *  - 1..8 bpp: palette entries between the header and the image (two words
 *    &BBGGRR00 each, flash colours averaged when they differ) or the default
 *    2/4/16/256-colour palettes.  16 bpp is 1:5:5:5 with red in the low bits,
 *    32 bpp is &XXBBGGRR.
 * The mode table, default palettes and mask semantics are the same as the
 * xxfclib sprite reader (xx_risc_os_sprite.c), which ports them from Deark's
 * rosprite module (MIT).
 */

#include "xxfclib/formats/image/xx_image_codec.h"

#include <stdio.h>
#include <string.h>

#define ROSC_HDR 44
#define ROSC_MAX_SPRITES 65536U
#define ROSC_MAX_SIDE 10000

#define ROSC_MASK_NONE 0
#define ROSC_MASK_OLD 1
#define ROSC_MASK_NEW1 2
#define ROSC_MASK_NEW8 3

static const uint8_t rosc_old_modes[][2] = {{0, 1},   {1, 2},   {2, 4},   {4, 1},   {5, 2},   {8, 2},   {9, 4},   {10, 8},  {11, 2},  {12, 4},
                                            {13, 8},  {14, 4},  {15, 8},  {16, 4},  {17, 4},  {18, 1},  {19, 2},  {20, 4},  {21, 8},  {22, 4},
                                            {23, 1},  {24, 8},  {25, 1},  {26, 2},  {27, 4},  {28, 8},  {29, 1},  {30, 2},  {31, 4},  {32, 8},
                                            {33, 1},  {34, 2},  {35, 4},  {36, 8},  {37, 1},  {38, 2},  {39, 4},  {40, 8},  {41, 1},  {42, 2},
                                            {43, 4},  {44, 1},  {45, 2},  {46, 4},  {47, 8},  {48, 4},  {49, 8},  {107, 16}};

static const uint32_t rosc_pal4[4] = {0xffffffU, 0xbbbbbbU, 0x777777U, 0x000000U};
static const uint32_t rosc_pal16[16] = {0xffffffU, 0xddddddU, 0xbbbbbbU, 0x999999U, 0x777777U, 0x555555U, 0x333333U, 0x000000U,
                                        0x4499ffU, 0xeeee00U, 0x00cc00U, 0xdd0000U, 0xeeeebbU, 0x558800U, 0xffbb00U, 0x00bbffU};

/* Default 256-colour palette: bits 0-1 tint, 2 red, 3 blue, 4 red, 5-6 green, 7 blue. */
static uint32_t rosc_pal256(uint32_t k)
{
    uint32_t r = k % 8U + ((k % 32U) / 16U) * 8U;
    uint32_t g = k % 4U + ((k % 128U) / 32U) * 4U;
    uint32_t b = k % 4U + ((k % 16U) / 8U) * 4U + (k / 128U) * 8U;
    return ((r * 17U) << 16) | ((g * 17U) << 8) | (b * 17U);
}

static uint32_t rosc_scale5(uint32_t v)
{
    return (v * 510U + 31U) / 62U;
}

static uint32_t rosc_bits(const uint8_t *row, size_t i, uint32_t bpp)
{
    size_t bit = i * bpp;
    return ((uint32_t)row[bit >> 3] >> (uint32_t)(bit & 7)) & ((1U << bpp) - 1U);
}

static int rosc_probe(const uint8_t *d, size_t n)
{
    uint32_t count, first, free_off, size, image, mask, words, rows;
    size_t sb;
    if (n < 12 + ROSC_HDR) return 0;
    count = xx_image_rd_u32le(d);
    first = xx_image_rd_u32le(d + 4);
    free_off = xx_image_rd_u32le(d + 8);
    if (count == 0 || count > ROSC_MAX_SPRITES || first != 16) return 0;
    if (free_off < first + ROSC_HDR || (size_t)free_off - 4 > n) return 0;
    sb = first - 4;
    size = xx_image_rd_u32le(d + sb);
    if (size < ROSC_HDR || size > free_off - 4 - sb) return 0;
    if (d[sb + 4] <= 0x20 || d[sb + 4] > 0x7E) return 0;
    for (size_t i = 1; i < 12; ++i) {
        uint8_t c = d[sb + 4 + i];
        if (c == 0) break;
        if (c < 0x20 || c > 0x7E) return 0;
    }
    words = xx_image_rd_u32le(d + sb + 16);
    rows = xx_image_rd_u32le(d + sb + 20);
    if (words > 0xFFFF || rows > 0xFFFF || xx_image_rd_u32le(d + sb + 24) > 31 || xx_image_rd_u32le(d + sb + 28) > 31) return 0;
    image = xx_image_rd_u32le(d + sb + 32);
    mask = xx_image_rd_u32le(d + sb + 36);
    if (image < ROSC_HDR || (image & 3) || image > size) return 0;
    if (mask != 0 && (mask < ROSC_HDR || (mask & 3) || mask > size)) return 0;
    return 40;
}

/* Decodes the sprite at @p at (size @p size).  Returns OK, UNSUPPORTED for a
 * pixel type not handled, or another error. */
static xx_image_status rosc_sprite(const uint8_t *d, size_t at, size_t size, const xx_image_load_options *o, xx_image *img, uint64_t *used)
{
    const uint8_t *h = d + at;
    uint32_t words = xx_image_rd_u32le(h + 16), rows = xx_image_rd_u32le(h + 20);
    uint32_t first_bit = xx_image_rd_u32le(h + 24), last_bit = xx_image_rd_u32le(h + 28);
    uint32_t image = xx_image_rd_u32le(h + 32), mask = xx_image_rd_u32le(h + 36), mode = xx_image_rd_u32le(h + 40);
    uint32_t type = (mode >> 27) & 0xF, bpp = 0, maskbpp = 0, pal[256];
    int mask_type = ROSC_MASK_NONE;
    bool has_mask = mask != 0 && mask != image, use_mask = false;
    uint64_t width_words, pdwidth, start_pad, end_pad, width, height, rowspan, mask_rowspan = 0;
    xx_image_frame *f;

    if (words > 0xFFFF || rows > 0xFFFF || first_bit > 31 || last_bit > 31) return XX_IMAGE_ERR_CORRUPT;
    if (image < ROSC_HDR || image > size || (has_mask && (mask < ROSC_HDR || mask > size))) return XX_IMAGE_ERR_CORRUPT;
    width_words = (uint64_t)words + 1;
    height = (uint64_t)rows + 1;
    if (type == 0) {
        for (size_t i = 0; i < sizeof(rosc_old_modes) / sizeof(rosc_old_modes[0]); ++i)
            if (mode == rosc_old_modes[i][0]) bpp = rosc_old_modes[i][1];
        if (bpp == 0) return XX_IMAGE_ERR_UNSUPPORTED;
        if (has_mask && bpp <= 8) {
            mask_type = ROSC_MASK_OLD;
            maskbpp = bpp;
            use_mask = true;
        }
    } else {
        if (type > 6) return XX_IMAGE_ERR_UNSUPPORTED;
        bpp = 1U << (type - 1);
        first_bit = 0;
        if (has_mask) {
            mask_type = (mode & 0x80000000U) ? ROSC_MASK_NEW8 : ROSC_MASK_NEW1;
            maskbpp = mask_type == ROSC_MASK_NEW8 ? 8 : 1;
            use_mask = true;
        }
    }
    pdwidth = width_words * 32 / bpp;
    start_pad = first_bit / bpp;
    end_pad = (31 - last_bit) / bpp;
    if (pdwidth <= start_pad + end_pad) return XX_IMAGE_ERR_CORRUPT;
    width = pdwidth - start_pad - end_pad;
    if (width > ROSC_MAX_SIDE || height > ROSC_MAX_SIDE) return XX_IMAGE_ERR_LIMIT;
    if (xx_image_check_dimensions((uint32_t)width, (uint32_t)height, o) != XX_IMAGE_OK || *used + width * height > xx_image_codec_max_pixels(o)) return XX_IMAGE_ERR_LIMIT;
    rowspan = width_words * 4;
    if (image + rowspan * height > size) return XX_IMAGE_ERR_CORRUPT;
    if (mask_type == ROSC_MASK_OLD) mask_rowspan = rowspan;
    else if (mask_type != ROSC_MASK_NONE) mask_rowspan = ((maskbpp * width + 31) / 32) * 4;
    if (use_mask && mask + mask_rowspan * height > size) use_mask = false; /* truncated mask: ignore it */

    if (bpp <= 8) {
        uint32_t pal_end = image, count = 0;
        if (has_mask && mask < pal_end) pal_end = mask;
        if (pal_end >= ROSC_HDR + 8) count = (pal_end - ROSC_HDR) / 8;
        if (count > 256) count = 256;
        for (uint32_t k = 0; k < 256; ++k) {
            if (count) {
                if (k < count) {
                    const uint8_t *e = h + ROSC_HDR + 8 * k;
                    uint32_t c1 = ((uint32_t)e[1] << 16) | ((uint32_t)e[2] << 8) | e[3];
                    uint32_t c2 = ((uint32_t)e[5] << 16) | ((uint32_t)e[6] << 8) | e[7];
                    if (c1 == c2) {
                        pal[k] = c1;
                    } else {
                        pal[k] = (((((c1 >> 16) & 0xFF) + ((c2 >> 16) & 0xFF)) / 2) << 16) | (((((c1 >> 8) & 0xFF) + ((c2 >> 8) & 0xFF)) / 2) << 8) |
                                 (((c1 & 0xFF) + (c2 & 0xFF)) / 2);
                    }
                } else {
                    pal[k] = rosc_pal256(k);
                }
            } else if (bpp == 4 && k < 16) {
                pal[k] = rosc_pal16[k];
            } else if (bpp == 2 && k < 4) {
                pal[k] = rosc_pal4[k];
            } else if (bpp == 1 && k < 2) {
                pal[k] = k == 0 ? 0xFFFFFFU : 0x000000U;
            } else {
                pal[k] = rosc_pal256(k);
            }
        }
        if (count && img->palette_count == 0) {
            for (uint32_t k = 0; k < count; ++k) img->palette[k] = (pal[k] << 8) | 0xFF;
            img->palette_count = count;
        }
    }

    f = xx_image_add_frame(img, (uint32_t)width, (uint32_t)height);
    if (!f) return XX_IMAGE_ERR_MEMORY;
    *used += width * height;
    for (uint64_t y = 0; y < height; ++y) {
        const uint8_t *row = h + image + y * rowspan;
        const uint8_t *mrow = use_mask ? h + mask + y * mask_rowspan : NULL;
        uint8_t *dst = f->rgba + (size_t)(y * width * 4);
        for (uint64_t x = 0; x < width; ++x) {
            size_t i = (size_t)(x + start_pad);
            uint32_t rgb;
            uint8_t *p = dst + x * 4;
            if (bpp == 32) {
                const uint8_t *q = row + i * 4;
                rgb = ((uint32_t)q[0] << 16) | ((uint32_t)q[1] << 8) | q[2];
            } else if (bpp == 16) {
                uint32_t v = (uint32_t)row[i * 2] | ((uint32_t)row[i * 2 + 1] << 8);
                rgb = (rosc_scale5(v & 0x1F) << 16) | (rosc_scale5((v >> 5) & 0x1F) << 8) | rosc_scale5((v >> 10) & 0x1F);
            } else {
                rgb = pal[rosc_bits(row, i, bpp)];
            }
            p[0] = (uint8_t)(rgb >> 16);
            p[1] = (uint8_t)(rgb >> 8);
            p[2] = (uint8_t)rgb;
            p[3] = 255;
            if (mrow) {
                uint32_t m = rosc_bits(mrow, mask_type == ROSC_MASK_OLD ? i : (size_t)x, maskbpp);
                p[3] = mask_type == ROSC_MASK_NEW8 ? (uint8_t)m : (uint8_t)(m ? 255 : 0);
            }
        }
    }
    if (img->frame_count == 1) {
        img->info.bits_per_pixel = bpp;
        img->info.has_alpha = use_mask;
        img->info.color_model = bpp <= 8 ? XX_IMAGE_COLOR_INDEXED : XX_IMAGE_COLOR_RGB;
        if (type) {
            img->info.dpi_x = (double)((mode >> 1) & 0x1FFF);
            img->info.dpi_y = (double)((mode >> 14) & 0x1FFF);
        }
    }
    return XX_IMAGE_OK;
}

static xx_image_status rosc_load(const uint8_t *d, size_t n, const xx_image_load_options *o, xx_image *img)
{
    uint32_t count, first, free_off, skipped = 0, index;
    size_t area, pos;
    uint64_t used = 0;
    xx_image_status last = XX_IMAGE_OK;
    if (!rosc_probe(d, n)) return XX_IMAGE_ERR_FORMAT;
    count = xx_image_rd_u32le(d);
    first = xx_image_rd_u32le(d + 4);
    free_off = xx_image_rd_u32le(d + 8);
    area = (size_t)free_off - 4;
    pos = (size_t)first - 4;
    for (index = 0; index < count; ++index) {
        uint32_t size;
        xx_image_status st;
        if (pos > area || area - pos < ROSC_HDR) break;
        size = xx_image_rd_u32le(d + pos);
        if (size < ROSC_HDR || size > area - pos) break;
        st = rosc_sprite(d, pos, size, o, img, &used);
        if (st == XX_IMAGE_ERR_MEMORY) return st;
        if (st == XX_IMAGE_ERR_LIMIT && img->frame_count == 0) return st;
        if (st != XX_IMAGE_OK) {
            ++skipped;
            last = st;
        } else if (!o->skip_metadata) {
            char key[32], name[13];
            size_t k;
            for (k = 0; k < 12 && d[pos + 4 + k] >= 0x20 && d[pos + 4 + k] < 0x7F; ++k) name[k] = (char)d[pos + 4 + k];
            name[k] = 0;
            snprintf(key, sizeof(key), "frame %u name", (unsigned)(img->frame_count - 1));
            xx_image_add_prop_text(img, "Sprite", key, name);
        }
        pos += size;
        if (o->first_frame_only && img->frame_count) break;
    }
    if (img->frame_count == 0) return last != XX_IMAGE_OK ? last : XX_IMAGE_ERR_CORRUPT;
    img->info.channels = 4;
    img->info.frame_count = (uint32_t)img->frame_count;
    XX_IMAGE_SET_STR(img->info.compression, "none");
    if (!o->skip_metadata) {
        xx_image_add_prop_uint(img, "Sprite", "sprites", count);
        if (skipped) xx_image_add_prop_uint(img, "Sprite", "sprites skipped", skipped);
    }
    return XX_IMAGE_OK;
}

const xx_image_codec xx_image_codec_rosprite = {"rosprite", "RISC OS Sprite", "spr;ff9;sprite", "image/x-acorn-sprite",
                                                XX_IMAGE_CODEC_LOAD | XX_IMAGE_CODEC_MULTIFRAME | XX_IMAGE_CODEC_INFO,
                                                XX_FILE_TYPE_RISC_OS_SPRITE, rosc_probe, rosc_load, NULL};
