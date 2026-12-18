/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Nintendo TPL (GameCube / Wii texture palette library), big-endian.
 *
 * Header: magic 00 20 AF 30, image count, offset of the image table; the
 * table holds an image header offset and a palette header offset per image.
 * Image header: height, width, format, data offset, wrap and filter fields.
 * Palette header: entry count, unpacked flag, format, data offset.
 *
 * Load: every image as a frame (the top mip level).  Formats: I4, I8, IA4,
 * IA8, RGB565, RGB5A3, RGBA8, CI4, CI8, CI14X2 (palettes IA8, RGB565, RGB5A3)
 * and CMPR.  A paletted image without a palette is shown with a grey ramp.
 */

#include "../xx_image_blocks.h"

#include <stdlib.h>
#include <string.h>

#define TPL_MAX_IMAGES 4096U

static int tpl_probe(const uint8_t *d, size_t n)
{
    uint32_t count, table;
    if (n < 20 || xx_image_rd_u32be(d) != 0x0020AF30U) return 0;
    count = xx_image_rd_u32be(d + 4);
    table = xx_image_rd_u32be(d + 8);
    if (!count || count > 65536 || table < 12 || !xx_image_in_range(n, table, 8)) return 0;
    return 100;
}

static const char *tpl_format_name(uint32_t f)
{
    switch (f) {
    case 0: return "I4";
    case 1: return "I8";
    case 2: return "IA4";
    case 3: return "IA8";
    case 4: return "RGB565";
    case 5: return "RGB5A3";
    case 6: return "RGBA8";
    case 8: return "CI4";
    case 9: return "CI8";
    case 10: return "CI14X2";
    case 14: return "CMPR";
    default: return "unknown";
    }
}

static xx_image_status tpl_load(const uint8_t *d, size_t n, const xx_image_load_options *o, xx_image *img)
{
    uint32_t count, table, first_format = 0;
    uint64_t total = 0;
    xx_image_status st = XX_IMAGE_OK;
    if (!tpl_probe(d, n)) return XX_IMAGE_ERR_FORMAT;
    count = xx_image_rd_u32be(d + 4);
    table = xx_image_rd_u32be(d + 8);
    if (count > TPL_MAX_IMAGES) count = TPL_MAX_IMAGES;
    if (o->first_frame_only) count = 1;
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t ih, ph, w, h, format, data_at, pal_count = 0;
        uint32_t *palette = NULL;
        uint64_t need;
        xx_image_frame *f;
        st = XX_IMAGE_ERR_CORRUPT;
        if (!xx_image_in_range(n, (size_t)table + (size_t)i * 8, 8)) break;
        ih = xx_image_rd_u32be(d + table + (size_t)i * 8);
        ph = xx_image_rd_u32be(d + table + (size_t)i * 8 + 4);
        if (!xx_image_in_range(n, ih, 12)) break;
        h = xx_image_rd_u16be(d + ih);
        w = xx_image_rd_u16be(d + ih + 2);
        format = xx_image_rd_u32be(d + ih + 4);
        data_at = xx_image_rd_u32be(d + ih + 8);
        st = xx_image_check_dimensions(w, h, o);
        if (st != XX_IMAGE_OK) break;
        total += (uint64_t)w * h;
        if (total > xx_image_codec_max_pixels(o)) {
            st = XX_IMAGE_ERR_LIMIT;
            break;
        }
        need = xx_image_gx_data_size(format, w, h);
        if (!need) {
            st = XX_IMAGE_ERR_UNSUPPORTED;
            break;
        }
        st = XX_IMAGE_ERR_CORRUPT;
        if (data_at > n || need > n - data_at) break;
        if (ph && (format == XX_IMAGE_GX_CI4 || format == XX_IMAGE_GX_CI8 || format == XX_IMAGE_GX_CI14X2)) {
            uint32_t pal_format, pal_at;
            if (!xx_image_in_range(n, ph, 12)) break;
            pal_count = xx_image_rd_u16be(d + ph);
            pal_format = xx_image_rd_u32be(d + ph + 4);
            pal_at = xx_image_rd_u32be(d + ph + 8);
            if (pal_count > 16384) pal_count = 16384;
            if (pal_format > 2 || !xx_image_in_range(n, pal_at, (size_t)pal_count * 2)) break;
            if (pal_count) {
                palette = (uint32_t *)malloc((size_t)pal_count * sizeof(uint32_t));
                if (!palette) {
                    st = XX_IMAGE_ERR_MEMORY;
                    break;
                }
                for (uint32_t k = 0; k < pal_count; ++k) palette[k] = xx_image_gx_palette_color(pal_format, xx_image_rd_u16be(d + pal_at + (size_t)k * 2));
            }
        }
        f = xx_image_add_frame(img, w, h);
        if (!f) {
            free(palette);
            st = XX_IMAGE_ERR_MEMORY;
            break;
        }
        st = xx_image_gx_decode(format, d + data_at, n - data_at, w, h, palette, pal_count, f->rgba);
        free(palette);
        if (st != XX_IMAGE_OK) break;
        if (i == 0) {
            first_format = format;
            img->info.has_alpha = format == 2 || format == 3 || format == 5 || format == 6 || format == 14 || pal_count != 0;
        }
    }
    if (st != XX_IMAGE_OK && !img->frame_count) return st;
    /* a damaged later image: keep the images before it */
    img->info.frame_count = (uint32_t)img->frame_count;
    img->info.is_compressed = first_format == XX_IMAGE_GX_CMPR;
    XX_IMAGE_SET_STR(img->info.pixel_format, tpl_format_name(first_format));
    XX_IMAGE_SET_STR(img->info.compression, first_format == XX_IMAGE_GX_CMPR ? "CMPR (S3TC)" : "none");
    if (!o->skip_metadata) {
        xx_image_add_prop_uint(img, "TPL", "images", xx_image_rd_u32be(d + 4));
        xx_image_add_prop_text(img, "TPL", "format", tpl_format_name(first_format));
    }
    return XX_IMAGE_OK;
}

const xx_image_codec xx_image_codec_tpl = {"tpl", "Nintendo TPL texture", "tpl", "image/x-tpl", XX_IMAGE_CODEC_LOAD | XX_IMAGE_CODEC_MULTIFRAME | XX_IMAGE_CODEC_INFO,
                                           626 /* XX_FILE_TYPE_NINTENDO_TPL */, tpl_probe, tpl_load, NULL};
