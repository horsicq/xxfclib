/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Khronos Texture 1.1 (KTX): 64-byte header, key/value data, then for every
 * mip level a 32-bit image size and the faces / array elements / depth slices.
 * Load: level 0 of every array element, cube face and depth slice as frames.
 * Formats: S3TC (BC1..3), RGTC (BC4/5), BPTC (BC6H/7), ETC1, ETC2 / EAC,
 * PVRTC1, ASTC 2D LDR, and uncompressed 8 / 16-bit, packed 16-bit, half and
 * float pixels (rows padded to 4 bytes).  Both byte orders.
 */

#include "../xx_image_blocks.h"

#include <string.h>

static const uint8_t ktx_magic[12] = {0xAB, 'K', 'T', 'X', ' ', '1', '1', 0xBB, 0x0D, 0x0A, 0x1A, 0x0A};

static uint32_t ktx_u32(const uint8_t *p, bool be)
{
    return be ? xx_image_rd_u32be(p) : xx_image_rd_u32le(p);
}

static int ktx_probe(const uint8_t *d, size_t n)
{
    uint32_t e;
    if (n < 64 || memcmp(d, ktx_magic, 12) != 0) return 0;
    e = xx_image_rd_u32le(d + 12);
    return (e == 0x04030201U || e == 0x01020304U) ? 100 : 0;
}

/* glInternalFormat of a compressed texture. */
static bool ktx_gl_block(uint32_t f, xx_image_texel_format *t)
{
    xx_image_block_format b = XX_IMAGE_BLOCK_NONE;
    uint32_t flags = 0;
    if (f >= 0x93B0 && f <= 0x93BD) b = (xx_image_block_format)(XX_IMAGE_BLOCK_ASTC_4x4 + (f - 0x93B0));
    else if (f >= 0x93D0 && f <= 0x93DD) {
        b = (xx_image_block_format)(XX_IMAGE_BLOCK_ASTC_4x4 + (f - 0x93D0));
        flags = XX_IMAGE_BLOCK_SRGB;
    } else {
        switch (f) {
        case 0x83F0: case 0x8C4C: b = XX_IMAGE_BLOCK_BC1_RGB; break;
        case 0x83F1: case 0x8C4D: b = XX_IMAGE_BLOCK_BC1; break;
        case 0x83F2: case 0x8C4E: b = XX_IMAGE_BLOCK_BC2; break;
        case 0x83F3: case 0x8C4F: b = XX_IMAGE_BLOCK_BC3; break;
        case 0x8DBB: b = XX_IMAGE_BLOCK_BC4U; break;
        case 0x8DBC: b = XX_IMAGE_BLOCK_BC4S; break;
        case 0x8DBD: b = XX_IMAGE_BLOCK_BC5U; break;
        case 0x8DBE: b = XX_IMAGE_BLOCK_BC5S; break;
        case 0x8E8C: case 0x8E8D: b = XX_IMAGE_BLOCK_BC7; break;
        case 0x8E8E: b = XX_IMAGE_BLOCK_BC6H_SF; break;
        case 0x8E8F: b = XX_IMAGE_BLOCK_BC6H_UF; break;
        case 0x8D64: b = XX_IMAGE_BLOCK_ETC1; break;
        case 0x9270: b = XX_IMAGE_BLOCK_EAC_R11U; break;
        case 0x9271: b = XX_IMAGE_BLOCK_EAC_R11S; break;
        case 0x9272: b = XX_IMAGE_BLOCK_EAC_RG11U; break;
        case 0x9273: b = XX_IMAGE_BLOCK_EAC_RG11S; break;
        case 0x9274: case 0x9275: b = XX_IMAGE_BLOCK_ETC2_RGB; break;
        case 0x9276: case 0x9277: b = XX_IMAGE_BLOCK_ETC2_RGB_A1; break;
        case 0x9278: case 0x9279: b = XX_IMAGE_BLOCK_ETC2_RGBA; break;
        case 0x8C00: case 0x8C02: case 0x8A55: case 0x8A57: b = XX_IMAGE_BLOCK_PVRTC1_4BPP; break;
        case 0x8C01: case 0x8C03: case 0x8A54: case 0x8A56: b = XX_IMAGE_BLOCK_PVRTC1_2BPP; break;
        default: return false;
        }
    }
    memset(t, 0, sizeof(*t));
    t->block = b;
    t->block_flags = flags;
    return true;
}

