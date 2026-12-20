/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Blizzard BLP1 / BLP2 textures (layout in xx_blizzard_blp_format.h); the
 * largest mip level is decoded.
 *  - palette: 8-bit indices into the BGRA palette, then an alpha plane of
 *    alpha_bits (1: LSB-first bits, 4: low nibble first, 8: bytes) when the
 *    mip holds it; without the plane the palette alpha is used when
 *    alpha_bits != 0 (what PIL writes and reads), else alpha is 255.
 *  - BLP2 DXT1 / DXT3 / DXT5 (alpha encoding 0 / 1 / 7) via xx_image_blocks.h;
 *    DXT1 with alpha depth 0 is opaque.
 *  - BLP2 encoding 3: BGRA8888 pixels.
 *  - JPEG (compression 0): the shared header (after the offset tables) joined with the mip data,
 *    decoded by the jpeg codec; its channels hold B, G, R (swapped back).
 *    Four-channel (alpha) BLP JPEGs depend on the jpeg codec's CMYK handling
 *    and are reported as UNSUPPORTED.
 * Load only.
 */

#include "xxfclib/formats/image/xx_image_codec.h"
#include "xx_blizzard_blp_format.h"
#include "../xx_image_blocks.h"

#include <stdlib.h>
#include <string.h>

extern const xx_image_codec xx_image_codec_jpeg;

static xx_image_status blp_jpeg(const uint8_t *d, size_t n, const blp_header *h, const xx_image_load_options *o, xx_image *img)
{
    size_t hs, i;
    uint8_t *buf;
    xx_image_status st;
    if (h->table_at + 4 > n) return XX_IMAGE_ERR_CORRUPT;
    hs = xx_image_rd_u32le(d + h->table_at);
    if (hs > 0x100000 || !xx_image_in_range(n, h->table_at + 4, hs) || !xx_image_in_range(n, h->off[0], h->len[0])) return XX_IMAGE_ERR_CORRUPT;
    buf = (uint8_t *)malloc(hs + h->len[0]);
    if (!buf) return XX_IMAGE_ERR_MEMORY;
    memcpy(buf, d + h->table_at + 4, hs);
    memcpy(buf + hs, d + h->off[0], h->len[0]);
    st = xx_image_codec_jpeg.load(buf, hs + h->len[0], o, img);
    free(buf);
    if (st != XX_IMAGE_OK) return st;
    if (img->frame_count < 1) return XX_IMAGE_ERR_CORRUPT;
    if (img->info.channels == 4) return XX_IMAGE_ERR_UNSUPPORTED;
    {
        xx_image_frame *f = &img->frames[0];
        size_t count = (size_t)f->width * f->height;
        for (i = 0; i < count; ++i) {
            uint8_t t = f->rgba[i * 4];
            f->rgba[i * 4] = f->rgba[i * 4 + 2];
            f->rgba[i * 4 + 2] = t;
        }
    }
    XX_IMAGE_SET_STR(img->info.compression, "JPEG");
    return XX_IMAGE_OK;
}

static uint8_t blp_alpha(const uint8_t *plane, unsigned bits, size_t i)
{
    switch (bits) {
    case 1: return (plane[i >> 3] >> (i & 7U)) & 1U ? 255 : 0;
    case 4: return (uint8_t)(((plane[i >> 1] >> ((i & 1U) * 4U)) & 15U) * 17U);
    default: return plane[i];
    }
}

