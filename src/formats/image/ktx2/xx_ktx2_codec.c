/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Khronos Texture 2.0 (KTX2): 80-byte header, level index (offset, length,
 * uncompressed length per level), data format descriptor, key/value data,
 * level data.  Load: level 0 of every layer, cube face and depth slice as
 * frames.  Formats by vkFormat: BC1..BC7, ETC2 / EAC, ASTC 2D LDR, PVRTC1 and
 * the common uncompressed UNORM / SNORM / SFLOAT formats.
 * Supercompression: none, Zstandard (xxfclib's decoder) and zlib.  BasisLZ
 * (ETC1S) and UASTC (vkFormat 0) need a Basis Universal transcoder and are
 * reported as unsupported.
 */

#include "../xx_image_blocks.h"

#include "xxfclib/algo/zstd/xx_zstd.h"

#include <stdlib.h>
#include <string.h>

static const uint8_t ktx2_magic[12] = {0xAB, 'K', 'T', 'X', ' ', '2', '0', 0xBB, 0x0D, 0x0A, 0x1A, 0x0A};

static uint64_t ktx2_u64(const uint8_t *p)
{
    return (uint64_t)xx_image_rd_u32le(p) | ((uint64_t)xx_image_rd_u32le(p + 4) << 32);
}

static int ktx2_probe(const uint8_t *d, size_t n)
{
    return (n >= 104 && memcmp(d, ktx2_magic, 12) == 0) ? 100 : 0;
}

static bool ktx2_vk_format(uint32_t f, xx_image_texel_format *t)
{
    xx_image_block_format b = XX_IMAGE_BLOCK_NONE;
    xx_image_layout *l = &t->layout;
    memset(t, 0, sizeof(*t));
    if (f >= 157 && f <= 184) { /* ASTC: UNORM / SRGB pairs */
        t->block = (xx_image_block_format)(XX_IMAGE_BLOCK_ASTC_4x4 + (f - 157) / 2);
        if ((f - 157) & 1) t->block_flags = XX_IMAGE_BLOCK_SRGB;
        return true;
    }
    switch (f) {
    case 131: case 132: b = XX_IMAGE_BLOCK_BC1_RGB; break;
    case 133: case 134: b = XX_IMAGE_BLOCK_BC1; break;
    case 135: case 136: b = XX_IMAGE_BLOCK_BC2; break;
    case 137: case 138: b = XX_IMAGE_BLOCK_BC3; break;
    case 139: b = XX_IMAGE_BLOCK_BC4U; break;
    case 140: b = XX_IMAGE_BLOCK_BC4S; break;
    case 141: b = XX_IMAGE_BLOCK_BC5U; break;
    case 142: b = XX_IMAGE_BLOCK_BC5S; break;
    case 143: b = XX_IMAGE_BLOCK_BC6H_UF; break;
    case 144: b = XX_IMAGE_BLOCK_BC6H_SF; break;
    case 145: case 146: b = XX_IMAGE_BLOCK_BC7; break;
    case 147: case 148: b = XX_IMAGE_BLOCK_ETC2_RGB; break;
    case 149: case 150: b = XX_IMAGE_BLOCK_ETC2_RGB_A1; break;
    case 151: case 152: b = XX_IMAGE_BLOCK_ETC2_RGBA; break;
    case 153: b = XX_IMAGE_BLOCK_EAC_R11U; break;
    case 154: b = XX_IMAGE_BLOCK_EAC_R11S; break;
    case 155: b = XX_IMAGE_BLOCK_EAC_RG11U; break;
    case 156: b = XX_IMAGE_BLOCK_EAC_RG11S; break;
    case 1000054000U: case 1000054004U: b = XX_IMAGE_BLOCK_PVRTC1_2BPP; break;
    case 1000054001U: case 1000054005U: b = XX_IMAGE_BLOCK_PVRTC1_4BPP; break;
    default: break;
    }
    if (b != XX_IMAGE_BLOCK_NONE) {
        t->block = b;
        return true;
    }
    switch (f) {
    case 1: *l = (xx_image_layout)XX_IMAGE_LAYOUT_INIT(1, XX_IMAGE_LAYOUT_UNORM, 0, 4, 4, 0, 4, 0, 0, 0, 0); return true;       /* R4G4 */
    case 2: *l = (xx_image_layout)XX_IMAGE_LAYOUT_INIT(2, XX_IMAGE_LAYOUT_UNORM, 0, 12, 4, 8, 4, 4, 4, 0, 4); return true;     /* R4G4B4A4 */
    case 3: *l = (xx_image_layout)XX_IMAGE_LAYOUT_INIT(2, XX_IMAGE_LAYOUT_UNORM, 0, 4, 4, 8, 4, 12, 4, 0, 4); return true;     /* B4G4R4A4 */
    case 4: *l = (xx_image_layout)XX_IMAGE_LAYOUT_INIT(2, XX_IMAGE_LAYOUT_UNORM, 0, 11, 5, 5, 6, 0, 5, 0, 0); return true;     /* R5G6B5 */
    case 5: *l = (xx_image_layout)XX_IMAGE_LAYOUT_INIT(2, XX_IMAGE_LAYOUT_UNORM, 0, 0, 5, 5, 6, 11, 5, 0, 0); return true;     /* B5G6R5 */
    case 6: *l = (xx_image_layout)XX_IMAGE_LAYOUT_INIT(2, XX_IMAGE_LAYOUT_UNORM, 0, 11, 5, 6, 5, 1, 5, 0, 1); return true;     /* R5G5B5A1 */
    case 7: *l = (xx_image_layout)XX_IMAGE_LAYOUT_INIT(2, XX_IMAGE_LAYOUT_UNORM, 0, 1, 5, 6, 5, 11, 5, 0, 1); return true;     /* B5G5R5A1 */
    case 8: *l = (xx_image_layout)XX_IMAGE_LAYOUT_INIT(2, XX_IMAGE_LAYOUT_UNORM, 0, 10, 5, 5, 5, 0, 5, 15, 1); return true;    /* A1R5G5B5 */
    case 9: case 15: return xx_image_layout_channels(l, "l", 1, XX_IMAGE_LAYOUT_UNORM, false);      /* R8 */
    case 10: return xx_image_layout_channels(l, "l", 1, XX_IMAGE_LAYOUT_SNORM, false);
    case 16: case 22: return xx_image_layout_channels(l, "rg", 1, XX_IMAGE_LAYOUT_UNORM, false);
    case 17: return xx_image_layout_channels(l, "rg", 1, XX_IMAGE_LAYOUT_SNORM, false);
    case 23: case 29: return xx_image_layout_channels(l, "rgb", 1, XX_IMAGE_LAYOUT_UNORM, false);
    case 24: return xx_image_layout_channels(l, "rgb", 1, XX_IMAGE_LAYOUT_SNORM, false);
    case 30: case 36: return xx_image_layout_channels(l, "bgr", 1, XX_IMAGE_LAYOUT_UNORM, false);
    case 37: case 43: case 51: case 57: return xx_image_layout_channels(l, "rgba", 1, XX_IMAGE_LAYOUT_UNORM, false); /* incl. A8B8G8R8_PACK32 */
    case 38: return xx_image_layout_channels(l, "rgba", 1, XX_IMAGE_LAYOUT_SNORM, false);
    case 44: case 50: return xx_image_layout_channels(l, "bgra", 1, XX_IMAGE_LAYOUT_UNORM, false);
    case 58: *l = (xx_image_layout)XX_IMAGE_LAYOUT_INIT(4, XX_IMAGE_LAYOUT_UNORM, 0, 20, 10, 10, 10, 0, 10, 30, 2); return true; /* A2R10G10B10 */
    case 64: *l = (xx_image_layout)XX_IMAGE_LAYOUT_INIT(4, XX_IMAGE_LAYOUT_UNORM, 0, 0, 10, 10, 10, 20, 10, 30, 2); return true; /* A2B10G10R10 */
    case 70: return xx_image_layout_channels(l, "l", 2, XX_IMAGE_LAYOUT_UNORM, false);
    case 71: return xx_image_layout_channels(l, "l", 2, XX_IMAGE_LAYOUT_SNORM, false);
    case 76: return xx_image_layout_channels(l, "l", 2, XX_IMAGE_LAYOUT_HALF, false);
    case 77: return xx_image_layout_channels(l, "rg", 2, XX_IMAGE_LAYOUT_UNORM, false);
    case 83: return xx_image_layout_channels(l, "rg", 2, XX_IMAGE_LAYOUT_HALF, false);
    case 84: return xx_image_layout_channels(l, "rgb", 2, XX_IMAGE_LAYOUT_UNORM, false);
    case 90: return xx_image_layout_channels(l, "rgb", 2, XX_IMAGE_LAYOUT_HALF, false);
    case 91: return xx_image_layout_channels(l, "rgba", 2, XX_IMAGE_LAYOUT_UNORM, false);
    case 97: return xx_image_layout_channels(l, "rgba", 2, XX_IMAGE_LAYOUT_HALF, false);
    case 100: return xx_image_layout_channels(l, "l", 4, XX_IMAGE_LAYOUT_FLOAT, false);
    case 103: return xx_image_layout_channels(l, "rg", 4, XX_IMAGE_LAYOUT_FLOAT, false);
    case 106: return xx_image_layout_channels(l, "rgb", 4, XX_IMAGE_LAYOUT_FLOAT, false);
    case 109: return xx_image_layout_channels(l, "rgba", 4, XX_IMAGE_LAYOUT_FLOAT, false);
    default: return false;
    }
}

static xx_image_status ktx2_load(const uint8_t *d, size_t n, const xx_image_load_options *o, xx_image *img)
{
    uint32_t vk, w, h, depth, layers, faces, levels, scheme;
    uint64_t off, len, ulen, level_size, frames, total;
    const uint8_t *level;
    uint8_t *owned = NULL;
    size_t level_len;
    xx_image_texel_format tf;
    xx_image_status st;
    if (!ktx2_probe(d, n)) return XX_IMAGE_ERR_FORMAT;
    vk = xx_image_rd_u32le(d + 12);
    w = xx_image_rd_u32le(d + 20);
    h = xx_image_rd_u32le(d + 24);
    depth = xx_image_rd_u32le(d + 28);
    layers = xx_image_rd_u32le(d + 32);
    faces = xx_image_rd_u32le(d + 36);
    levels = xx_image_rd_u32le(d + 40);
    scheme = xx_image_rd_u32le(d + 44);
    if (!h) h = 1;
    if (!depth) depth = 1;
    if (!layers) layers = 1;
    st = xx_image_check_dimensions(w, h, o);
    if (st != XX_IMAGE_OK) return st;
    if (faces != 1 && faces != 6) return XX_IMAGE_ERR_CORRUPT;
    if (scheme == 1 || vk == 0) return XX_IMAGE_ERR_UNSUPPORTED; /* BasisLZ / UASTC or another format without a vkFormat */
    if (scheme > 3) return XX_IMAGE_ERR_UNSUPPORTED;
    if (!ktx2_vk_format(vk, &tf)) return XX_IMAGE_ERR_UNSUPPORTED;
    level_size = xx_image_texel_level_size(&tf, w, h, 1);
    if (!level_size) return XX_IMAGE_ERR_UNSUPPORTED;
    off = ktx2_u64(d + 80);
    len = ktx2_u64(d + 88);
    ulen = ktx2_u64(d + 96);
    if (off > n || len > n - off || !len) return XX_IMAGE_ERR_CORRUPT;
    frames = (uint64_t)layers * faces * depth;
    if (frames > 4096) frames = 4096;
    if (o->first_frame_only) frames = 1;
    level = d + off;
    level_len = (size_t)len;
    if (scheme == 2 || scheme == 3) {
        total = level_size * frames; /* all that will be used */
        if (ulen < total) total = ulen;
        if (!total) return XX_IMAGE_ERR_CORRUPT;
        if (total > ((uint64_t)1 << 30)) return XX_IMAGE_ERR_LIMIT;
        if (scheme == 2) {
            size_t written = 0;
            owned = (uint8_t *)malloc((size_t)total);
            if (!owned) return XX_IMAGE_ERR_MEMORY;
            {
                /* a level larger than what is kept stops at the capacity: that is fine */
                bool more = false;
                bool ok = xx_zstd_decompress_memory_bounded_ex(level, level_len, owned, (size_t)total, &written, &more);
                if ((!ok && !more) || !written || written > total) {
                    free(owned);
                    return XX_IMAGE_ERR_CORRUPT;
                }
            }
            level_len = written;
        } else {
            size_t out_size = 0;
            st = xx_image_zlib_inflate(level, level_len, (size_t)total, (size_t)total, &owned, &out_size);
            if (st != XX_IMAGE_OK && !(owned && out_size)) {
                free(owned);
                return st;
            }
            level_len = out_size;
        }
        level = owned;
    }
    st = XX_IMAGE_ERR_CORRUPT;
    for (uint64_t i = 0; i < frames; ++i) {
        uint64_t at = i * level_size;
        if (at >= level_len) break;
        st = xx_image_texel_decode_frame(img, &tf, level + at, (size_t)(level_len - at), w, h, 1, o);
        if (st != XX_IMAGE_OK) break;
    }
    free(owned);
    if (st != XX_IMAGE_OK && !(img->frame_count && st == XX_IMAGE_ERR_CORRUPT)) return st;
    if (!img->frame_count) return XX_IMAGE_ERR_CORRUPT;
    xx_image_texel_describe(img, &tf);
    img->info.mipmap_count = levels;
    img->info.layer_count = layers * faces;
    img->info.frame_count = (uint32_t)img->frame_count;
    XX_IMAGE_SET_STR(img->info.version, "KTX 2.0");
    if (!o->skip_metadata) {
        const char *g = "KTX2";
        uint32_t kvo = xx_image_rd_u32le(d + 56), kvl = xx_image_rd_u32le(d + 60);
        xx_image_add_prop_uint(img, g, "vkFormat", vk);
        xx_image_add_prop_uint(img, g, "type size", xx_image_rd_u32le(d + 16));
        xx_image_add_prop_uint(img, g, "depth", xx_image_rd_u32le(d + 28));
        xx_image_add_prop_uint(img, g, "layers", xx_image_rd_u32le(d + 32));
        xx_image_add_prop_uint(img, g, "faces", faces);
        xx_image_add_prop_uint(img, g, "levels", levels);
        xx_image_add_prop_text(img, g, "supercompression", scheme == 0 ? "none" : (scheme == 2 ? "Zstandard" : "zlib"));
        if (xx_image_in_range(n, kvo, kvl)) {
            for (uint64_t at = kvo, end = (uint64_t)kvo + kvl; end - at >= 4;) {
                uint32_t sz = xx_image_rd_u32le(d + at);
                const uint8_t *p = d + at + 4;
                size_t klen = 0;
                if (!sz || sz > end - at - 4) break;
                while (klen < sz && p[klen]) ++klen;
                if (klen && klen < sz && klen < 64) {
                    char key[64];
                    size_t vlen = sz - klen - 1;
                    memcpy(key, p, klen);
                    key[klen] = 0;
                    while (vlen && !p[klen + vlen]) --vlen;
                    if (vlen < 256) xx_image_add_prop_textn(img, "KTX2 key/value", key, (const char *)p + klen + 1, vlen);
                }
                at += 4 + (((uint64_t)sz + 3) & ~(uint64_t)3);
                if (at > end) break;
            }
        }
    }
    return XX_IMAGE_OK;
}

const xx_image_codec xx_image_codec_ktx2 = {"ktx2", "Khronos Texture 2.0", "ktx2", "image/ktx2", XX_IMAGE_CODEC_LOAD | XX_IMAGE_CODEC_MULTIFRAME | XX_IMAGE_CODEC_INFO,
                                            581 /* XX_FILE_TYPE_KTX2 */, ktx2_probe, ktx2_load, NULL};
