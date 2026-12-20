/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * DirectDraw Surface (DDS) image format codec.
 * Load: uncompressed RGB / RGBA / luminance masks (8..32 bpp), 8-bit palette,
 * DXT1 (BC1 with 1-bit alpha), DXT2 / DXT3 (BC2), DXT4 / DXT5 (BC3), BC4 and
 * BC5 (ATI1 / ATI2, unsigned and signed), DX10 header with R8G8B8A8, B8G8R8A8,
 * B8G8R8X8, R8, R8G8 and BC1..BC7.  The block formats are decoded by the
 * shared decoders of xx_image_blocks.h.
 * Every face / array slice and mip level is a frame (face 0 level 0 first,
 * then its smaller levels, then the next face); mipmaps, cubemap flag and
 * fourcc go to the props.
 * Save: uncompressed 32-bit BGRA (A8R8G8B8 masks).  With options->all_frames
 * the frames are written as mip levels and array slices when their sizes
 * form such a set (see dds_save_shape; several slices need the DX10 header,
 * then R8G8B8A8), else only the selected frame.
 */

#include "xxfclib/formats/image/xx_image_codec.h"
#include "../xx_image_blocks.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define DDS_MAGIC 0x20534444U /* "DDS " */

static int dds_probe(const uint8_t *d, size_t n)
{
    if (n < 128) return 0;
    if (xx_image_rd_u32le(d) != DDS_MAGIC) return 0;
    if (xx_image_rd_u32le(d + 4) != 124) return 0;
    return 95;
}

static unsigned dds_mask_shift(uint32_t m)
{
    unsigned s = 0;
    if (!m) return 0;
    while (!(m & 1)) {
        m >>= 1;
        ++s;
    }
    return s;
}

static unsigned dds_mask_bits(uint32_t m)
{
    unsigned b = 0;
    m >>= dds_mask_shift(m);
    while (m & 1) {
        m >>= 1;
        ++b;
    }
    return b;
}

static uint8_t dds_scale(uint32_t v, unsigned bits)
{
    if (!bits) return 0;
    if (bits >= 8) return (uint8_t)(v >> (bits - 8));
    if (bits == 5) return (uint8_t)((v << 3) | (v >> 2));
    if (bits == 6) return (uint8_t)((v << 2) | (v >> 4));
    return (uint8_t)((v * 255U + ((1U << bits) - 1) / 2) / ((1U << bits) - 1));
}

/* Premultiplied alpha (DXT2 / DXT4) back to straight alpha. */
static void dds_unpremultiply(uint8_t *rgba, size_t px_count)
{
    for (size_t i = 0; i < px_count; ++i) {
        uint8_t *d = rgba + i * 4U;
        uint8_t a = d[3];
        if (a > 0U && a < 255U) {
            for (int ch = 0; ch < 3; ++ch) {
                uint32_t v = ((uint32_t)d[ch] * 255U) / a;
                d[ch] = (uint8_t)(v > 255U ? 255U : v);
            }
        }
    }
}

typedef enum dds_pix_fmt {
    DDS_FMT_UNKNOWN = 0,
    DDS_FMT_BC1,
    DDS_FMT_BC2,
    DDS_FMT_BC2_PREMUL,
    DDS_FMT_BC3,
    DDS_FMT_BC3_PREMUL,
    DDS_FMT_BC4U,
    DDS_FMT_BC4S,
    DDS_FMT_BC5U,
    DDS_FMT_BC5S,
    DDS_FMT_BC6U,
    DDS_FMT_BC6S,
    DDS_FMT_BC7,
    DDS_FMT_RGBA8,
    DDS_FMT_BGRA8,
    DDS_FMT_BGRX8,
    DDS_FMT_R8,
    DDS_FMT_R8G8,
    DDS_FMT_PAL8,
    DDS_FMT_MASK
} dds_pix_fmt;

