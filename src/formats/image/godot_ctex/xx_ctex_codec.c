/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Godot engine imported textures.
 *
 * Godot 4 (.ctex, "GST2"): version, width, height, flags, mipmap limit, three
 * reserved words, then the image block: data format (0 raw image, 1 PNG,
 * 2 WebP, 3 Basis Universal), width, height (16-bit), mipmap count and the
 * Image::Format; raw data follows with the largest level first, PNG / WebP
 * levels are each prefixed with their size.
 * Godot 3 (.stex, "GDST"): width, custom width, height, custom height
 * (16-bit), flags and the format word (Image::Format in the low byte, bit 20
 * lossless = PNG levels, bit 21 lossy = WebP levels); raw data follows, or a
 * level count and levels prefixed with their size and a "PNG " / "WEBP" tag.
 *
 * Load: the largest level.  Raw formats: L8, LA8, R8, RG8, RGB8, RGBA8,
 * RGBA4444, RGB565 (4) / RGBA5551 (3), float and half formats (clamped),
 * DXT1 / 3 / 5, RGTC, BPTC (BC6H / BC7), ETC, ETC2 / EAC, PVRTC (3) and ASTC
 * 4x4 / 8x8 LDR.  PNG and WebP levels go through the PNG / WebP codecs when
 * they are built in.  Not supported: RGBE9995, ASTC HDR, Basis Universal.
 */

#include "../xx_image_blocks.h"

#include <string.h>

static int ctex_probe(const uint8_t *d, size_t n)
{
    if (n >= 52 && memcmp(d, "GST2", 4) == 0) {
        if (xx_image_rd_u32le(d + 4) != 1 || xx_image_rd_u32le(d + 36) > 3) return 0;
        if (!xx_image_rd_u16le(d + 40) || !xx_image_rd_u16le(d + 42)) return 0;
        return 100;
    }
    if (n >= 24 && memcmp(d, "GDST", 4) == 0) {
        if (!xx_image_rd_u16le(d + 4) || !xx_image_rd_u16le(d + 8)) return 0;
        if ((xx_image_rd_u32le(d + 16) & 0xFFU) > 40) return 0;
        return 95;
    }
    return 0;
}

/* Image::Format of Godot 4 (v4) or Godot 3. */
static bool ctex_format(uint32_t f, bool v4, xx_image_texel_format *t)
{
    xx_image_layout *l = &t->layout;
    if (f <= 5) {
        static const char *const order[6] = {"l", "la", "l", "rg", "rgb", "rgba"};
        return xx_image_layout_channels(l, order[f], 1, XX_IMAGE_LAYOUT_UNORM, false);
    }
    if (f >= 8 && f <= 15) {
        static const char *const order[4] = {"l", "rg", "rgb", "rgba"};
        return f < 12 ? xx_image_layout_channels(l, order[f - 8], 4, XX_IMAGE_LAYOUT_FLOAT, false)
                      : xx_image_layout_channels(l, order[f - 12], 2, XX_IMAGE_LAYOUT_HALF, false);
    }
    switch (f) {
    case 6: *l = (xx_image_layout)XX_IMAGE_LAYOUT_INIT(2, XX_IMAGE_LAYOUT_UNORM, 0, 12, 4, 8, 4, 4, 4, 0, 4); return true; /* RGBA4444 */
    case 7:
        if (v4) *l = (xx_image_layout)XX_IMAGE_LAYOUT_INIT(2, XX_IMAGE_LAYOUT_UNORM, 0, 0, 5, 5, 6, 11, 5, 0, 0);   /* RGB565, red in the low bits */
        else *l = (xx_image_layout)XX_IMAGE_LAYOUT_INIT(2, XX_IMAGE_LAYOUT_UNORM, 0, 11, 5, 6, 5, 1, 5, 0, 1);     /* RGBA5551 */
        return true;
    case 17: t->block = XX_IMAGE_BLOCK_BC1; return true;
    case 18: t->block = XX_IMAGE_BLOCK_BC2; return true;
    case 19: t->block = XX_IMAGE_BLOCK_BC3; return true;
    case 20: t->block = XX_IMAGE_BLOCK_BC4U; return true;
    case 21: t->block = XX_IMAGE_BLOCK_BC5U; return true;
    case 22: t->block = XX_IMAGE_BLOCK_BC7; return true;
    case 23: t->block = XX_IMAGE_BLOCK_BC6H_SF; return true;
    case 24: t->block = XX_IMAGE_BLOCK_BC6H_UF; return true;
    default: break;
    }
    if (!v4) { /* Godot 3: PVRTC before ETC */
        if (f >= 25 && f <= 28) {
            t->block = f < 27 ? XX_IMAGE_BLOCK_PVRTC1_2BPP : XX_IMAGE_BLOCK_PVRTC1_4BPP;
            return true;
        }
        if (f < 29 || f > 36) return false;
        f -= 4;
    }
    switch (f) {
    case 25: t->block = XX_IMAGE_BLOCK_ETC1; return true;
    case 26: t->block = XX_IMAGE_BLOCK_EAC_R11U; return true;
    case 27: t->block = XX_IMAGE_BLOCK_EAC_R11S; return true;
    case 28: t->block = XX_IMAGE_BLOCK_EAC_RG11U; return true;
    case 29: t->block = XX_IMAGE_BLOCK_EAC_RG11S; return true;
    case 30: t->block = XX_IMAGE_BLOCK_ETC2_RGB; return true;
    case 31: t->block = XX_IMAGE_BLOCK_ETC2_RGBA; return true;
    case 32: t->block = XX_IMAGE_BLOCK_ETC2_RGB_A1; return true;
    case 33: t->block = XX_IMAGE_BLOCK_ETC2_RGBA; return v4; /* RA as RG: the stored channels are shown */
    case 34: t->block = XX_IMAGE_BLOCK_BC3; return v4;       /* DXT5 RA as RG */
    case 35: t->block = XX_IMAGE_BLOCK_ASTC_4x4; return v4;
    case 37: t->block = XX_IMAGE_BLOCK_ASTC_8x8; return v4;
    default: return false;
    }
}

