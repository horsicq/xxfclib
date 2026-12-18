/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Nintendo Switch BNTX texture container (little-endian, NX target).
 *
 * "BNTX" header, "NX  " block with the texture count and the offset of a
 * table of 64-bit BRTI offsets.  A BRTI block describes one texture: tile
 * mode, mip count, format (type << 8 | variant), width, height, depth, array
 * length, block-height exponent, image size and a pointer to the table of
 * mip-level offsets.
 *
 * The pixel data is stored in the Tegra "block linear" layout: bytes are
 * grouped in 64 x 8 byte GOBs, the GOBs in blocks of (1 << exponent) GOBs in
 * height.  Compressed formats are laid out in units of one block.  Tile mode
 * 1 is plain row order.
 *
 * Load: mip level 0 (layer 0) of every texture as frames.  Formats: R8,
 * R8G8, R8G8B8A8, B8G8R8A8, the 16-bit packed formats, R10G10B10A2, BC1..BC7
 * and ASTC 2D LDR.  Other layers of arrays and cube maps are not loaded.
 */

#include "../xx_image_blocks.h"

#include <stdlib.h>
#include <string.h>

#define BNTX_MAX_TEXTURES 4096U

static uint64_t bntx_u64(const uint8_t *p)
{
    return (uint64_t)xx_image_rd_u32le(p) | ((uint64_t)xx_image_rd_u32le(p + 4) << 32);
}

static int bntx_probe(const uint8_t *d, size_t n)
{
    if (n < 0x60 || memcmp(d, "BNTX\0\0\0\0", 8) != 0) return 0;
    if (d[12] != 0xFF || d[13] != 0xFE) return 0; /* little-endian byte-order mark */
    if (memcmp(d + 32, "NX  ", 4) != 0) return 0;
    if (!xx_image_rd_u32le(d + 36)) return 0;
    return 100;
}

static bool bntx_format(uint32_t format, xx_image_texel_format *t)
{
    uint32_t type = format >> 8, variant = format & 0xFF;
    xx_image_layout *l = &t->layout;
    bool is_signed = variant == 2;
    if (variant == 6) t->block_flags = XX_IMAGE_BLOCK_SRGB;
    if (type >= 0x2D && type <= 0x3A) {
        t->block = (xx_image_block_format)(XX_IMAGE_BLOCK_ASTC_4x4 + (type - 0x2D));
        return variant == 1 || variant == 6;
    }
    switch (type) {
    case 0x01: *l = (xx_image_layout)XX_IMAGE_LAYOUT_INIT(1, XX_IMAGE_LAYOUT_UNORM, 0, 0, 4, 4, 4, 0, 0, 0, 0); return true;     /* R4 G4 */
    case 0x02: return xx_image_layout_channels(l, "l", 1, is_signed ? XX_IMAGE_LAYOUT_SNORM : XX_IMAGE_LAYOUT_UNORM, false);
    case 0x03: *l = (xx_image_layout)XX_IMAGE_LAYOUT_INIT(2, XX_IMAGE_LAYOUT_UNORM, 0, 0, 4, 4, 4, 8, 4, 12, 4); return true;    /* R4 G4 B4 A4 */
    case 0x04: *l = (xx_image_layout)XX_IMAGE_LAYOUT_INIT(2, XX_IMAGE_LAYOUT_UNORM, 0, 12, 4, 8, 4, 4, 4, 0, 4); return true;    /* A4 B4 G4 R4 */
    case 0x05: *l = (xx_image_layout)XX_IMAGE_LAYOUT_INIT(2, XX_IMAGE_LAYOUT_UNORM, 0, 0, 5, 5, 5, 10, 5, 15, 1); return true;   /* R5 G5 B5 A1 */
    case 0x06: *l = (xx_image_layout)XX_IMAGE_LAYOUT_INIT(2, XX_IMAGE_LAYOUT_UNORM, 0, 11, 5, 6, 5, 1, 5, 0, 1); return true;    /* A1 B5 G5 R5 */
    case 0x07: *l = (xx_image_layout)XX_IMAGE_LAYOUT_INIT(2, XX_IMAGE_LAYOUT_UNORM, 0, 0, 5, 5, 6, 11, 5, 0, 0); return true;    /* R5 G6 B5 */
    case 0x08: *l = (xx_image_layout)XX_IMAGE_LAYOUT_INIT(2, XX_IMAGE_LAYOUT_UNORM, 0, 11, 5, 5, 6, 0, 5, 0, 0); return true;    /* B5 G6 R5 */
    case 0x09: return xx_image_layout_channels(l, "rg", 1, is_signed ? XX_IMAGE_LAYOUT_SNORM : XX_IMAGE_LAYOUT_UNORM, false);
    case 0x0A: return xx_image_layout_channels(l, "l", 2, is_signed ? XX_IMAGE_LAYOUT_SNORM : XX_IMAGE_LAYOUT_UNORM, false);
    case 0x0B: return xx_image_layout_channels(l, "rgba", 1, is_signed ? XX_IMAGE_LAYOUT_SNORM : XX_IMAGE_LAYOUT_UNORM, false);
    case 0x0C: return xx_image_layout_channels(l, "bgra", 1, XX_IMAGE_LAYOUT_UNORM, false);
    case 0x0E: *l = (xx_image_layout)XX_IMAGE_LAYOUT_INIT(4, XX_IMAGE_LAYOUT_UNORM, 0, 0, 10, 10, 10, 20, 10, 30, 2); return true; /* R10 G10 B10 A2 */
    case 0x1A: t->block = XX_IMAGE_BLOCK_BC1; return true;
    case 0x1B: t->block = XX_IMAGE_BLOCK_BC2; return true;
    case 0x1C: t->block = XX_IMAGE_BLOCK_BC3; return true;
    case 0x1D: t->block = is_signed ? XX_IMAGE_BLOCK_BC4S : XX_IMAGE_BLOCK_BC4U; return true;
    case 0x1E: t->block = is_signed ? XX_IMAGE_BLOCK_BC5S : XX_IMAGE_BLOCK_BC5U; return true;
    case 0x1F: t->block = variant == 0x0A ? XX_IMAGE_BLOCK_BC6H_UF : XX_IMAGE_BLOCK_BC6H_SF; return variant == 0x0A || variant == 0x05;
    case 0x20: t->block = XX_IMAGE_BLOCK_BC7; return true;
    default: return false;
    }
}