static xx_image_status blp_load(const uint8_t *d, size_t n, const xx_image_load_options *o, xx_image *img)
{
    blp_header h;
    xx_image_frame *f;
    xx_image_status st;
    size_t count, i;
    const uint8_t *src;
    const char *comp = "none";
    if (!blp_parse(d, n, &h)) return n < 212 ? XX_IMAGE_ERR_CORRUPT : XX_IMAGE_ERR_FORMAT;
    st = xx_image_check_dimensions(h.w, h.h, o);
    if (st != XX_IMAGE_OK) return st;
    if (!o->skip_metadata) {
        xx_image_add_prop_uint(img, "BLP", "version", h.version);
        xx_image_add_prop_uint(img, "BLP", "compression", h.compression);
        xx_image_add_prop_uint(img, "BLP", "encoding", h.encoding);
        xx_image_add_prop_uint(img, "BLP", "alpha bits", h.alpha_bits);
        if (h.version == 2) xx_image_add_prop_uint(img, "BLP", "alpha encoding", h.alpha_encoding);
    }
    if (h.compression == 0) return blp_jpeg(d, n, &h, o, img);
    if (!xx_image_in_range(n, h.off[0], h.len[0])) return XX_IMAGE_ERR_CORRUPT;
    src = d + h.off[0];
    count = (size_t)h.w * h.h;
    f = xx_image_add_frame(img, h.w, h.h);
    if (!f) return XX_IMAGE_ERR_MEMORY;
    if (h.version == 2 && h.encoding == 2) {
        int fmt = h.alpha_encoding == 0 ? 1 : h.alpha_encoding == 1 ? 2 : h.alpha_encoding == 7 ? 3 : 0;
        if (!fmt) return XX_IMAGE_ERR_UNSUPPORTED;
        st = xx_image_block_decode(fmt == 1 ? XX_IMAGE_BLOCK_BC1 : fmt == 2 ? XX_IMAGE_BLOCK_BC2 : XX_IMAGE_BLOCK_BC3, src, h.len[0], h.w, h.h, 0, f->rgba);
        if (st != XX_IMAGE_OK) return st;
        if (fmt == 1 && h.alpha_bits == 0)
            for (i = 0; i < count; ++i) f->rgba[i * 4 + 3] = 255;
        comp = fmt == 1 ? "DXT1" : fmt == 2 ? "DXT3" : "DXT5";
        img->info.is_compressed = true;
    } else if (h.version == 2 && h.encoding == 3) {
        if ((uint64_t)count * 4U > h.len[0]) return XX_IMAGE_ERR_CORRUPT;
        for (i = 0; i < count; ++i) {
            f->rgba[i * 4] = src[i * 4 + 2];
            f->rgba[i * 4 + 1] = src[i * 4 + 1];
            f->rgba[i * 4 + 2] = src[i * 4];
            f->rgba[i * 4 + 3] = h.alpha_bits ? src[i * 4 + 3] : 255;
        }
    } else {
        const uint8_t *pal = d + h.table_at;
        size_t plane = h.alpha_bits ? (count * h.alpha_bits + 7U) / 8U : 0;
        bool has_plane = plane && (uint64_t)count + plane <= h.len[0];
        if (h.table_at + 1024 > n) return XX_IMAGE_ERR_CORRUPT;
        if (count > h.len[0]) return XX_IMAGE_ERR_CORRUPT;
        for (i = 0; i < 256; ++i)
            img->palette[i] = ((uint32_t)pal[i * 4 + 2] << 24) | ((uint32_t)pal[i * 4 + 1] << 16) | ((uint32_t)pal[i * 4] << 8) | (h.alpha_bits ? pal[i * 4 + 3] : 255U);
        img->palette_count = 256;
        for (i = 0; i < count; ++i) {
            const uint8_t *c = pal + src[i] * 4U;
            f->rgba[i * 4] = c[2];
            f->rgba[i * 4 + 1] = c[1];
            f->rgba[i * 4 + 2] = c[0];
            f->rgba[i * 4 + 3] = has_plane ? blp_alpha(src + count, h.alpha_bits, i) : (h.alpha_bits ? c[3] : 255);
        }
        img->info.palette_entries = 256;
    }
    img->info.color_model = h.alpha_bits ? XX_IMAGE_COLOR_RGBA : XX_IMAGE_COLOR_RGB;
    img->info.has_alpha = h.alpha_bits != 0;
    img->info.channels = h.alpha_bits ? 4 : 3;
    img->info.bits_per_sample = 8;
    img->info.bits_per_pixel = h.encoding == 3 ? 32 : 8;
    XX_IMAGE_SET_STR(img->info.compression, comp);
    XX_IMAGE_SET_STR(img->info.version, h.version == 1 ? "BLP1" : "BLP2");
    return XX_IMAGE_OK;
}

const xx_image_codec xx_image_codec_blp = {
    "blp",
    "Blizzard BLP texture",
    "blp",
    "image/x-blp",
    XX_IMAGE_CODEC_LOAD | XX_IMAGE_CODEC_INFO,
    XX_FILE_TYPE_BLIZZARD_BLP,
    blp_probe,
    blp_load,
    NULL
};