/* A PNG or WebP level: decoded by the codec that recognises it. */
static xx_image_status ctex_embedded(const uint8_t *p, size_t size, const xx_image_load_options *o, xx_image *img)
{
    xx_image sub;
    xx_image_load_options so = *o;
    xx_image_status st;
    xx_image_frame *f;
    bool png = size >= 8 && memcmp(p, "\x89PNG\r\n\x1A\n", 8) == 0;
    bool webp = size >= 12 && memcmp(p, "RIFF", 4) == 0 && memcmp(p + 8, "WEBP", 4) == 0;
    if (!png && !webp) return XX_IMAGE_ERR_CORRUPT; /* nothing else is allowed here: no recursion into this codec */
    so.first_frame_only = true;
    so.skip_metadata = true;
    so.keep_source = false;
    st = xx_image_load_memory(p, size, NULL, &so, &sub);
    if (st != XX_IMAGE_OK) {
        xx_image_free(&sub);
        return st == XX_IMAGE_ERR_FORMAT ? XX_IMAGE_ERR_NO_DECODER : st;
    }
    if (!sub.frame_count || !sub.frames[0].rgba) {
        xx_image_free(&sub);
        return XX_IMAGE_ERR_CORRUPT;
    }
    f = xx_image_add_frame(img, sub.frames[0].width, sub.frames[0].height);
    if (!f) {
        xx_image_free(&sub);
        return XX_IMAGE_ERR_MEMORY;
    }
    memcpy(f->rgba, sub.frames[0].rgba, (size_t)f->width * f->height * 4);
    img->info.has_alpha = sub.info.has_alpha;
    XX_IMAGE_SET_STR(img->info.compression, png ? "PNG" : "WebP");
    img->info.is_compressed = true;
    xx_image_free(&sub);
    return XX_IMAGE_OK;
}

static xx_image_status ctex_load(const uint8_t *d, size_t n, const xx_image_load_options *o, xx_image *img)
{
    bool v4;
    uint32_t w, h, format, mips, data_format = 0;
    size_t at;
    xx_image_texel_format tf;
    xx_image_status st;
    if (!ctex_probe(d, n)) return XX_IMAGE_ERR_FORMAT;
    v4 = d[1] == 'S';
    memset(&tf, 0, sizeof(tf));
    if (v4) {
        data_format = xx_image_rd_u32le(d + 36);
        w = xx_image_rd_u16le(d + 40);
        h = xx_image_rd_u16le(d + 42);
        mips = xx_image_rd_u32le(d + 44);
        format = xx_image_rd_u32le(d + 48);
        at = 52;
    } else {
        uint32_t word = xx_image_rd_u32le(d + 16);
        w = xx_image_rd_u16le(d + 4);
        h = xx_image_rd_u16le(d + 8);
        format = word & 0xFFU;
        mips = (word & (1UL << 23)) ? 1 : 0;
        data_format = (word & (1UL << 20)) ? 1 : ((word & (1UL << 21)) ? 2 : 0);
        at = 20;
    }
    XX_IMAGE_SET_STR(img->info.version, v4 ? "Godot 4" : "Godot 3");
    if (data_format == 3) return XX_IMAGE_ERR_UNSUPPORTED; /* Basis Universal */
    if (data_format == 1 || data_format == 2) {
        uint32_t size;
        if (!v4) { /* level count first, and a four-byte tag inside the level */
            if (!xx_image_in_range(n, at, 8)) return XX_IMAGE_ERR_CORRUPT;
            at += 4;
        }
        if (!xx_image_in_range(n, at, 4)) return XX_IMAGE_ERR_CORRUPT;
        size = xx_image_rd_u32le(d + at);
        at += 4;
        if (!xx_image_in_range(n, at, size)) return XX_IMAGE_ERR_CORRUPT;
        if (!v4) {
            if (size < 4) return XX_IMAGE_ERR_CORRUPT;
            at += 4;
            size -= 4;
        }
        st = ctex_embedded(d + at, size, o, img);
        if (st != XX_IMAGE_OK) return st;
    } else {
        if (!ctex_format(format, v4, &tf)) return XX_IMAGE_ERR_UNSUPPORTED;
        st = xx_image_texel_decode_frame(img, &tf, d + at, n - at, w, h, 1, o);
        if (st != XX_IMAGE_OK) return st;
        xx_image_texel_describe(img, &tf);
    }
    img->info.mipmap_count = mips + 1;
    if (!o->skip_metadata) {
        const char *g = "Godot";
        xx_image_add_prop_text(img, g, "container", v4 ? "GST2" : "GDST");
        xx_image_add_prop_text(img, g, "data", data_format == 0 ? "image" : (data_format == 1 ? "PNG" : "WebP"));
        xx_image_add_prop_uint(img, g, "image format", format);
        xx_image_add_prop_uint(img, g, "flags", xx_image_rd_u32le(d + (v4 ? 16 : 12)));
        if (v4) xx_image_add_prop_uint(img, g, "mipmaps", mips);
    }
    return XX_IMAGE_OK;
}

const xx_image_codec xx_image_codec_ctex = {"ctex", "Godot texture", "ctex;stex", "image/x-godot-texture", XX_IMAGE_CODEC_LOAD | XX_IMAGE_CODEC_INFO,
                                            725 /* XX_FILE_TYPE_GODOT_CTEX */, ctex_probe, ctex_load, NULL};