static xx_image_block_format dds_block_format(dds_pix_fmt fmt)
{
    switch (fmt) {
    case DDS_FMT_BC1: return XX_IMAGE_BLOCK_BC1;
    case DDS_FMT_BC2:
    case DDS_FMT_BC2_PREMUL: return XX_IMAGE_BLOCK_BC2;
    case DDS_FMT_BC3:
    case DDS_FMT_BC3_PREMUL: return XX_IMAGE_BLOCK_BC3;
    case DDS_FMT_BC4U: return XX_IMAGE_BLOCK_BC4U;
    case DDS_FMT_BC4S: return XX_IMAGE_BLOCK_BC4S;
    case DDS_FMT_BC5U: return XX_IMAGE_BLOCK_BC5U;
    case DDS_FMT_BC5S: return XX_IMAGE_BLOCK_BC5S;
    case DDS_FMT_BC6U: return XX_IMAGE_BLOCK_BC6H_UF;
    case DDS_FMT_BC6S: return XX_IMAGE_BLOCK_BC6H_SF;
    case DDS_FMT_BC7: return XX_IMAGE_BLOCK_BC7;
    default: return XX_IMAGE_BLOCK_NONE;
    }
}

static bool dds_surface_size(dds_pix_fmt fmt, uint32_t w, uint32_t h, uint32_t rgb_bits, size_t *out_bytes)
{
    if (fmt >= DDS_FMT_BC1 && fmt <= DDS_FMT_BC7) {
        size_t bx = ((size_t)w + 3U) / 4U;
        size_t by = ((size_t)h + 3U) / 4U;
        size_t bpb = (fmt == DDS_FMT_BC1 || fmt == DDS_FMT_BC4U || fmt == DDS_FMT_BC4S) ? 8U : 16U;
        if (bx > SIZE_MAX / by || bx * by > SIZE_MAX / bpb) return false;
        *out_bytes = bx * by * bpb;
        return true;
    } else {
        size_t bpp_bytes = (fmt == DDS_FMT_RGBA8 || fmt == DDS_FMT_BGRA8 || fmt == DDS_FMT_BGRX8) ? 4U :
                           (fmt == DDS_FMT_R8G8) ? 2U :
                           (fmt == DDS_FMT_R8 || fmt == DDS_FMT_PAL8) ? 1U :
                           ((size_t)(rgb_bits + 7U) / 8U);
        if (bpp_bytes == 0 || (size_t)w > SIZE_MAX / bpp_bytes) return false;
        size_t row_bytes = (size_t)w * bpp_bytes;
        if (h != 0 && row_bytes > SIZE_MAX / h) return false;
        *out_bytes = row_bytes * h;
        return true;
    }
}

