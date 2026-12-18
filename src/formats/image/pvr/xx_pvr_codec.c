/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * PowerVR texture container (Imagination PVRTexTool).
 *
 * Version 3: 52-byte header ("PVR\3", flags, 64-bit pixel format, colour
 * space, channel type, height, width, depth, surfaces, faces, mip count,
 * metadata size), metadata, then the levels (largest first), each holding
 * every surface, face and depth slice.
 * Version 2 (legacy): 52-byte header with "PVR!" at offset 44 and a pixel
 * type in the low byte of the flags.
 *
 * Load: the top level of every surface / face / depth slice as frames.
 * Formats: PVRTC1 2 / 4 bpp, ETC1, ETC2 / EAC, BC1..BC7 (DXT2 / DXT4 as DXT3 /
 * DXT5), ASTC 2D LDR and uncompressed layouts (channel-name formats of v3:
 * 8 / 16-bit, half and float channels, packed 8 / 16 / 32-bit words; the
 * common OGL / MGL / D3D types of v2).  The v3 orientation metadata and the
 * v2 vertical-flip flag are applied.  Not supported: PVRTC2 (PVRTC-II), YUV
 * and shared-exponent formats, 3D ASTC, big-endian files.
 */

#include "../xx_image_blocks.h"

#include <string.h>

static int pvr_probe(const uint8_t *d, size_t n)
{
    if (n < 52) return 0;
    if (xx_image_rd_u32le(d) == 0x03525650U) return (xx_image_rd_u32le(d + 24) && xx_image_rd_u32le(d + 28)) ? 100 : 0;
    if (memcmp(d + 44, "PVR!", 4) == 0 && xx_image_rd_u32le(d) == 52) return (xx_image_rd_u32le(d + 4) && xx_image_rd_u32le(d + 8)) ? 95 : 0;
    return 0;
}

static void pvr_flip(xx_image_frame *f, bool flip_x, bool flip_y)
{
    uint32_t w = f->width, h = f->height;
    if (flip_y) {
        for (uint32_t y = 0; y < h / 2; ++y) {
            uint8_t *a = f->rgba + (size_t)y * w * 4, *b = f->rgba + (size_t)(h - 1 - y) * w * 4;
            for (size_t i = 0; i < (size_t)w * 4; ++i) {
                uint8_t t = a[i];
                a[i] = b[i];
                b[i] = t;
            }
        }
    }
    if (flip_x) {
        for (uint32_t y = 0; y < h; ++y) {
            uint8_t *row = f->rgba + (size_t)y * w * 4;
            for (uint32_t x = 0; x < w / 2; ++x) {
                uint8_t t[4];
                memcpy(t, row + (size_t)x * 4, 4);
                memcpy(row + (size_t)x * 4, row + (size_t)(w - 1 - x) * 4, 4);
                memcpy(row + (size_t)(w - 1 - x) * 4, t, 4);
            }
        }
    }
}