/* Byte address of element (x, y) in the block-linear layout; widths in bytes. */
static uint64_t bntx_address(uint32_t x, uint32_t y, uint32_t width, uint32_t bpe, uint32_t block_height)
{
    uint64_t gobs_per_row = ((uint64_t)width * bpe + 63) / 64;
    uint64_t xb = (uint64_t)x * bpe;
    uint64_t gob = (uint64_t)(y / (8 * block_height)) * 512 * block_height * gobs_per_row + (xb / 64) * 512 * block_height +
                   (uint64_t)((y % (8 * block_height)) / 8) * 512;
    return gob + ((xb % 64) / 32) * 256 + ((y % 8) / 2) * 64 + ((xb % 32) / 16) * 32 + (y % 2) * 16 + (xb % 16);
}

static uint32_t bntx_pow2_up(uint32_t v)
{
    uint32_t r = 1;
    while (r < v && r < 0x80000000U) r <<= 1;
    return r;
}

static xx_image_status bntx_texture(const uint8_t *d, size_t n, const uint8_t *b, const xx_image_load_options *o, xx_image *img, xx_image_texel_format *tf_out,
                                    uint32_t *format_out)
{
    uint32_t tile_mode = xx_image_rd_u16le(b + 18), format = xx_image_rd_u32le(b + 28), w = xx_image_rd_u32le(b + 36), h = xx_image_rd_u32le(b + 40);
    uint32_t log2_bh = xx_image_rd_u32le(b + 52) & 7U, block_height, ew, eh, bpe;
    unsigned bw = 1, bh = 1, bbytes = 0;
    uint64_t ptrs = bntx_u64(b + 112), data_at, linear_size;
    xx_image_texel_format tf;
    uint8_t *linear;
    xx_image_status st;
    memset(&tf, 0, sizeof(tf));
    *format_out = format;
    st = xx_image_check_dimensions(w, h, o);
    if (st != XX_IMAGE_OK) return st;
    if (!bntx_format(format, &tf)) return XX_IMAGE_ERR_UNSUPPORTED;
    *tf_out = tf;
    if (ptrs > n || n - ptrs < 8) return XX_IMAGE_ERR_CORRUPT;
    data_at = bntx_u64(d + ptrs);
    if (data_at >= n) return XX_IMAGE_ERR_CORRUPT;
    if (tf.block != XX_IMAGE_BLOCK_NONE) xx_image_block_dims(tf.block, &bw, &bh, &bbytes);
    else bbytes = tf.layout.bytes;
    bpe = bbytes;
    ew = (w + bw - 1) / bw;
    eh = (h + bh - 1) / bh;
    linear_size = (uint64_t)ew * eh * bpe;
    if (linear_size != xx_image_texel_level_size(&tf, w, h, 1)) return XX_IMAGE_ERR_UNSUPPORTED;
    /* a real texture needs at least one byte per element row; refuse sizes the file cannot back */
    if (linear_size / 64 > n) return XX_IMAGE_ERR_CORRUPT;
    if (tile_mode == 1) { /* linear: rows of ew * bpe bytes */
        if (linear_size > n - data_at) return XX_IMAGE_ERR_CORRUPT;
        return xx_image_texel_decode_frame(img, &tf, d + data_at, (size_t)(n - data_at), w, h, 1, o);
    }
    if (bntx_pow2_up(eh) < (8U << log2_bh) && log2_bh) --log2_bh; /* a level lower than one block: the block shrinks */
    block_height = 1U << log2_bh;
    /* the last element must be inside the file */
    if (bntx_address(ew - 1, eh - 1, ew, bpe, block_height) + bpe > n - data_at) return XX_IMAGE_ERR_CORRUPT;
    linear = (uint8_t *)malloc((size_t)linear_size);
    if (!linear) return XX_IMAGE_ERR_MEMORY;
    for (uint32_t y = 0; y < eh; ++y) {
        for (uint32_t x = 0; x < ew; ++x) {
            uint64_t a = bntx_address(x, y, ew, bpe, block_height);
            uint8_t *dst = linear + ((size_t)y * ew + x) * bpe;
            if (a + bpe <= n - data_at) memcpy(dst, d + data_at + a, bpe);
            else memset(dst, 0, bpe);
        }
    }
    st = xx_image_texel_decode_frame(img, &tf, linear, (size_t)linear_size, w, h, 1, o);
    free(linear);
    return st;
}