/* glType + glFormat of an uncompressed texture. */
static bool ktx_gl_layout(uint32_t type, uint32_t format, bool be, xx_image_texel_format *t)
{
    const char *order;
    memset(t, 0, sizeof(*t));
    switch (format) {
    case 0x1903: case 0x8D94: order = "l"; break;    /* RED: shown grey */
    case 0x8227: case 0x8228: order = "rg"; break;
    case 0x1907: case 0x8D98: order = "rgb"; break;
    case 0x1908: case 0x8D99: order = "rgba"; break;
    case 0x80E0: order = "bgr"; break;
    case 0x80E1: order = "bgra"; break;
    case 0x1909: order = "l"; break;
    case 0x190A: order = "la"; break;
    case 0x1906: order = "a"; break;
    default: return false;
    }
    switch (type) {
    case 0x1401: return xx_image_layout_channels(&t->layout, order, 1, XX_IMAGE_LAYOUT_UNORM, be);
    case 0x1400: return xx_image_layout_channels(&t->layout, order, 1, XX_IMAGE_LAYOUT_SNORM, be);
    case 0x1403: return xx_image_layout_channels(&t->layout, order, 2, XX_IMAGE_LAYOUT_UNORM, be);
    case 0x1402: return xx_image_layout_channels(&t->layout, order, 2, XX_IMAGE_LAYOUT_SNORM, be);
    case 0x140B: return xx_image_layout_channels(&t->layout, order, 2, XX_IMAGE_LAYOUT_HALF, be);
    case 0x1406: return xx_image_layout_channels(&t->layout, order, 4, XX_IMAGE_LAYOUT_FLOAT, be);
    case 0x8363: /* UNSIGNED_SHORT_5_6_5 */
        if (format != 0x1907) return false;
        t->layout = (xx_image_layout)XX_IMAGE_LAYOUT_INIT(2, XX_IMAGE_LAYOUT_UNORM, 0, 11, 5, 5, 6, 0, 5, 0, 0);
        break;
    case 0x8033: /* UNSIGNED_SHORT_4_4_4_4 */
        if (format == 0x1908) t->layout = (xx_image_layout)XX_IMAGE_LAYOUT_INIT(2, XX_IMAGE_LAYOUT_UNORM, 0, 12, 4, 8, 4, 4, 4, 0, 4);
        else if (format == 0x80E1) t->layout = (xx_image_layout)XX_IMAGE_LAYOUT_INIT(2, XX_IMAGE_LAYOUT_UNORM, 0, 4, 4, 8, 4, 12, 4, 0, 4);
        else return false;
        break;
    case 0x8034: /* UNSIGNED_SHORT_5_5_5_1 */
        if (format == 0x1908) t->layout = (xx_image_layout)XX_IMAGE_LAYOUT_INIT(2, XX_IMAGE_LAYOUT_UNORM, 0, 11, 5, 6, 5, 1, 5, 0, 1);
        else if (format == 0x80E1) t->layout = (xx_image_layout)XX_IMAGE_LAYOUT_INIT(2, XX_IMAGE_LAYOUT_UNORM, 0, 1, 5, 6, 5, 11, 5, 0, 1);
        else return false;
        break;
    case 0x8368: /* UNSIGNED_INT_2_10_10_10_REV */
        if (format == 0x1908) t->layout = (xx_image_layout)XX_IMAGE_LAYOUT_INIT(4, XX_IMAGE_LAYOUT_UNORM, 0, 0, 10, 10, 10, 20, 10, 30, 2);
        else if (format == 0x80E1) t->layout = (xx_image_layout)XX_IMAGE_LAYOUT_INIT(4, XX_IMAGE_LAYOUT_UNORM, 0, 20, 10, 10, 10, 0, 10, 30, 2);
        else return false;
        break;
    default:
        return false;
    }
    if (be) t->layout.flags |= XX_IMAGE_LAYOUT_BIG_ENDIAN;
    return true;
}