/* v3 enumerated (compressed) formats. */
static bool pvr3_enum(uint32_t f, uint32_t channel_type, bool srgb, xx_image_texel_format *t)
{
    bool is_signed = channel_type == 1 || channel_type == 3 || channel_type == 5 || channel_type == 7 || channel_type == 9 || channel_type == 11;
    xx_image_block_format b;
    if (f >= 27 && f <= 40) {
        t->block = (xx_image_block_format)(XX_IMAGE_BLOCK_ASTC_4x4 + (f - 27));
        t->block_flags = srgb ? XX_IMAGE_BLOCK_SRGB : 0;
        return true;
    }
    switch (f) {
    case 0: case 1: b = XX_IMAGE_BLOCK_PVRTC1_2BPP; break;
    case 2: case 3: b = XX_IMAGE_BLOCK_PVRTC1_4BPP; break;
    case 6: b = XX_IMAGE_BLOCK_ETC1; break;
    case 7: b = XX_IMAGE_BLOCK_BC1; break;
    case 8: case 9: b = XX_IMAGE_BLOCK_BC2; break;
    case 10: case 11: b = XX_IMAGE_BLOCK_BC3; break;
    case 12: b = is_signed ? XX_IMAGE_BLOCK_BC4S : XX_IMAGE_BLOCK_BC4U; break;
    case 13: b = is_signed ? XX_IMAGE_BLOCK_BC5S : XX_IMAGE_BLOCK_BC5U; break;
    case 14: b = channel_type == 13 ? XX_IMAGE_BLOCK_BC6H_UF : XX_IMAGE_BLOCK_BC6H_SF; break; /* 13 = unsigned float */
    case 15: b = XX_IMAGE_BLOCK_BC7; break;
    case 22: b = XX_IMAGE_BLOCK_ETC2_RGB; break;
    case 23: b = XX_IMAGE_BLOCK_ETC2_RGBA; break;
    case 24: b = XX_IMAGE_BLOCK_ETC2_RGB_A1; break;
    case 25: b = is_signed ? XX_IMAGE_BLOCK_EAC_R11S : XX_IMAGE_BLOCK_EAC_R11U; break;
    case 26: b = is_signed ? XX_IMAGE_BLOCK_EAC_RG11S : XX_IMAGE_BLOCK_EAC_RG11U; break;
    default: return false;
    }
    t->block = b;
    return true;
}

/* v3 channel-name formats: names in d[8..11], bit counts in d[12..15]. */
static bool pvr3_channels(const uint8_t *names, const uint8_t *bits, uint32_t channel_type, xx_image_texel_format *t)
{
    char order[5];
    unsigned n = 0, total = 0;
    bool same = true, is_signed = channel_type == 1 || channel_type == 3 || channel_type == 5 || channel_type == 7;
    xx_image_layout *l = &t->layout;
    while (n < 4 && names[n] && bits[n]) {
        char c = (char)names[n];
        if (c == 'i') c = 'l';
        if (c != 'r' && c != 'g' && c != 'b' && c != 'a' && c != 'l' && c != 'x') return false; /* depth, stencil, ... */
        order[n] = c;
        total += bits[n];
        if (bits[n] != bits[0]) same = false;
        ++n;
    }
    order[n] = 0;
    if (!n) return false;
    if (same && (bits[0] == 8 || bits[0] == 16 || bits[0] == 32)) {
        unsigned es = bits[0] / 8U;
        if (channel_type == 12 || channel_type == 13) {
            if (es == 1) return false;
            return xx_image_layout_channels(l, order, es, es == 2 ? XX_IMAGE_LAYOUT_HALF : XX_IMAGE_LAYOUT_FLOAT, false);
        }
        if (es == 4) return false; /* 32-bit integer channels */
        return xx_image_layout_channels(l, order, es, is_signed ? XX_IMAGE_LAYOUT_SNORM : XX_IMAGE_LAYOUT_UNORM, false);
    }
    /* packed word: the first channel is in the most significant bits */
    if (total != 8 && total != 16 && total != 32) return false;
    memset(l, 0, sizeof(*l));
    l->bytes = (uint8_t)(total / 8);
    l->kind = XX_IMAGE_LAYOUT_UNORM;
    for (unsigned i = 0, at = total; i < n; ++i) {
        int c = order[i] == 'r' || order[i] == 'l' ? 0 : (order[i] == 'g' ? 1 : (order[i] == 'b' ? 2 : (order[i] == 'a' ? 3 : -1)));
        at -= bits[i];
        if (c < 0) continue;
        if (bits[i] > 16) return false;
        if (order[i] == 'l') l->flags |= XX_IMAGE_LAYOUT_GREY;
        l->shift[c] = (uint8_t)at;
        l->bits[c] = bits[i];
    }
    return true;
}

