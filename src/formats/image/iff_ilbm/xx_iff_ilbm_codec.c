/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * EA IFF ILBM/PBM: scanline-interleaved planes, ByteRun1, HAM and EHB.
 * Palette-changing and non-RGB extensions are deliberately declined.
 */
#include "xxfclib/formats/image/xx_image_codec.h"
#include <stdlib.h>
#include <string.h>

static int ilbm_probe(const uint8_t *d, size_t n)
{
    size_t p = 12, end;
    if (n < 12 || memcmp(d, "FORM", 4) || xx_image_rd_u32be(d + 4) < 4 ||
        (memcmp(d + 8, "ILBM", 4) && memcmp(d + 8, "PBM ", 4))) return 0;
    end = 8 + (size_t)xx_image_rd_u32be(d + 4);
    if (end > n) end = n;
    for (unsigned chunks = 0; chunks < 4096 && xx_image_in_range(end, p, 8); ++chunks) {
        size_t z = xx_image_rd_u32be(d + p + 4);
        if (!memcmp(d + p, "BMHD", 4)) {
            if (z != 20 || !xx_image_in_range(end, p + 8, z)) return 0;
            return xx_image_rd_u16be(d + p + 8) && xx_image_rd_u16be(d + p + 10) &&
                   d[p + 16] && d[p + 16] <= 24 && d[p + 17] <= 2 && d[p + 18] <= 1 ? 100 : 0;
        }
        p += 8;
        if (!xx_image_in_range(end, p, z + (z & 1))) return 0;
        p += z + (z & 1);
    }
    return 0;
}

/* ByteRun1 packets cannot cross a plane scanline. Each iteration consumes
 * at least one source byte, including the -128 no-op. */
static bool ilbm_row(const uint8_t *src, size_t size, size_t *at, uint8_t *dst, size_t count, unsigned compression)
{
    size_t done = 0;
    if (!compression) {
        if (!xx_image_in_range(size, *at, count)) return false;
        memcpy(dst, src + *at, count);
        *at += count;
        return true;
    }
    while (done < count) {
        unsigned op, run;
        if (*at >= size) return false;
        op = src[(*at)++];
        if (op == 128) continue;
        run = op < 128 ? op + 1 : 257 - op;
        if (run > count - done) return false;
        if (op < 128) {
            if (!xx_image_in_range(size, *at, run)) return false;
            memcpy(dst + done, src + *at, run);
            *at += run;
        } else {
            if (*at >= size) return false;
            memset(dst + done, src[(*at)++], run);
        }
        done += run;
    }
    return true;
}

