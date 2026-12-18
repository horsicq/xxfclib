/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Valve Texture Format (VTF 7.0 .. 7.5).
 *
 * Header: "VTF\0", version (7, minor), header size, width, height, flags,
 * frames, first frame, reflectivity, bump scale, image format, mip count,
 * thumbnail format and size, depth (7.2+), resource directory (7.3+).
 * The image data holds the mip levels from the smallest to the largest; a
 * level holds every frame, a frame every face, a face every depth slice.
 *
 * Load: the largest mip level of every frame / face / slice as frames.
 * Formats: DXT1, DXT1 with one-bit alpha, DXT3, DXT5, ATI1N, ATI2N and every
 * uncompressed format except P8 (there is no palette in the file).  The
 * "bluescreen" formats make pure blue transparent.  Half and float formats
 * are clamped to 0..1.
 */

#include "../xx_image_blocks.h"

#include <string.h>

#define VTF_MAX_FRAMES 4096U

static int vtf_probe(const uint8_t *d, size_t n)
{
    uint32_t hs;
    if (n < 64 || memcmp(d, "VTF\0", 4) != 0) return 0;
    if (xx_image_rd_u32le(d + 4) != 7 || xx_image_rd_u32le(d + 8) > 6) return 0;
    hs = xx_image_rd_u32le(d + 12);
    if (hs < 63 || hs > 65536) return 0;
    if (!xx_image_rd_u16le(d + 16) || !xx_image_rd_u16le(d + 18)) return 0;
    return 100;
}

/* Returns false for formats without a decoder; *bluescreen for the two colour-key formats. */
static bool vtf_format(uint32_t f, xx_image_texel_format *t, bool *bluescreen)
{
    xx_image_layout *l = &t->layout;
    *bluescreen = false;
    switch (f) {
    case 0: return xx_image_layout_channels(l, "rgba", 1, XX_IMAGE_LAYOUT_UNORM, false);
    case 1: return xx_image_layout_channels(l, "abgr", 1, XX_IMAGE_LAYOUT_UNORM, false);
    case 9: *bluescreen = true; /* fall through */
    case 2: return xx_image_layout_channels(l, "rgb", 1, XX_IMAGE_LAYOUT_UNORM, false);
    case 10: *bluescreen = true; /* fall through */
    case 3: return xx_image_layout_channels(l, "bgr", 1, XX_IMAGE_LAYOUT_UNORM, false);
    case 4: *l = (xx_image_layout)XX_IMAGE_LAYOUT_INIT(2, XX_IMAGE_LAYOUT_UNORM, 0, 0, 5, 5, 6, 11, 5, 0, 0); return true;  /* RGB565: red in the low bits */
    case 5: return xx_image_layout_channels(l, "l", 1, XX_IMAGE_LAYOUT_UNORM, false);
    case 6: return xx_image_layout_channels(l, "la", 1, XX_IMAGE_LAYOUT_UNORM, false);
    case 8: return xx_image_layout_channels(l, "a", 1, XX_IMAGE_LAYOUT_UNORM, false);
    case 11: return xx_image_layout_channels(l, "argb", 1, XX_IMAGE_LAYOUT_UNORM, false);
    case 12: return xx_image_layout_channels(l, "bgra", 1, XX_IMAGE_LAYOUT_UNORM, false);
    case 13: t->block = XX_IMAGE_BLOCK_BC1_RGB; return true;
    case 14: t->block = XX_IMAGE_BLOCK_BC2; return true;
    case 15: t->block = XX_IMAGE_BLOCK_BC3; return true;
    case 16: return xx_image_layout_channels(l, "bgrx", 1, XX_IMAGE_LAYOUT_UNORM, false);
    case 17: *l = (xx_image_layout)XX_IMAGE_LAYOUT_INIT(2, XX_IMAGE_LAYOUT_UNORM, 0, 11, 5, 5, 6, 0, 5, 0, 0); return true; /* BGR565 */
    case 18: *l = (xx_image_layout)XX_IMAGE_LAYOUT_INIT(2, XX_IMAGE_LAYOUT_UNORM, 0, 10, 5, 5, 5, 0, 5, 0, 0); return true; /* BGRX5551 */
    case 19: *l = (xx_image_layout)XX_IMAGE_LAYOUT_INIT(2, XX_IMAGE_LAYOUT_UNORM, 0, 8, 4, 4, 4, 0, 4, 12, 4); return true; /* BGRA4444 */
    case 20: t->block = XX_IMAGE_BLOCK_BC1; return true;
    case 21: *l = (xx_image_layout)XX_IMAGE_LAYOUT_INIT(2, XX_IMAGE_LAYOUT_UNORM, 0, 10, 5, 5, 5, 0, 5, 15, 1); return true; /* BGRA5551 */
    case 22: return xx_image_layout_channels(l, "rg", 1, XX_IMAGE_LAYOUT_UNORM, false);   /* UV88 */
    case 23: return xx_image_layout_channels(l, "rgba", 1, XX_IMAGE_LAYOUT_UNORM, false); /* UVWQ8888 */
    case 24: return xx_image_layout_channels(l, "rgba", 2, XX_IMAGE_LAYOUT_HALF, false);
    case 25: return xx_image_layout_channels(l, "rgba", 2, XX_IMAGE_LAYOUT_UNORM, false);
    case 26: return xx_image_layout_channels(l, "rgbx", 1, XX_IMAGE_LAYOUT_UNORM, false); /* UVLX8888 */
    case 27: return xx_image_layout_channels(l, "l", 4, XX_IMAGE_LAYOUT_FLOAT, false);
    case 28: return xx_image_layout_channels(l, "rgb", 4, XX_IMAGE_LAYOUT_FLOAT, false);
    case 29: return xx_image_layout_channels(l, "rgba", 4, XX_IMAGE_LAYOUT_FLOAT, false);
    case 37: t->block = XX_IMAGE_BLOCK_BC5U; return true; /* ATI2N */
    case 38: t->block = XX_IMAGE_BLOCK_BC4U; return true; /* ATI1N */
    default: return false; /* 7 = P8, depth-stencil formats, unknown */
    }
}