static xx_image_status bntx_load(const uint8_t *d, size_t n, const xx_image_load_options *o, xx_image *img)
{
    uint32_t count, first_format = 0, loaded = 0;
    uint64_t table;
    xx_image_texel_format first_tf;
    xx_image_status st = XX_IMAGE_ERR_CORRUPT;
    if (!bntx_probe(d, n)) return XX_IMAGE_ERR_FORMAT;
    memset(&first_tf, 0, sizeof(first_tf));
    count = xx_image_rd_u32le(d + 36);
    table = bntx_u64(d + 40);
    if (count > BNTX_MAX_TEXTURES) count = BNTX_MAX_TEXTURES;
    if (o->first_frame_only) count = 1;
    for (uint32_t i = 0; i < count; ++i) {
        uint64_t at = table + (uint64_t)i * 8, info;
        xx_image_texel_format tf;
        uint32_t format = 0;
        st = XX_IMAGE_ERR_CORRUPT;
        if (table > n || at > n || n - at < 8) break;
        info = bntx_u64(d + at);
        if (info > n || n - info < 0x78 || memcmp(d + info, "BRTI", 4) != 0) break;
        st = bntx_texture(d, n, d + info, o, img, &tf, &format);
        if (st != XX_IMAGE_OK) break;
        if (!loaded++) {
            first_tf = tf;
            first_format = format;
            if (!o->skip_metadata) {
                const uint8_t *b = d + info;
                uint64_t name = bntx_u64(b + 96);
                xx_image_add_prop_uint(img, "BNTX", "format", format);
                xx_image_add_prop_uint(img, "BNTX", "tile mode", xx_image_rd_u16le(b + 18));
                xx_image_add_prop_uint(img, "BNTX", "mip levels", xx_image_rd_u16le(b + 22));
                xx_image_add_prop_uint(img, "BNTX", "depth", xx_image_rd_u32le(b + 44));
                xx_image_add_prop_uint(img, "BNTX", "array length", xx_image_rd_u32le(b + 48));
                if (name < n && n - name >= 2) {
                    size_t len = xx_image_rd_u16le(d + name);
                    if (len <= n - name - 2) xx_image_add_prop_textn(img, "BNTX", "name", (const char *)d + name + 2, len);
                }
                img->info.mipmap_count = xx_image_rd_u16le(b + 22);
            }
        }
    }
    if (!img->frame_count) return st;
    xx_image_texel_describe(img, &first_tf);
    (void)first_format;
    img->info.frame_count = (uint32_t)img->frame_count;
    if (!o->skip_metadata) xx_image_add_prop_uint(img, "BNTX", "textures", xx_image_rd_u32le(d + 36));
    return XX_IMAGE_OK;
}

const xx_image_codec xx_image_codec_bntx = {"bntx", "Nintendo Switch texture", "bntx", "image/x-bntx", XX_IMAGE_CODEC_LOAD | XX_IMAGE_CODEC_MULTIFRAME | XX_IMAGE_CODEC_INFO,
                                            635 /* XX_FILE_TYPE_NINTENDO_BNTX */, bntx_probe, bntx_load, NULL};