static xx_image_status dds_decode_surface(dds_pix_fmt fmt, const uint8_t *src, size_t src_size, uint32_t w, uint32_t h,
                               uint32_t pf_flags, uint32_t rgb_bits,
                               uint32_t r_mask, uint32_t g_mask, uint32_t b_mask, uint32_t a_mask,
                               const uint32_t pal[256], uint8_t *dst_rgba)
{
    size_t px_count = (size_t)w * h;

    if (fmt >= DDS_FMT_BC1 && fmt <= DDS_FMT_BC7) {
        xx_image_status st = xx_image_block_decode(dds_block_format(fmt), src, src_size, w, h, 0, dst_rgba);
        if (st != XX_IMAGE_OK) return st;
        if (fmt == DDS_FMT_BC2_PREMUL || fmt == DDS_FMT_BC3_PREMUL) dds_unpremultiply(dst_rgba, px_count);
        return XX_IMAGE_OK;
    }

    switch (fmt) {
    case DDS_FMT_RGBA8:
        memcpy(dst_rgba, src, px_count * 4U);
        break;
    case DDS_FMT_BGRA8:
        for (size_t i = 0; i < px_count; ++i) {
            dst_rgba[i * 4U]     = src[i * 4U + 2U];
            dst_rgba[i * 4U + 1] = src[i * 4U + 1U];
            dst_rgba[i * 4U + 2] = src[i * 4U];
            dst_rgba[i * 4U + 3] = src[i * 4U + 3U];
        }
        break;
    case DDS_FMT_BGRX8:
        for (size_t i = 0; i < px_count; ++i) {
            dst_rgba[i * 4U]     = src[i * 4U + 2U];
            dst_rgba[i * 4U + 1] = src[i * 4U + 1U];
            dst_rgba[i * 4U + 2] = src[i * 4U];
            dst_rgba[i * 4U + 3] = 255U;
        }
        break;
    case DDS_FMT_R8:
        for (size_t i = 0; i < px_count; ++i) {
            dst_rgba[i * 4U] = dst_rgba[i * 4U + 1] = dst_rgba[i * 4U + 2] = src[i];
            dst_rgba[i * 4U + 3] = 255U;
        }
        break;
    case DDS_FMT_R8G8:
        for (size_t i = 0; i < px_count; ++i) {
            dst_rgba[i * 4U]     = src[i * 2U];
            dst_rgba[i * 4U + 1] = src[i * 2U + 1U];
            dst_rgba[i * 4U + 2] = 0;
            dst_rgba[i * 4U + 3] = 255U;
        }
        break;
    case DDS_FMT_PAL8:
        for (size_t i = 0; i < px_count; ++i) {
            xx_image_put_rgba(dst_rgba + i * 4U, pal[src[i]]);
        }
        break;
    case DDS_FMT_MASK:
    default:
        {
            unsigned r_sh = dds_mask_shift(r_mask), g_sh = dds_mask_shift(g_mask);
            unsigned b_sh = dds_mask_shift(b_mask), a_sh = dds_mask_shift(a_mask);
            unsigned r_b = dds_mask_bits(r_mask), g_b = dds_mask_bits(g_mask);
            unsigned b_b = dds_mask_bits(b_mask), a_b = dds_mask_bits(a_mask);
            bool is_lum = (pf_flags & 0x20000U) != 0;
            bool is_alpha_only = ((pf_flags & 0x02U) != 0) && !is_lum && (pf_flags & 0x40U) == 0;
            bool use_alpha = (a_mask != 0) || is_alpha_only;
            size_t bpp_bytes = (rgb_bits + 7U) / 8U;
            size_t row_bytes = (size_t)w * bpp_bytes;

            for (uint32_t y = 0; y < h; ++y) {
                const uint8_t *src_row = src + (size_t)y * row_bytes;
                uint8_t *dst_row = dst_rgba + (size_t)y * w * 4U;
                for (uint32_t x = 0; x < w; ++x) {
                    uint32_t val = 0;
                    uint8_t *px = dst_row + (size_t)x * 4U;
                    if (rgb_bits == 8) {
                        val = src_row[x];
                    } else if (rgb_bits == 16) {
                        val = xx_image_rd_u16le(src_row + x * 2U);
                    } else if (rgb_bits == 24) {
                        val = (uint32_t)src_row[x * 3U] | ((uint32_t)src_row[x * 3U + 1] << 8) | ((uint32_t)src_row[x * 3U + 2] << 16);
                    } else {
                        val = xx_image_rd_u32le(src_row + x * 4U);
                    }

                    if (is_alpha_only) {
                        px[0] = px[1] = px[2] = 0;
                        px[3] = a_mask ? dds_scale((val & a_mask) >> a_sh, a_b) : (uint8_t)val;
                    } else if (is_lum) {
                        uint8_t lum = r_b ? dds_scale((val & r_mask) >> r_sh, r_b) : (uint8_t)val;
                        px[0] = px[1] = px[2] = lum;
                        px[3] = use_alpha ? dds_scale((val & a_mask) >> a_sh, a_b) : 255U;
                    } else {
                        px[0] = dds_scale((val & r_mask) >> r_sh, r_b);
                        px[1] = dds_scale((val & g_mask) >> g_sh, g_b);
                        px[2] = dds_scale((val & b_mask) >> b_sh, b_b);
                        px[3] = use_alpha ? dds_scale((val & a_mask) >> a_sh, a_b) : 255U;
                    }
                }
            }
        }
        break;
    }
    return XX_IMAGE_OK;
}