static xx_image_status ilbm_load(const uint8_t *d, size_t n, const xx_image_load_options *o, xx_image *img)
{
    const uint8_t *bmhd = NULL, *cmap = NULL, *body = NULL;
    size_t at, end, body_size = 0, colors = 0, used = 0, row, row_size;
    uint32_t w, h, mode = 0, palette[256], palette_size, chunks = 0;
    unsigned planes, mask, compression, transparent, ham, ehb;
    bool pbm, got_mode = false;
    uint8_t *scan;
    xx_image_frame *f;
    xx_image_status st;
    if (!ilbm_probe(d, n)) return XX_IMAGE_ERR_FORMAT;
    if (!xx_image_in_range(n, 8, xx_image_rd_u32be(d + 4))) return XX_IMAGE_ERR_CORRUPT;
    end = 8 + (size_t)xx_image_rd_u32be(d + 4);
    pbm = !memcmp(d + 8, "PBM ", 4);
    /* Some writers put the last odd chunk's zero pad outside the FORM size. */
    if ((end & 1U) && end < n && !d[end]) ++end;
    for (at = 12; at < end;) {
        uint32_t len;
        const uint8_t *tag;
        if (++chunks > 4096) return XX_IMAGE_ERR_LIMIT;
        if (!xx_image_in_range(end, at, 8)) return XX_IMAGE_ERR_CORRUPT;
        tag = d + at;
        len = xx_image_rd_u32be(tag + 4);
        at += 8;
        if (!xx_image_in_range(end, at, len) || ((len & 1) && !xx_image_in_range(end, at + len, 1))) return XX_IMAGE_ERR_CORRUPT;
        if (!memcmp(tag, "BMHD", 4)) {
            if (bmhd || len != 20) return XX_IMAGE_ERR_CORRUPT;
            bmhd = d + at;
        } else if (!memcmp(tag, "CMAP", 4)) {
            if (cmap || !len || len % 3 || len > 768) return XX_IMAGE_ERR_CORRUPT;
            cmap = d + at;
            colors = len / 3;
        } else if (!memcmp(tag, "CAMG", 4)) {
            if (got_mode || len != 4) return XX_IMAGE_ERR_CORRUPT;
            got_mode = true;
            mode = xx_image_rd_u32be(d + at);
        } else if (!memcmp(tag, "BODY", 4)) {
            if (body || !len) return XX_IMAGE_ERR_CORRUPT;
            body = d + at;
            body_size = len;
        } else if (!memcmp(tag, "PCHG", 4) || !memcmp(tag, "SHAM", 4) || !memcmp(tag, "CTBL", 4) ||
                   !memcmp(tag, "DYCP", 4) || !memcmp(tag, "DEST", 4) || !memcmp(tag, "DPEL", 4)) {
            return XX_IMAGE_ERR_UNSUPPORTED;
        }
        at += (size_t)len + (len & 1U);
    }
    if (!bmhd || !body) return XX_IMAGE_ERR_CORRUPT;
    w = xx_image_rd_u16be(bmhd);
    h = xx_image_rd_u16be(bmhd + 2);
    planes = bmhd[8]; mask = bmhd[9]; compression = bmhd[10];
    transparent = xx_image_rd_u16be(bmhd + 12);
    st = xx_image_check_dimensions(w, h, o);
    if (st != XX_IMAGE_OK) return st;
    if ((uint64_t)w * h > (UINT64_C(1) << 28)) return XX_IMAGE_ERR_LIMIT;
    if ((!planes || (planes > 8 && planes != 24)) || mask > 2 || compression > 1 || bmhd[11]) return XX_IMAGE_ERR_UNSUPPORTED;
    ham = (mode & 0x800U) != 0;
    ehb = (mode & 0x80U) != 0;
    if ((mode & 0x400U) || (ham && ehb) || (ham && planes != 6 && planes != 8) || (ehb && planes != 6) ||
        (planes == 24 && mask == 2) || (pbm && (planes != 8 || mask == 1 || ham || ehb))) return XX_IMAGE_ERR_UNSUPPORTED;
    /* No screen palette accompanies such indexed files. Default screen colors
     * depend on the originating application, so avoid inventing a palette. */
    if (planes != 24 && !cmap) return XX_IMAGE_ERR_UNSUPPORTED;
    palette_size = planes <= 8 ? (1U << planes) : 0;
    if (ham) palette_size = 1U << (planes - 2);
    if (ehb) palette_size = 32;
    if (cmap && colors < palette_size) {
        /* Reduced CMAPs are legal; reject only pixels that reference a missing entry. */
        palette_size = (uint32_t)colors;
    }
    for (uint32_t i = 0; i < 256; ++i) {
        unsigned gray = palette_size > 1 ? i * 255U / (palette_size - 1) : 0;
        palette[i] = cmap && i < colors ? ((uint32_t)cmap[i * 3] << 24) | ((uint32_t)cmap[i * 3 + 1] << 16) |
                     ((uint32_t)cmap[i * 3 + 2] << 8) | 255U : (gray << 24) | (gray << 16) | (gray << 8) | 255U;
    }
    if (ehb) {
        if (palette_size < 32) return XX_IMAGE_ERR_CORRUPT;
        for (unsigned i = 0; i < 32; ++i) palette[i + 32] = ((palette[i] >> 1) & 0x7f7f7f00U) | 255U;
        palette_size = 64;
    }
    row = pbm ? ((size_t)w + 1) & ~(size_t)1 : ((size_t)w + 15) / 16 * 2;
    row_size = row * (pbm ? 1 : planes + (mask == 1));
    {
        uint64_t raw_size = (uint64_t)row_size * h;
        uint64_t rows = (uint64_t)h * (pbm ? 1 : planes + (mask == 1));
        /* Even the most compact ByteRun1 packet emits at most 128 bytes
         * using two source bytes. Reject impossible headers before allocating
         * a potentially large output frame. Bound redundant no-op work too. */
        if ((!compression && body_size != raw_size) ||
            (compression && body_size < rows * ((row + 127) / 128) * 2)) return XX_IMAGE_ERR_CORRUPT;
        if (compression && body_size > raw_size * 2 + 4096) return XX_IMAGE_ERR_LIMIT;
    }
    scan = (uint8_t *)malloc(row_size);
    if (!scan) return XX_IMAGE_ERR_MEMORY;
    f = xx_image_add_frame(img, w, h);
    if (!f) { free(scan); return XX_IMAGE_ERR_MEMORY; }
    for (uint32_t y = 0; y < h; ++y) {
        uint32_t current = palette[0];
        unsigned row_planes = pbm ? 1 : planes + (mask == 1);
        for (unsigned p = 0; p < row_planes; ++p) {
            if (!ilbm_row(body, body_size, &used, scan + (size_t)p * row, row, compression)) {
                free(scan); return XX_IMAGE_ERR_CORRUPT;
            }
        }
        for (uint32_t x = 0; x < w; ++x) {
            uint32_t value = 0, color;
            uint8_t *pixel = f->rgba + ((size_t)y * w + x) * 4;
            if (pbm) value = scan[x];
            else for (unsigned p = 0; p < planes; ++p) value |= (uint32_t)((scan[(size_t)p * row + x / 8] >> (7 - (x & 7))) & 1U) << p;
            if (planes == 24) color = ((value & 255U) << 24) | ((value & 0xff00U) << 8) | ((value >> 8) & 0xff00U) | 255U;
            else if (ham) {
                unsigned bits = planes - 2, command = value >> bits, v = value & ((1U << bits) - 1);
                if (!command) {
                    if (v >= palette_size) { free(scan); return XX_IMAGE_ERR_CORRUPT; }
                    current = palette[v];
                } else {
                    unsigned shift = command == 1 ? 8 : command == 2 ? 24 : 16;
                    v = bits == 4 ? v * 17 : (v << 2) | (v >> 4);
                    current = (current & ~(255U << shift)) | ((uint32_t)v << shift);
                }
                color = current;
            } else {
                if (value >= palette_size) { free(scan); return XX_IMAGE_ERR_CORRUPT; }
                color = palette[value];
            }
            xx_image_put_rgba(pixel, color);
            if ((mask == 2 && value == transparent) || (mask == 1 && !(scan[(size_t)planes * row + x / 8] & (0x80U >> (x & 7))))) pixel[3] = 0;
        }
    }
    free(scan);
    while (used < body_size && compression && body[used] == 128) ++used;
    if (used != body_size) return XX_IMAGE_ERR_CORRUPT;
    img->info.color_model = planes == 24 || ham ? XX_IMAGE_COLOR_RGB : XX_IMAGE_COLOR_INDEXED;
    img->info.bits_per_pixel = planes;
    img->info.bits_per_sample = planes == 24 ? 8 : planes;
    img->info.channels = planes == 24 || ham ? 3 : 1;
    img->info.has_alpha = mask != 0;
    img->info.is_compressed = compression != 0;
    img->info.frame_count = 1;
    img->palette_count = planes == 24 ? 0 : palette_size;
    memcpy(img->palette, palette, img->palette_count * sizeof(uint32_t));
    img->info.palette_entries = img->palette_count;
    XX_IMAGE_SET_STR(img->info.compression, compression ? "ByteRun1" : "none");
    XX_IMAGE_SET_STR(img->info.pixel_format, ham ? (planes == 6 ? "HAM6" : "HAM8") : ehb ? "EHB" : pbm ? "chunky indexed8" : planes == 24 ? "planar RGB24" : "planar indexed");
    if (!o || !o->skip_metadata) {
        xx_image_add_prop_uint(img, "IFF", "CAMG", mode);
        xx_image_add_prop_uint(img, "IFF", "masking", mask);
    }
    return XX_IMAGE_OK;
}

const xx_image_codec xx_image_codec_iff_ilbm = {
    "iff_ilbm", "IFF ILBM / PBM", "ilbm;lbm;iff;bbm", "image/x-ilbm",
    XX_IMAGE_CODEC_LOAD | XX_IMAGE_CODEC_ALPHA | XX_IMAGE_CODEC_INFO,
    XX_FILE_TYPE_IFF_ILBM, ilbm_probe, ilbm_load, NULL};