static xx_image_status pvr3_load(const uint8_t *d, size_t n, const xx_image_load_options *o, xx_image *img)
{
    uint32_t flags = xx_image_rd_u32le(d + 4), fmt_lo = xx_image_rd_u32le(d + 8), fmt_hi = xx_image_rd_u32le(d + 12);
    uint32_t color_space = xx_image_rd_u32le(d + 16), channel_type = xx_image_rd_u32le(d + 20);
    uint32_t h = xx_image_rd_u32le(d + 24), w = xx_image_rd_u32le(d + 28), depth = xx_image_rd_u32le(d + 32);
    uint32_t surfaces = xx_image_rd_u32le(d + 36), faces = xx_image_rd_u32le(d + 40), mips = xx_image_rd_u32le(d + 44), meta = xx_image_rd_u32le(d + 48);
    bool flip_x = false, flip_y = false;
    uint64_t level_size, frames, off;
    xx_image_texel_format tf;
    xx_image_status st = xx_image_check_dimensions(w, h, o);
    if (st != XX_IMAGE_OK) return st;
    if (!depth) depth = 1;
    if (!surfaces) surfaces = 1;
    if (!faces) faces = 1;
    if (faces > 6) return XX_IMAGE_ERR_CORRUPT;
    if (!xx_image_in_range(n, 52, meta)) return XX_IMAGE_ERR_CORRUPT;
    memset(&tf, 0, sizeof(tf));
    if (fmt_hi == 0 ? !pvr3_enum(fmt_lo, channel_type, color_space == 1, &tf) : !pvr3_channels(d + 8, d + 12, channel_type, &tf)) return XX_IMAGE_ERR_UNSUPPORTED;
    level_size = xx_image_texel_level_size(&tf, w, h, 1);
    if (!level_size) return XX_IMAGE_ERR_UNSUPPORTED;
    /* metadata blocks: fourcc, key, size, data */
    for (uint64_t at = 52, end = 52 + (uint64_t)meta; end - at >= 12;) {
        uint32_t fourcc = xx_image_rd_u32le(d + at), key = xx_image_rd_u32le(d + at + 4), sz = xx_image_rd_u32le(d + at + 8);
        if (sz > end - at - 12) break;
        if (fourcc == 0x03525650U && key == 3 && sz >= 3) { /* orientation: x left, y up, z out when non-zero */
            flip_x = d[at + 12] != 0;
            flip_y = d[at + 13] != 0;
        }
        at += 12 + (uint64_t)sz;
    }
    off = 52 + (uint64_t)meta;
    frames = (uint64_t)surfaces * faces * depth;
    if (frames > 4096) frames = 4096;
    if (o->first_frame_only) frames = 1;
    for (uint64_t i = 0; i < frames; ++i) {
        uint64_t at = off + i * level_size;
        if (at > n) return img->frame_count ? XX_IMAGE_OK : XX_IMAGE_ERR_CORRUPT;
        st = xx_image_texel_decode_frame(img, &tf, d + at, (size_t)(n - at), w, h, 1, o);
        if (st != XX_IMAGE_OK) {
            if (img->frame_count && st == XX_IMAGE_ERR_CORRUPT) break;
            return st;
        }
        pvr_flip(&img->frames[img->frame_count - 1], flip_x, flip_y);
    }
    xx_image_texel_describe(img, &tf);
    img->info.mipmap_count = mips;
    img->info.layer_count = surfaces * faces;
    img->info.frame_count = (uint32_t)img->frame_count;
    XX_IMAGE_SET_STR(img->info.version, "PVR v3");
    XX_IMAGE_SET_STR(img->info.color_space, color_space == 1 ? "sRGB" : "linear");
    if (!o->skip_metadata) {
        const char *g = "PVR";
        xx_image_add_prop_uint(img, g, "flags", flags);
        if (fmt_hi) {
            char name[24];
            unsigned k = 0;
            for (int i = 0; i < 4 && d[8 + i] && d[8 + i] >= 0x20 && d[8 + i] < 0x7F; ++i) {
                name[k++] = (char)d[8 + i];
                if (d[12 + i] >= 10) name[k++] = (char)('0' + d[12 + i] / 10);
                name[k++] = (char)('0' + d[12 + i] % 10);
            }
            name[k] = 0;
            xx_image_add_prop_text(img, g, "pixel format", name);
        } else {
            xx_image_add_prop_uint(img, g, "pixel format", fmt_lo);
        }
        xx_image_add_prop_uint(img, g, "channel type", channel_type);
        xx_image_add_prop_bool(img, g, "premultiplied alpha", (flags & 2) != 0);
        xx_image_add_prop_uint(img, g, "depth", depth);
        xx_image_add_prop_uint(img, g, "surfaces", surfaces);
        xx_image_add_prop_uint(img, g, "faces", faces);
        xx_image_add_prop_uint(img, g, "mip levels", mips);
        if (flip_x || flip_y) xx_image_add_prop_text(img, g, "orientation", flip_y ? (flip_x ? "x left, y up" : "y up") : "x left");
    }
    return XX_IMAGE_OK;
}