static xx_image_status dds_load(const uint8_t *d, size_t n, const xx_image_load_options *o, xx_image *img)
{
    uint32_t h, w, mipmaps, caps2;
    uint32_t pf_flags, fourcc, rgb_bits;
    uint32_t r_mask, g_mask, b_mask, a_mask;
    uint32_t dxgi_format = 0, misc_flag = 0, array_size = 1;
    bool has_dx10 = false;
    size_t data_off = 128;
    dds_pix_fmt fmt = DDS_FMT_UNKNOWN;
    bool fmt_has_alpha = false;
    const char *comp_str = "none";
    uint32_t pal[256];
    uint32_t face_count = 1, mip_count = 1, max_mips = 1;
    xx_image_status st;
    char fourcc_str[5] = "";
    const char *g = "DDS";

    if (dds_probe(d, n) == 0) return XX_IMAGE_ERR_FORMAT;

    h = xx_image_rd_u32le(d + 12);
    w = xx_image_rd_u32le(d + 16);
    mipmaps = xx_image_rd_u32le(d + 28);
    caps2 = xx_image_rd_u32le(d + 112);

    pf_flags = xx_image_rd_u32le(d + 80);
    fourcc = xx_image_rd_u32le(d + 84);
    rgb_bits = xx_image_rd_u32le(d + 88);
    r_mask = xx_image_rd_u32le(d + 92);
    g_mask = xx_image_rd_u32le(d + 96);
    b_mask = xx_image_rd_u32le(d + 100);
    a_mask = xx_image_rd_u32le(d + 104);

    st = xx_image_check_dimensions(w, h, o);
    if (st != XX_IMAGE_OK) return st;

    /* Handle DX10 header */
    if ((pf_flags & 0x04U) && fourcc == 0x30315844U) { /* "DX10" */
        if (n < 148U) return XX_IMAGE_ERR_CORRUPT;
        has_dx10 = true;
        dxgi_format = xx_image_rd_u32le(d + 128);
        misc_flag = xx_image_rd_u32le(d + 136);
        array_size = xx_image_rd_u32le(d + 140);
        if (array_size == 0) array_size = 1U;
        if (array_size > 256U) return XX_IMAGE_ERR_LIMIT;
        data_off = 148U;
    }

    memcpy(fourcc_str, d + 84, 4);
    fourcc_str[4] = '\0';

    memset(pal, 0, sizeof(pal));

    /* Resolve format descriptor */
    if (dxgi_format != 0U || (pf_flags & 0x04U)) {
        if (dxgi_format == 70U || dxgi_format == 71U || dxgi_format == 72U || fourcc == 0x31545844U) {
            fmt = DDS_FMT_BC1; fmt_has_alpha = true; comp_str = "DXT1";
        } else if (dxgi_format == 73U || dxgi_format == 74U || dxgi_format == 75U || fourcc == 0x32545844U || fourcc == 0x33545844U) {
            fmt = (fourcc == 0x32545844U) ? DDS_FMT_BC2_PREMUL : DDS_FMT_BC2;
            fmt_has_alpha = true;
            comp_str = (fourcc == 0x32545844U) ? "DXT2" : "DXT3";
        } else if (dxgi_format == 76U || dxgi_format == 77U || dxgi_format == 78U || fourcc == 0x34545844U || fourcc == 0x35545844U) {
            fmt = (fourcc == 0x34545844U) ? DDS_FMT_BC3_PREMUL : DDS_FMT_BC3;
            fmt_has_alpha = true;
            comp_str = (fourcc == 0x34545844U) ? "DXT4" : "DXT5";
        } else if (dxgi_format == 79U || dxgi_format == 80U || fourcc == 0x31495441U || fourcc == 0x55344342U) {
            fmt = DDS_FMT_BC4U; fmt_has_alpha = false; comp_str = "BC4";
        } else if (dxgi_format == 81U || fourcc == 0x53344342U) {
            fmt = DDS_FMT_BC4S; fmt_has_alpha = false; comp_str = "BC4S";
        } else if (dxgi_format == 82U || dxgi_format == 83U || fourcc == 0x32495441U || fourcc == 0x55354342U) {
            fmt = DDS_FMT_BC5U; fmt_has_alpha = false; comp_str = "BC5";
        } else if (dxgi_format == 84U || fourcc == 0x53354342U) {
            fmt = DDS_FMT_BC5S; fmt_has_alpha = false; comp_str = "BC5S";
        } else if (dxgi_format == 94U || dxgi_format == 95U) {
            fmt = DDS_FMT_BC6U; fmt_has_alpha = false; comp_str = "BC6H";
        } else if (dxgi_format == 96U) {
            fmt = DDS_FMT_BC6S; fmt_has_alpha = false; comp_str = "BC6HS";
        } else if (dxgi_format == 97U || dxgi_format == 98U || dxgi_format == 99U) {
            fmt = DDS_FMT_BC7; fmt_has_alpha = true; comp_str = "BC7";
        } else if (dxgi_format == 28U || dxgi_format == 29U) {
            fmt = DDS_FMT_RGBA8; fmt_has_alpha = true; comp_str = "none";
        } else if (dxgi_format == 87U || dxgi_format == 91U) {
            fmt = DDS_FMT_BGRA8; fmt_has_alpha = true; comp_str = "none";
        } else if (dxgi_format == 88U || dxgi_format == 93U) {
            fmt = DDS_FMT_BGRX8; fmt_has_alpha = false; comp_str = "none";
        } else if (dxgi_format == 61U) {
            fmt = DDS_FMT_R8; fmt_has_alpha = false; comp_str = "none";
        } else if (dxgi_format == 49U) {
            fmt = DDS_FMT_R8G8; fmt_has_alpha = false; comp_str = "none";
        } else {
            return XX_IMAGE_ERR_UNSUPPORTED;
        }
    } else if ((pf_flags & 0x20U) && rgb_bits == 8U) {
        if (!xx_image_in_range(n, data_off, 1024U)) return XX_IMAGE_ERR_CORRUPT;
        for (uint32_t i = 0; i < 256U; ++i) {
            const uint8_t *pe = d + data_off + i * 4U;
            pal[i] = ((uint32_t)pe[0] << 24) | ((uint32_t)pe[1] << 16) | ((uint32_t)pe[2] << 8) | 0xFFU;
        }
        memcpy(img->palette, pal, 256U * sizeof(uint32_t));
        img->palette_count = 256U;
        img->info.palette_entries = 256U;
        data_off += 1024U;
        fmt = DDS_FMT_PAL8;
        fmt_has_alpha = false;
        comp_str = "none";
    } else {
        if (rgb_bits != 8U && rgb_bits != 16U && rgb_bits != 24U && rgb_bits != 32U) {
            return XX_IMAGE_ERR_UNSUPPORTED;
        }
        fmt = DDS_FMT_MASK;
        fmt_has_alpha = (a_mask != 0U) || ((pf_flags & 0x01U) != 0U) ||
                        (((pf_flags & 0x02U) != 0U) && ((pf_flags & 0x20000U) == 0U) && ((pf_flags & 0x40U) == 0U));
        comp_str = "none";
    }

    /* Compute face/array slice count and mipmap count */
    if (has_dx10) {
        bool cube = (misc_flag & 0x04U) != 0U;
        face_count = cube ? (array_size * 6U) : array_size;
    } else if (caps2 & 0x200U) {
        uint32_t bits = (caps2 >> 10U) & 0x3FU;
        uint32_t cnt = 0;
        for (uint32_t b = 0; b < 6U; ++b) {
            if (bits & (1U << b)) cnt++;
        }
        face_count = (cnt > 0U) ? cnt : 6U;
    }
    if (face_count > 1024U) return XX_IMAGE_ERR_LIMIT;

    {
        uint32_t tw = w, th = h;
        max_mips = 1U;
        while (tw > 1U || th > 1U) {
            tw = (tw > 1U) ? (tw >> 1) : 1U;
            th = (th > 1U) ? (th >> 1) : 1U;
            max_mips++;
        }
        mip_count = (mipmaps > 1U) ? (mipmaps <= max_mips ? mipmaps : max_mips) : 1U;
    }

    {
        size_t pos = data_off;
        for (uint32_t face = 0; face < face_count; ++face) {
            uint32_t mw = w, mh = h;
            for (uint32_t mip = 0; mip < mip_count; ++mip) {
                size_t surf_bytes = 0;
                if (!dds_surface_size(fmt, mw, mh, rgb_bits, &surf_bytes)) return XX_IMAGE_ERR_CORRUPT;
                if (!xx_image_in_range(n, pos, surf_bytes)) {
                    if (face == 0U && mip == 0U) return XX_IMAGE_ERR_CORRUPT;
                    if (pos >= n) {
                        face = face_count;
                        break;
                    }
                    return XX_IMAGE_ERR_CORRUPT;
                }
                st = xx_image_check_dimensions(mw, mh, o);
                if (st != XX_IMAGE_OK) return st;

                xx_image_frame *f = xx_image_add_frame(img, mw, mh);
                if (!f) return XX_IMAGE_ERR_MEMORY;

                st = dds_decode_surface(fmt, d + pos, surf_bytes, mw, mh, pf_flags, rgb_bits,
                                        r_mask, g_mask, b_mask, a_mask, pal, f->rgba);
                if (st != XX_IMAGE_OK) return st;
                pos += surf_bytes;

                if (o->first_frame_only) {
                    face = face_count;
                    break;
                }
                mw = (mw > 1U) ? (mw >> 1) : 1U;
                mh = (mh > 1U) ? (mh >> 1) : 1U;
            }
        }
    }

    if (img->frame_count == 0) return XX_IMAGE_ERR_CORRUPT;

    img->info.has_alpha = fmt_has_alpha;
    XX_IMAGE_SET_STR(img->info.compression, comp_str);
    img->info.color_model = (fmt == DDS_FMT_PAL8) ? XX_IMAGE_COLOR_INDEXED :
                            (fmt_has_alpha ? XX_IMAGE_COLOR_RGBA : XX_IMAGE_COLOR_RGB);
    img->info.channels = fmt_has_alpha ? 4U : 3U;
    img->info.bits_per_pixel = 32U;
    img->info.bits_per_sample = 8U;
    img->info.frame_count = (uint32_t)img->frame_count;
    img->info.mipmap_count = mipmaps;
    img->info.is_compressed = (fmt >= DDS_FMT_BC1 && fmt <= DDS_FMT_BC7);

    if (!o->skip_metadata) {
        xx_image_add_prop_uint(img, g, "mipmaps", mipmaps);
        if (fourcc) xx_image_add_prop_text(img, g, "fourcc", fourcc_str);
        if ((caps2 & 0x200U) || (has_dx10 && (misc_flag & 0x04U))) xx_image_add_prop_bool(img, g, "cubemap", true);
        if (dxgi_format) xx_image_add_prop_uint(img, g, "dxgi format", dxgi_format);
    }

    return XX_IMAGE_OK;
}