static const char *vtf_format_name(uint32_t f)
{
    static const char *const names[30] = {"RGBA8888",      "ABGR8888", "RGB888",   "BGR888",   "RGB565",          "I8",       "IA88",     "P8",
                                          "A8",            "RGB888_BLUESCREEN", "BGR888_BLUESCREEN", "ARGB8888", "BGRA8888", "DXT1", "DXT3", "DXT5",
                                          "BGRX8888",      "BGR565",   "BGRX5551", "BGRA4444", "DXT1_ONEBITALPHA", "BGRA5551", "UV88",     "UVWQ8888",
                                          "RGBA16161616F", "RGBA16161616", "UVLX8888", "R32F", "RGB323232F",      "RGBA32323232F"};
    if (f < 30) return names[f];
    if (f == 37) return "ATI2N";
    if (f == 38) return "ATI1N";
    return "unknown";
}

static xx_image_status vtf_load(const uint8_t *d, size_t n, const xx_image_load_options *o, xx_image *img)
{
    uint32_t minor, header_size, w, h, flags, frames, first_frame, format, mips, low_format, low_w, low_h, depth = 1, faces = 1;
    uint64_t data_at, level_size = 0, count;
    xx_image_texel_format tf, low;
    bool bluescreen, low_blue;
    xx_image_status st;
    if (!vtf_probe(d, n)) return XX_IMAGE_ERR_FORMAT;
    minor = xx_image_rd_u32le(d + 8);
    header_size = xx_image_rd_u32le(d + 12);
    w = xx_image_rd_u16le(d + 16);
    h = xx_image_rd_u16le(d + 18);
    flags = xx_image_rd_u32le(d + 20);
    frames = xx_image_rd_u16le(d + 24);
    first_frame = xx_image_rd_u16le(d + 26);
    format = xx_image_rd_u32le(d + 52);
    mips = d[56];
    low_format = xx_image_rd_u32le(d + 57);
    low_w = d[61];
    low_h = d[62];
    if (minor >= 2 && n >= 65) depth = xx_image_rd_u16le(d + 63);
    if (!depth) depth = 1;
    if (!frames) frames = 1;
    if (!mips) mips = 1;
    if (mips > 16) return XX_IMAGE_ERR_CORRUPT;
    if (flags & 0x4000U) faces = (minor < 5 && first_frame != 0xFFFFU) ? 7 : 6; /* environment map, with a sphere map before 7.5 */
    st = xx_image_check_dimensions(w, h, o);
    if (st != XX_IMAGE_OK) return st;
    memset(&tf, 0, sizeof(tf));
    if (!vtf_format(format, &tf, &bluescreen)) return XX_IMAGE_ERR_UNSUPPORTED;

    /* start of the image data */
    data_at = header_size;
    if (minor >= 3 && n >= 80) {
        uint32_t resources = xx_image_rd_u32le(d + 68);
        bool found = false;
        if (resources > 32) resources = 32;
        for (uint32_t i = 0; i < resources && xx_image_in_range(n, 80 + (size_t)i * 8, 8); ++i) {
            const uint8_t *r = d + 80 + (size_t)i * 8;
            if (r[0] == 0x30 && r[1] == 0 && r[2] == 0) {
                data_at = xx_image_rd_u32le(r + 4);
                found = true;
            }
        }
        if (!found) return XX_IMAGE_ERR_CORRUPT;
    } else if (low_format != 0xFFFFFFFFU && low_w && low_h) { /* the thumbnail sits between the header and the image */
        memset(&low, 0, sizeof(low));
        if (!vtf_format(low_format, &low, &low_blue)) return XX_IMAGE_ERR_CORRUPT;
        data_at += xx_image_texel_level_size(&low, low_w, low_h, 1);
    }
    /* skip the smaller levels */
    for (uint32_t m = mips - 1; m >= 1; --m) {
        uint32_t mw = (w >> m) ? (w >> m) : 1, mh = (h >> m) ? (h >> m) : 1, md = (depth >> m) ? (depth >> m) : 1;
        uint64_t one = xx_image_texel_level_size(&tf, mw, mh, 1), times = (uint64_t)frames * faces * md;
        if (!one || times > (uint64_t)n / one) return XX_IMAGE_ERR_CORRUPT; /* also keeps the product in range */
        data_at += one * times;
        if (data_at > n) return XX_IMAGE_ERR_CORRUPT;
    }
    if (data_at > n) return XX_IMAGE_ERR_CORRUPT;
    level_size = xx_image_texel_level_size(&tf, w, h, 1);
    count = (uint64_t)frames * faces * depth;
    if (count > VTF_MAX_FRAMES) count = VTF_MAX_FRAMES;
    if (o->first_frame_only) count = 1;
    for (uint64_t i = 0; i < count; ++i) {
        uint64_t at = data_at + i * level_size;
        xx_image_frame *f;
        if (at > n) {
            if (img->frame_count) break;
            return XX_IMAGE_ERR_CORRUPT;
        }
        st = xx_image_texel_decode_frame(img, &tf, d + at, (size_t)(n - at), w, h, 1, o);
        if (st != XX_IMAGE_OK) {
            if (img->frame_count && st == XX_IMAGE_ERR_CORRUPT) break; /* truncated: keep what is there */
            return st;
        }
        f = &img->frames[img->frame_count - 1];
        if (bluescreen) {
            for (size_t p = 0, np = (size_t)w * h; p < np; ++p) {
                uint8_t *q = f->rgba + p * 4;
                if (q[0] == 0 && q[1] == 0 && q[2] == 255) q[3] = 0;
            }
        }
    }
    xx_image_texel_describe(img, &tf);
    if (bluescreen) img->info.has_alpha = true;
    img->info.mipmap_count = mips;
    img->info.frame_count = (uint32_t)img->frame_count;
    XX_IMAGE_SET_STR(img->info.pixel_format, vtf_format_name(format));
    {
        char v[8] = "7.0";
        v[2] = (char)('0' + minor);
        XX_IMAGE_SET_STR(img->info.version, v);
    }
    if (!o->skip_metadata) {
        const char *g = "VTF";
        xx_image_add_prop_text(img, g, "format", vtf_format_name(format));
        xx_image_add_prop_uint(img, g, "flags", flags);
        xx_image_add_prop_uint(img, g, "frames", frames);
        xx_image_add_prop_uint(img, g, "faces", faces);
        xx_image_add_prop_uint(img, g, "depth", depth);
        xx_image_add_prop_uint(img, g, "mip levels", mips);
        if (low_format != 0xFFFFFFFFU) {
            xx_image_add_prop_text(img, g, "thumbnail format", vtf_format_name(low_format));
            xx_image_add_prop_uint(img, g, "thumbnail width", low_w);
            xx_image_add_prop_uint(img, g, "thumbnail height", low_h);
        }
    }
    return XX_IMAGE_OK;
}

const xx_image_codec xx_image_codec_vtf = {"vtf", "Valve texture", "vtf", "image/x-vtf", XX_IMAGE_CODEC_LOAD | XX_IMAGE_CODEC_MULTIFRAME | XX_IMAGE_CODEC_INFO,
                                           584 /* XX_FILE_TYPE_VALVE_VTF */, vtf_probe, vtf_load, NULL};