static bool pvr2_format(uint32_t type, bool twiddled, xx_image_texel_format *t)
{
    xx_image_layout *l = &t->layout;
    switch (type) {
    case 0x0C: case 0x18: t->block = XX_IMAGE_BLOCK_PVRTC1_2BPP; return true;
    case 0x0D: case 0x19: t->block = XX_IMAGE_BLOCK_PVRTC1_4BPP; return true;
    case 0x20: t->block = XX_IMAGE_BLOCK_BC1; return true;
    case 0x21: case 0x22: t->block = XX_IMAGE_BLOCK_BC2; return true;
    case 0x23: case 0x24: t->block = XX_IMAGE_BLOCK_BC3; return true;
    case 0x36: t->block = XX_IMAGE_BLOCK_ETC1; return true;
    default: break;
    }
    if (twiddled && type < 0x10) return false; /* twiddled MGL data */
    switch (type) {
    case 0x00: *l = (xx_image_layout)XX_IMAGE_LAYOUT_INIT(2, XX_IMAGE_LAYOUT_UNORM, 0, 8, 4, 4, 4, 0, 4, 12, 4); return true;   /* ARGB 4444 */
    case 0x01: *l = (xx_image_layout)XX_IMAGE_LAYOUT_INIT(2, XX_IMAGE_LAYOUT_UNORM, 0, 10, 5, 5, 5, 0, 5, 15, 1); return true;  /* ARGB 1555 */
    case 0x02: case 0x13: *l = (xx_image_layout)XX_IMAGE_LAYOUT_INIT(2, XX_IMAGE_LAYOUT_UNORM, 0, 11, 5, 5, 6, 0, 5, 0, 0); return true; /* RGB 565 */
    case 0x03: case 0x14: *l = (xx_image_layout)XX_IMAGE_LAYOUT_INIT(2, XX_IMAGE_LAYOUT_UNORM, 0, 10, 5, 5, 5, 0, 5, 0, 0); return true; /* RGB 555 */
    case 0x04: return xx_image_layout_channels(l, "bgr", 1, XX_IMAGE_LAYOUT_UNORM, false);
    case 0x05: case 0x1A: return xx_image_layout_channels(l, "bgra", 1, XX_IMAGE_LAYOUT_UNORM, false);
    case 0x07: case 0x16: return xx_image_layout_channels(l, "l", 1, XX_IMAGE_LAYOUT_UNORM, false);
    case 0x08: case 0x17: return xx_image_layout_channels(l, "la", 1, XX_IMAGE_LAYOUT_UNORM, false);
    case 0x10: *l = (xx_image_layout)XX_IMAGE_LAYOUT_INIT(2, XX_IMAGE_LAYOUT_UNORM, 0, 12, 4, 8, 4, 4, 4, 0, 4); return true;   /* RGBA 4444 */
    case 0x11: *l = (xx_image_layout)XX_IMAGE_LAYOUT_INIT(2, XX_IMAGE_LAYOUT_UNORM, 0, 11, 5, 6, 5, 1, 5, 0, 1); return true;   /* RGBA 5551 */
    case 0x12: return xx_image_layout_channels(l, "rgba", 1, XX_IMAGE_LAYOUT_UNORM, false);
    case 0x15: return xx_image_layout_channels(l, "rgb", 1, XX_IMAGE_LAYOUT_UNORM, false);
    case 0x1B: return xx_image_layout_channels(l, "a", 1, XX_IMAGE_LAYOUT_UNORM, false);
    case 0x2F: return xx_image_layout_channels(l, "rgba", 2, XX_IMAGE_LAYOUT_UNORM, false);
    case 0x32: return xx_image_layout_channels(l, "rgba", 2, XX_IMAGE_LAYOUT_HALF, false);
    case 0x35: return xx_image_layout_channels(l, "rgba", 4, XX_IMAGE_LAYOUT_FLOAT, false);
    default: return false;
    }
}

