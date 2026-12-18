/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Sega GVR (GameCube / Wii texture of the Sega toolchain).
 *
 * Optional "GBIX" / "GCIX" chunk (little-endian size, global index), then
 * "GVRT": little-endian data size, two reserved bytes, one byte with the
 * palette format (high nibble) and flags (1 mipmaps, 2 external palette,
 * 8 internal palette), the data format, big-endian width and height and the
 * pixel data in the GameCube tile layout (the top level first).
 *
 * Load: I4, I8, IA4, IA8, RGB565, RGB5A3, ARGB8888, CI4, CI8 and DXT1 (CMPR).
 * CI4 / CI8 with an internal palette (IA8, RGB565 or RGB5A3) use it; with an
 * external palette file (.gvp) the indices are shown as grey levels.
 */

#include "../xx_image_blocks.h"

#include <string.h>

/* Offset of the "GVRT" chunk, or 0. */
static size_t gvr_chunk(const uint8_t *d, size_t n)
{
    size_t at = 0;
    if (n < 16) return 0;
    if (memcmp(d, "GBIX", 4) == 0 || memcmp(d, "GCIX", 4) == 0) {
        uint32_t size = xx_image_rd_u32le(d + 4);
        if (size < 4 || size > 64 || !xx_image_in_range(n, 8, size)) return 0;
        at = 8 + (size_t)size;
    } else if (memcmp(d, "GVRT", 4) != 0) {
        return 0;
    }
    if (!xx_image_in_range(n, at, 16) || memcmp(d + at, "GVRT", 4) != 0) return 0;
    return at ? at : (size_t)-1; /* -1: at offset 0 */
}

static int gvr_probe(const uint8_t *d, size_t n)
{
    size_t at = gvr_chunk(d, n);
    if (!at) return 0;
    if (at == (size_t)-1) at = 0;
    if (!xx_image_rd_u16be(d + at + 12) || !xx_image_rd_u16be(d + at + 14)) return 0;
    if (d[at + 11] > 14) return 0;
    return 100;
}

static xx_image_status gvr_load(const uint8_t *d, size_t n, const xx_image_load_options *o, xx_image *img)
{
    static const char *const names[15] = {"I4", "I8", "IA4", "IA8", "RGB565", "RGB5A3", "ARGB8888", "", "CI4", "CI8", "", "", "", "", "DXT1"};
    uint32_t palette[256];
    uint32_t pal_count = 0, w, h, flags, pal_format, format;
    size_t at, data_at;
    xx_image_frame *f;
    xx_image_status st;
    if (!gvr_probe(d, n)) return XX_IMAGE_ERR_FORMAT;
    at = gvr_chunk(d, n);
    if (at == (size_t)-1) at = 0;
    flags = d[at + 10] & 15U;
    pal_format = d[at + 10] >> 4;
    format = d[at + 11];
    w = xx_image_rd_u16be(d + at + 12);
    h = xx_image_rd_u16be(d + at + 14);
    data_at = at + 16;
    st = xx_image_check_dimensions(w, h, o);
    if (st != XX_IMAGE_OK) return st;
    if (!xx_image_gx_data_size(format, w, h) || format == XX_IMAGE_GX_CI14X2) return XX_IMAGE_ERR_UNSUPPORTED;
    if ((format == XX_IMAGE_GX_CI4 || format == XX_IMAGE_GX_CI8) && (flags & 8U)) { /* internal palette */
        pal_count = format == XX_IMAGE_GX_CI4 ? 16 : 256;
        if (pal_format > 2) return XX_IMAGE_ERR_UNSUPPORTED;
        if (!xx_image_in_range(n, data_at, (size_t)pal_count * 2)) return XX_IMAGE_ERR_CORRUPT;
        for (uint32_t i = 0; i < pal_count; ++i) palette[i] = xx_image_gx_palette_color(pal_format, xx_image_rd_u16be(d + data_at + (size_t)i * 2));
        data_at += (size_t)pal_count * 2;
    }
    if (xx_image_gx_data_size(format, w, h) > n - data_at) return XX_IMAGE_ERR_CORRUPT;
    f = xx_image_add_frame(img, w, h);
    if (!f) return XX_IMAGE_ERR_MEMORY;
    st = xx_image_gx_decode(format, d + data_at, n - data_at, w, h, pal_count ? palette : NULL, pal_count, f->rgba);
    if (st != XX_IMAGE_OK) return st;
    img->info.has_alpha = format == 2 || format == 3 || format == 5 || format == 6 || format == 14 || (pal_count && pal_format != 1);
    img->info.is_compressed = format == XX_IMAGE_GX_CMPR;
    XX_IMAGE_SET_STR(img->info.pixel_format, names[format]);
    XX_IMAGE_SET_STR(img->info.compression, format == XX_IMAGE_GX_CMPR ? "DXT1 (GameCube)" : "none");
    if (!o->skip_metadata) {
        const char *g = "GVR";
        xx_image_add_prop_text(img, g, "data format", names[format]);
        xx_image_add_prop_uint(img, g, "flags", flags);
        if (flags & 10U) xx_image_add_prop_text(img, g, "palette format", pal_format == 0 ? "IA8" : (pal_format == 1 ? "RGB565" : (pal_format == 2 ? "RGB5A3" : "unknown")));
        if (flags & 2U) xx_image_add_prop_bool(img, g, "external palette", true);
        if (flags & 1U) xx_image_add_prop_bool(img, g, "mipmaps", true);
        if (at) {
            xx_image_add_prop_textn(img, g, "index chunk", (const char *)d, 4);
            if (at >= 12) xx_image_add_prop_uint(img, g, "global index", xx_image_rd_u32be(d + 8));
        }
    }
    return XX_IMAGE_OK;
}

const xx_image_codec xx_image_codec_gvr = {"gvr", "Sega GVR texture", "gvr", "image/x-gvr", XX_IMAGE_CODEC_LOAD | XX_IMAGE_CODEC_INFO, 682 /* XX_FILE_TYPE_SEGA_GVR */,
                                           gvr_probe, gvr_load, NULL};
