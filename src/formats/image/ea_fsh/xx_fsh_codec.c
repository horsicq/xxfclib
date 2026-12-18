/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Electronic Arts FSH / SHPI shape pack (Need for Speed, FIFA, SimCity 4...).
 *
 * "SHPI", file size, entry count, directory id ("G354", "GIMX", ...), then
 * the directory: a four-character name and an offset per entry.  An entry
 * starts with a 16-byte record header: code (low 7 bits; bit 7 = RefPack
 * compressed data), 24-bit offset of the next attached record (0 = none),
 * width, height, centre and position words; the pixels follow.  Attached
 * records carry a local palette, comments and so on.  A whole file may be
 * RefPack (QFS) compressed, with or without a 4-byte size in front.
 *
 * Load: every bitmap entry as a frame (the top level only).  Bitmap codes:
 * 0x7B 8-bit palette, 0x7D 32-bit BGRA, 0x7F 24-bit BGR, 0x7E 16-bit ARGB
 * 1555, 0x78 16-bit RGB 565, 0x6D 16-bit ARGB 4444, 0x60 DXT1, 0x61 DXT3,
 * 0x62 DXT5.  Palette codes: 0x24 24-bit RGB, 0x22 24-bit RGB with 6-bit
 * values, 0x2A 32-bit BGRA, 0x2D 16-bit ARGB 1555, 0x29 16-bit RGB 565.  An
 * 8-bit bitmap uses its attached palette, else the first palette entry of
 * the directory, else grey levels.
 */

#include "../xx_image_blocks.h"
#include "xxfclib/algo/ea/xx_ea.h"

#include <stdlib.h>
#include <string.h>

#define FSH_MAX_ENTRIES 4096U
#define FSH_MAX_UNPACKED ((size_t)256 << 20)

static bool fsh_is_refpack(const uint8_t *d, size_t n)
{
    /* signature, then a literal run command that starts with the magic */
    return n >= 10 && (d[0] & 0xFE) == 0x10 && d[1] == 0xFB && d[5] >= 0xE0 && d[5] <= 0xFB && memcmp(d + 6, "SHPI", 4) == 0;
}

static int fsh_probe(const uint8_t *d, size_t n)
{
    if (n >= 16 && memcmp(d, "SHPI", 4) == 0) {
        uint32_t count = xx_image_rd_u32le(d + 8);
        if (!count || count > 65536 || (size_t)count * 8 > n - 16) return 0;
        return 100;
    }
    if (fsh_is_refpack(d, n)) return 90;
    if (n >= 14 && fsh_is_refpack(d + 4, n - 4)) return 90;
    return 0;
}

static bool fsh_is_palette(unsigned code)
{
    return code == 0x22 || code == 0x24 || code == 0x29 || code == 0x2A || code == 0x2D;
}

/* Reads up to 256 colours of a palette record at @p at. */
static bool fsh_palette(const uint8_t *d, size_t n, size_t at, uint32_t *pal)
{
    unsigned code, bytes;
    uint32_t count;
    if (!xx_image_in_range(n, at, 16)) return false;
    code = d[at] & 0x7FU;
    if (!fsh_is_palette(code) || (d[at] & 0x80U)) return false;
    count = xx_image_rd_u16le(d + at + 4);
    if (count > 256) count = 256;
    bytes = (code == 0x22 || code == 0x24) ? 3U : (code == 0x2A ? 4U : 2U);
    if (!xx_image_in_range(n, at + 16, (size_t)count * bytes)) return false;
    for (uint32_t i = 0; i < 256; ++i) pal[i] = 0x000000FFU;
    for (uint32_t i = 0; i < count; ++i) {
        const uint8_t *p = d + at + 16 + (size_t)i * bytes;
        uint32_t r, g, b, a = 255, v;
        switch (code) {
        case 0x24:
            r = p[0];
            g = p[1];
            b = p[2];
            break;
        case 0x22:
            r = ((p[0] & 63U) << 2) | ((p[0] & 63U) >> 4);
            g = ((p[1] & 63U) << 2) | ((p[1] & 63U) >> 4);
            b = ((p[2] & 63U) << 2) | ((p[2] & 63U) >> 4);
            break;
        case 0x2A:
            b = p[0];
            g = p[1];
            r = p[2];
            a = p[3];
            break;
        case 0x2D:
            v = xx_image_rd_u16le(p);
            r = (v >> 10) & 31;
            g = (v >> 5) & 31;
            b = v & 31;
            r = (r << 3) | (r >> 2);
            g = (g << 3) | (g >> 2);
            b = (b << 3) | (b >> 2);
            a = (v & 0x8000U) ? 255U : 0U;
            break;
        default: /* 0x29 */
            v = xx_image_rd_u16le(p);
            r = (v >> 11) & 31;
            g = (v >> 5) & 63;
            b = v & 31;
            r = (r << 3) | (r >> 2);
            g = (g << 2) | (g >> 4);
            b = (b << 3) | (b >> 2);
            break;
        }
        pal[i] = (r << 24) | (g << 16) | (b << 8) | a;
    }
    return true;
}