static xx_image_status pvr2_load(const uint8_t *d, size_t n, const xx_image_load_options *o, xx_image *img)
{
    uint32_t h = xx_image_rd_u32le(d + 4), w = xx_image_rd_u32le(d + 8), mips = xx_image_rd_u32le(d + 12), flags = xx_image_rd_u32le(d + 16);
    uint32_t type = flags & 0xFF, faces = (flags & 0x1000U) ? 6 : 1;
    uint64_t face_size = 0;
    xx_image_texel_format tf;
    xx_image_status st = xx_image_check_dimensions(w, h, o);
    if (st != XX_IMAGE_OK) return st;
    memset(&tf, 0, sizeof(tf));
    if (!pvr2_format(type, (flags & 0x200U) != 0, &tf)) return XX_IMAGE_ERR_UNSUPPORTED;
    if (!xx_image_texel_level_size(&tf, w, h, 1)) return XX_IMAGE_ERR_UNSUPPORTED;
    if (mips > 16) mips = 16;
    for (uint32_t l = 0, lw = w, lh = h; l <= mips; ++l) { /* a cube face is followed by its mip levels */
        face_size += xx_image_texel_level_size(&tf, lw, lh, 1);
        lw = lw > 1 ? lw / 2 : 1;
        lh = lh > 1 ? lh / 2 : 1;
    }
    if (o->first_frame_only) faces = 1;
    for (uint32_t i = 0; i < faces; ++i) {
        uint64_t at = 52 + (uint64_t)i * face_size;
        if (at > n) return img->frame_count ? XX_IMAGE_OK : XX_IMAGE_ERR_CORRUPT;
        st = xx_image_texel_decode_frame(img, &tf, d + at, (size_t)(n - at), w, h, 1, o);
        if (st != XX_IMAGE_OK) {
            if (img->frame_count && st == XX_IMAGE_ERR_CORRUPT) break;
            return st;
        }
        if (flags & 0x10000U) pvr_flip(&img->frames[img->frame_count - 1], false, true);
    }
    xx_image_texel_describe(img, &tf);
    img->info.mipmap_count = mips + 1;
    img->info.frame_count = (uint32_t)img->frame_count;
    XX_IMAGE_SET_STR(img->info.version, "PVR v2");
    if (!o->skip_metadata) {
        const char *g = "PVR";
        xx_image_add_prop_uint(img, g, "pixel type", type);
        xx_image_add_prop_uint(img, g, "flags", flags);
        xx_image_add_prop_uint(img, g, "mip levels", mips + 1);
        xx_image_add_prop_uint(img, g, "surfaces", xx_image_rd_u32le(d + 48));
        if (flags & 0x1000U) xx_image_add_prop_bool(img, g, "cube map", true);
        if (flags & 0x10000U) xx_image_add_prop_bool(img, g, "vertical flip", true);
    }
    return XX_IMAGE_OK;
}

static xx_image_status pvr_load(const uint8_t *d, size_t n, const xx_image_load_options *o, xx_image *img)
{
    if (!pvr_probe(d, n)) return XX_IMAGE_ERR_FORMAT;
    return xx_image_rd_u32le(d) == 0x03525650U ? pvr3_load(d, n, o, img) : pvr2_load(d, n, o, img);
}

const xx_image_codec xx_image_codec_pvr = {"pvr", "PowerVR texture", "pvr", "image/x-pvr", XX_IMAGE_CODEC_LOAD | XX_IMAGE_CODEC_MULTIFRAME | XX_IMAGE_CODEC_INFO,
                                           583 /* XX_FILE_TYPE_PVR */, pvr_probe, pvr_load, NULL};