/* How the frames of an image fit a DDS, in the order the loader gives them:
 * *slices array slices, each one a full-size frame followed by its *mips - 1
 * halved levels (a level is max(1, previous / 2) on both sides).  One slice
 * is a plain texture with mipmaps; several need the DX10 header.  False when
 * the frame sizes are not such a set (DDS cannot hold them). */
static bool dds_save_shape(const xx_image *img, uint32_t *slices, uint32_t *mips)
{
    size_t n = img->frame_count, m = 1;
    const xx_image_frame *fr = img->frames;
    if (n < 1) return false;
    while (m < n && (fr[m - 1].width > 1U || fr[m - 1].height > 1U) && fr[m].width == (fr[m - 1].width > 1U ? fr[m - 1].width >> 1 : 1U) &&
           fr[m].height == (fr[m - 1].height > 1U ? fr[m - 1].height >> 1 : 1U))
        ++m;
    if (n % m != 0 || n / m > 256U) return false; /* 256: the loader's array limit */
    for (size_t i = m; i < n; ++i)
        if (fr[i].width != fr[i % m].width || fr[i].height != fr[i % m].height) return false;
    *slices = (uint32_t)(n / m);
    *mips = (uint32_t)m;
    return true;
}

static xx_image_status dds_save(const xx_image *img, const xx_image_save_options *o, xx_image_buffer *out)
{
    const xx_image_frame *f = xx_image_save_frame(img, o);
    uint32_t w, h, slices = 1, mips = 1;
    size_t first = 0, count = 1;
    uint64_t total_data = 0;
    bool dx10;

    if (!f) return XX_IMAGE_ERR_ARGUMENT;
    if (o && o->all_frames && img->frame_count > 1 && dds_save_shape(img, &slices, &mips)) {
        f = &img->frames[0];
        count = img->frame_count;
    } else {
        first = (size_t)(f - img->frames);
        slices = mips = 1;
    }
    dx10 = slices > 1;
    w = f->width;
    h = f->height;
    if (w == 0 || h == 0 || (uint64_t)w * h > 0x7FFFFFFF) return XX_IMAGE_ERR_LIMIT;
    for (size_t i = 0; i < count; ++i) total_data += (uint64_t)img->frames[first + i].width * img->frames[first + i].height * 4U;
    if (total_data > 0xFFFFFFFFULL - 148 || total_data > SIZE_MAX - 148) return XX_IMAGE_ERR_LIMIT;

    /* 128-byte DDS Header */
    xx_image_buf_u32le(out, DDS_MAGIC);          /* dwMagic */
    xx_image_buf_u32le(out, 124);                /* dwSize */
    xx_image_buf_u32le(out, 0x100F | (mips > 1 ? 0x20000U : 0U)); /* dwFlags: CAPS|HEIGHT|WIDTH|PITCH|PIXELFORMAT [|MIPMAPCOUNT] */
    xx_image_buf_u32le(out, h);                  /* dwHeight */
    xx_image_buf_u32le(out, w);                  /* dwWidth */
    xx_image_buf_u32le(out, w * 4U);             /* dwPitchOrLinearSize */
    xx_image_buf_u32le(out, 0);                  /* dwDepth */
    xx_image_buf_u32le(out, mips > 1 ? mips : 0);/* dwMipMapCount */
    xx_image_buf_fill(out, 0, 11 * 4);           /* dwReserved1 */

    /* DDS_PIXELFORMAT (32 bytes) */
    xx_image_buf_u32le(out, 32);                 /* dwSize */
    if (dx10) {
        xx_image_buf_u32le(out, 0x04);           /* dwFlags: DDPF_FOURCC */
        xx_image_buf_u32le(out, 0x30315844U);    /* dwFourCC "DX10" */
        xx_image_buf_fill(out, 0, 5 * 4);        /* bit count and masks: unused */
    } else {
        xx_image_buf_u32le(out, 0x41);           /* dwFlags: DDPF_RGB | DDPF_ALPHAPIXELS */
        xx_image_buf_u32le(out, 0);              /* dwFourCC */
        xx_image_buf_u32le(out, 32);             /* dwRGBBitCount */
        xx_image_buf_u32le(out, 0x00FF0000);     /* dwRBitMask */
        xx_image_buf_u32le(out, 0x0000FF00);     /* dwGBitMask */
        xx_image_buf_u32le(out, 0x000000FF);     /* dwBBitMask */
        xx_image_buf_u32le(out, 0xFF000000);     /* dwABitMask */
    }

    /* dwCaps: DDSCAPS_TEXTURE [| COMPLEX] [| MIPMAP] */
    xx_image_buf_u32le(out, 0x1000U | (count > 1 ? 0x08U : 0U) | (mips > 1 ? 0x400000U : 0U));
    xx_image_buf_fill(out, 0, 4 * 4);            /* dwCaps2..dwReserved2 */

    if (dx10) {                                  /* DDS_HEADER_DXT10 */
        xx_image_buf_u32le(out, 28);             /* DXGI_FORMAT_R8G8B8A8_UNORM */
        xx_image_buf_u32le(out, 3);              /* D3D10_RESOURCE_DIMENSION_TEXTURE2D */
        xx_image_buf_u32le(out, 0);              /* miscFlag */
        xx_image_buf_u32le(out, slices);         /* arraySize */
        xx_image_buf_u32le(out, 0);              /* miscFlags2 */
    }

    /* Write 32-bit uncompressed pixels (top-down): BGRA for the mask header, RGBA for DX10 */
    if (!xx_image_buf_reserve(out, out->size + (size_t)total_data)) return XX_IMAGE_ERR_MEMORY;

    for (size_t i = 0; i < count; ++i) {
        const xx_image_frame *fi = &img->frames[first + i];
        size_t px_count = (size_t)fi->width * fi->height;
        uint8_t *dst = out->data + out->size;
        if (dx10) memcpy(dst, fi->rgba, px_count * 4);
        for (size_t k = 0; !dx10 && k < px_count; ++k) {
            const uint8_t *px = fi->rgba + k * 4;
            dst[k * 4]     = px[2]; /* B */
            dst[k * 4 + 1] = px[1]; /* G */
            dst[k * 4 + 2] = px[0]; /* R */
            dst[k * 4 + 3] = px[3]; /* A */
        }
        out->size += px_count * 4;
    }

    return out->failed ? XX_IMAGE_ERR_MEMORY : XX_IMAGE_OK;
}

const xx_image_codec xx_image_codec_dds = {
    "dds",
    "DirectDraw Surface",
    "dds",
    "image/x-dds",
    XX_IMAGE_CODEC_LOAD | XX_IMAGE_CODEC_SAVE | XX_IMAGE_CODEC_ALPHA | XX_IMAGE_CODEC_MULTIFRAME | XX_IMAGE_CODEC_INFO,
    582,
    dds_probe,
    dds_load,
    dds_save
};