static bool fsh_format(unsigned code, xx_image_texel_format *t)
{
    xx_image_layout *l = &t->layout;
    switch (code) {
    case 0x7B: return xx_image_layout_channels(l, "l", 1, XX_IMAGE_LAYOUT_UNORM, false); /* indices; mapped afterwards */
    case 0x7D: return xx_image_layout_channels(l, "bgra", 1, XX_IMAGE_LAYOUT_UNORM, false);
    case 0x7F: return xx_image_layout_channels(l, "bgr", 1, XX_IMAGE_LAYOUT_UNORM, false);
    case 0x7E: *l = (xx_image_layout)XX_IMAGE_LAYOUT_INIT(2, XX_IMAGE_LAYOUT_UNORM, 0, 10, 5, 5, 5, 0, 5, 15, 1); return true;
    case 0x78: *l = (xx_image_layout)XX_IMAGE_LAYOUT_INIT(2, XX_IMAGE_LAYOUT_UNORM, 0, 11, 5, 5, 6, 0, 5, 0, 0); return true;
    case 0x6D: *l = (xx_image_layout)XX_IMAGE_LAYOUT_INIT(2, XX_IMAGE_LAYOUT_UNORM, 0, 8, 4, 4, 4, 0, 4, 12, 4); return true;
    case 0x60: t->block = XX_IMAGE_BLOCK_BC1; return true;
    case 0x61: t->block = XX_IMAGE_BLOCK_BC2; return true;
    case 0x62: t->block = XX_IMAGE_BLOCK_BC3; return true;
    default: return false;
    }
}