static xx_image_status ktx_load(const uint8_t *d, size_t n, const xx_image_load_options *o, xx_image *img)
{
    bool be;
    uint32_t gl_type, gl_format, internal, w, h, depth, elems, faces, mips, kv, image_size;
    uint64_t level_size, step, frames, off;
    xx_image_texel_format tf;
    xx_image_status st;
    if (!ktx_probe(d, n)) return XX_IMAGE_ERR_FORMAT;
    be = xx_image_rd_u32le(d + 12) == 0x01020304U;
    gl_type = ktx_u32(d + 16, be);
    gl_format = ktx_u32(d + 24, be);
    internal = ktx_u32(d + 28, be);
    w = ktx_u32(d + 36, be);
    h = ktx_u32(d + 40, be);
    depth = ktx_u32(d + 44, be);
    elems = ktx_u32(d + 48, be);
    faces = ktx_u32(d + 52, be);
    mips = ktx_u32(d + 56, be);
    kv = ktx_u32(d + 60, be);
    if (!h) h = 1; /* 1D texture */
    if (!depth) depth = 1;
    if (!elems) elems = 1;
    if (!faces) faces = 1;
    st = xx_image_check_dimensions(w, h, o);
    if (st != XX_IMAGE_OK) return st;
    if (faces != 1 && faces != 6) return XX_IMAGE_ERR_CORRUPT;
    if (!xx_image_in_range(n, 64, kv) || n - 64 - kv < 4) return XX_IMAGE_ERR_CORRUPT;
    if (gl_type == 0 && gl_format == 0) {
        if (!ktx_gl_block(internal, &tf)) return XX_IMAGE_ERR_UNSUPPORTED;
    } else if (!ktx_gl_layout(gl_type, gl_format, be, &tf)) {
        return XX_IMAGE_ERR_UNSUPPORTED;
    }
    level_size = xx_image_texel_level_size(&tf, w, h, 4);
    if (!level_size) return XX_IMAGE_ERR_UNSUPPORTED;
    off = 64 + (uint64_t)kv;
    image_size = ktx_u32(d + off, be);
    off += 4;
    /* a non-array cube map stores each face padded to 4 bytes */
    step = (faces == 6 && elems == 1) ? ((level_size + 3) & ~(uint64_t)3) : level_size;
    frames = (uint64_t)elems * faces * depth;
    if (frames > 4096) frames = 4096;
    if (o->first_frame_only) frames = 1;
    for (uint64_t i = 0; i < frames; ++i) {
        uint64_t at = off + i * step;
        if (at > n) return img->frame_count ? XX_IMAGE_OK : XX_IMAGE_ERR_CORRUPT;
        st = xx_image_texel_decode_frame(img, &tf, d + at, (size_t)(n - at), w, h, 4, o);
        if (st != XX_IMAGE_OK) {
            if (img->frame_count && st == XX_IMAGE_ERR_CORRUPT) break; /* truncated: keep the complete frames */
            return st;
        }
    }
    xx_image_texel_describe(img, &tf);
    img->info.mipmap_count = mips;
    img->info.layer_count = elems * faces;
    img->info.frame_count = (uint32_t)img->frame_count;
    XX_IMAGE_SET_STR(img->info.version, "KTX 1.1");
    if (!o->skip_metadata) {
        const char *g = "KTX";
        xx_image_add_prop_text(img, g, "byte order", be ? "big-endian" : "little-endian");
        xx_image_add_prop_uint(img, g, "glType", gl_type);
        xx_image_add_prop_uint(img, g, "glFormat", gl_format);
        xx_image_add_prop_uint(img, g, "glInternalFormat", internal);
        xx_image_add_prop_uint(img, g, "depth", ktx_u32(d + 44, be));
        xx_image_add_prop_uint(img, g, "array elements", ktx_u32(d + 48, be));
        xx_image_add_prop_uint(img, g, "faces", faces);
        xx_image_add_prop_uint(img, g, "mip levels", mips);
        xx_image_add_prop_uint(img, g, "level 0 size", image_size);
        /* key/value pairs: u32 size, "key\0value", padded to 4 */
        for (uint64_t at = 64, end = 64 + (uint64_t)kv; end - at >= 4;) {
            uint32_t sz = ktx_u32(d + at, be);
            const uint8_t *p = d + at + 4;
            size_t klen = 0;
            if (!sz || sz > end - at - 4) break;
            while (klen < sz && p[klen]) ++klen;
            if (klen && klen < sz && klen < 64) {
                char key[64];
                size_t vlen = sz - klen - 1;
                memcpy(key, p, klen);
                key[klen] = 0;
                while (vlen && !p[klen + vlen]) --vlen; /* drop the trailing NUL */
                if (vlen < 256) xx_image_add_prop_textn(img, "KTX key/value", key, (const char *)p + klen + 1, vlen);
            }
            at += 4 + (((uint64_t)sz + 3) & ~(uint64_t)3);
            if (at > end) break;
        }
    }
    return XX_IMAGE_OK;
}

const xx_image_codec xx_image_codec_ktx = {"ktx", "Khronos Texture", "ktx", "image/ktx", XX_IMAGE_CODEC_LOAD | XX_IMAGE_CODEC_MULTIFRAME | XX_IMAGE_CODEC_INFO,
                                           580 /* XX_FILE_TYPE_KTX */, ktx_probe, ktx_load, NULL};