static xx_image_status fsh_load_plain(const uint8_t *d, size_t n, const xx_image_load_options *o, xx_image *img)
{
    uint32_t count = xx_image_rd_u32le(d + 8), bitmaps = 0, first_code = 0;
    uint32_t global_pal[256], pal[256];
    bool have_global = false;
    xx_image_texel_format first_tf;
    xx_image_status st = XX_IMAGE_ERR_CORRUPT;
    memset(&first_tf, 0, sizeof(first_tf));
    if (count > FSH_MAX_ENTRIES) count = FSH_MAX_ENTRIES;
    if ((size_t)count * 8 > n - 16) return XX_IMAGE_ERR_CORRUPT;
    for (uint32_t i = 0; i < count && !have_global; ++i) have_global = fsh_palette(d, n, xx_image_rd_u32le(d + 16 + (size_t)i * 8 + 4), global_pal);
    for (uint32_t i = 0; i < count; ++i) {
        size_t at = xx_image_rd_u32le(d + 16 + (size_t)i * 8 + 4);
        unsigned code;
        uint32_t w, h;
        uint64_t need;
        xx_image_texel_format tf;
        const uint8_t *pix;
        size_t avail;
        uint8_t *unpacked = NULL;
        xx_image_status one;
        if (!xx_image_in_range(n, at, 16)) continue;
        code = d[at] & 0x7FU;
        memset(&tf, 0, sizeof(tf));
        if (!fsh_format(code, &tf)) continue; /* palettes, text, unknown records */
        ++bitmaps;
        w = xx_image_rd_u16le(d + at + 4);
        h = xx_image_rd_u16le(d + at + 6);
        need = xx_image_texel_level_size(&tf, w, h, 1);
        pix = d + at + 16;
        avail = n - at - 16;
        one = xx_image_check_dimensions(w, h, o);
        if (one == XX_IMAGE_OK && (d[at] & 0x80U)) { /* RefPack compressed pixels */
            size_t written = 0;
            one = XX_IMAGE_ERR_CORRUPT;
            if (need && need <= FSH_MAX_UNPACKED) {
                /* some writers store all mip levels in the stream: room for a full chain */
                size_t cap = (size_t)need * 2 + 64;
                unpacked = (uint8_t *)malloc(cap);
                if (!unpacked) one = XX_IMAGE_ERR_MEMORY;
                else if (xx_ea_refpack_decode_memory(pix, avail, unpacked, cap, &written) && written >= need) {
                    pix = unpacked;
                    avail = written;
                    one = XX_IMAGE_OK;
                }
            }
        }
        if (one == XX_IMAGE_OK) one = xx_image_texel_decode_frame(img, &tf, pix, avail, w, h, 1, o);
        free(unpacked);
        if (one != XX_IMAGE_OK) {
            st = one;
            if (one == XX_IMAGE_ERR_MEMORY || one == XX_IMAGE_ERR_LIMIT) break;
            continue; /* a damaged entry: the others are still shown */
        }
        if (code == 0x7B) { /* indices to colours */
            xx_image_frame *f = &img->frames[img->frame_count - 1];
            const uint32_t *use = have_global ? global_pal : NULL;
            size_t next = at;
            for (int guard = 0; guard < 16; ++guard) { /* attached records */
                uint32_t step = (uint32_t)d[next + 1] | ((uint32_t)d[next + 2] << 8) | ((uint32_t)d[next + 3] << 16);
                if (!step || step > n - next || !xx_image_in_range(n, next + step, 16)) break;
                next += step;
                if (fsh_palette(d, n, next, pal)) {
                    use = pal;
                    break;
                }
            }
            if (use) {
                for (size_t p = 0, np = (size_t)w * h; p < np; ++p) xx_image_put_rgba(f->rgba + p * 4, use[f->rgba[p * 4]]);
            }
        }
        if (img->frame_count == 1) {
            first_tf = tf;
            first_code = code;
        }
        if (o->first_frame_only) break;
    }
    if (!img->frame_count) return bitmaps ? st : XX_IMAGE_ERR_UNSUPPORTED;
    xx_image_texel_describe(img, &first_tf);
    if (first_code == 0x7B) {
        img->info.color_model = XX_IMAGE_COLOR_INDEXED;
        img->info.has_alpha = xx_image_frame_has_alpha(&img->frames[0]);
    }
    img->info.frame_count = (uint32_t)img->frame_count;
    if (!o->skip_metadata) {
        xx_image_add_prop_textn(img, "FSH", "directory id", (const char *)d + 12, 4);
        xx_image_add_prop_uint(img, "FSH", "entries", xx_image_rd_u32le(d + 8));
        xx_image_add_prop_uint(img, "FSH", "bitmaps", bitmaps);
        xx_image_add_prop_uint(img, "FSH", "first bitmap code", first_code);
    }
    return XX_IMAGE_OK;
}

static xx_image_status fsh_load(const uint8_t *d, size_t n, const xx_image_load_options *o, xx_image *img)
{
    size_t skip, produced = 0, consumed = 0, written = 0;
    uint8_t *plain;
    xx_image_status st;
    if (!fsh_probe(d, n)) return XX_IMAGE_ERR_FORMAT;
    if (memcmp(d, "SHPI", 4) == 0) return fsh_load_plain(d, n, o, img);
    skip = fsh_is_refpack(d, n) ? 0 : 4;
    if (!xx_ea_refpack_scan_memory(d + skip, n - skip, FSH_MAX_UNPACKED, &consumed, &produced) || produced < 16) return XX_IMAGE_ERR_CORRUPT;
    plain = (uint8_t *)malloc(produced);
    if (!plain) return XX_IMAGE_ERR_MEMORY;
    if (!xx_ea_refpack_decode_memory(d + skip, n - skip, plain, produced, &written) || written < 16 || memcmp(plain, "SHPI", 4) != 0) {
        free(plain);
        return XX_IMAGE_ERR_CORRUPT;
    }
    st = fsh_load_plain(plain, written, o, img);
    free(plain);
    if (st == XX_IMAGE_OK) {
        if (!o->skip_metadata) xx_image_add_prop_text(img, "FSH", "file compression", "RefPack (QFS)");
    }
    return st;
}

const xx_image_codec xx_image_codec_fsh = {"fsh", "Electronic Arts FSH", "fsh;qfs", "image/x-ea-fsh", XX_IMAGE_CODEC_LOAD | XX_IMAGE_CODEC_MULTIFRAME | XX_IMAGE_CODEC_INFO,
                                           1294 /* XX_FILE_TYPE_EA_FSH */, fsh_probe, fsh_load, NULL};
