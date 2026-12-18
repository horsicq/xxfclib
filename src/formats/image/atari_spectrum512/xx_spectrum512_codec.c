/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Spectrum 512 (Atari ST, Trio Engineering): 320x199 low-resolution pictures
 * with 48 palette entries per scan line.
 *
 * .spu (uncompressed, 51104 bytes): the 32000-byte interleaved low-resolution
 * screen (line 0 is not shown) then 199 x 48 palette words for lines 1..199.
 *
 * .spc (compressed): "SP" 0 0, u16 0, u32 bitmap length, u32 palette length,
 * then the bitmap: a PackBits-like stream (n >= 0: n + 1 literal bytes; n < 0:
 * the next byte 2 - n times) producing 31840 bytes that fill lines 1..199 one
 * bit plane at a time (the plane's word of each 16-pixel group, in screen
 * order); then the palettes: 597 records of a u16 mask (bit c set: colour c
 * is stored, else it is 0) followed by one word per set bit.
 *
 * Colour c of pixel x on a line uses palette entry c, c + 16 or c + 32:
 *   x1 = 10 * c + (c odd ? -5 : 1);  x >= x1 + 160: c + 32;  x >= x1: c + 16.
 * Colour 0 of each 16-colour set is shown black (the display routine keeps
 * it black; SPC files never store it, some SPU conversions hold junk there).
 * Load only.
 */

#include "xxfclib/formats/image/xx_image_codec.h"
#include "xx_spectrum512_format.h"

#include <stdlib.h>
#include <string.h>

/* Spectrum's bitmap RLE into planes; false when truncated. */
static bool spc_unpack_bitmap(const uint8_t *src, size_t n, uint8_t *scr)
{
    uint8_t *tmp = (uint8_t *)malloc(SPC_BITMAP_SIZE);
    size_t i = 0, o = 0, plane_bytes = SPC_BITMAP_SIZE / 4U, k;
    unsigned p;
    if (!tmp) return false;
    while (o < SPC_BITMAP_SIZE && i < n) {
        int c = (int8_t)src[i++];
        if (c >= 0) {
            size_t m = (size_t)c + 1U;
            if (m > n - i) m = n - i;
            if (m > SPC_BITMAP_SIZE - o) m = SPC_BITMAP_SIZE - o;
            memcpy(tmp + o, src + i, m);
            i += m;
            o += m;
        } else {
            size_t m = (size_t)(2 - c);
            if (i >= n) break;
            if (m > SPC_BITMAP_SIZE - o) m = SPC_BITMAP_SIZE - o;
            memset(tmp + o, src[i++], m);
            o += m;
        }
    }
    if (o < SPC_BITMAP_SIZE) memset(tmp + o, 0, SPC_BITMAP_SIZE - o);
    memset(scr, 0, 160);
    for (p = 0; p < 4; ++p) {
        const uint8_t *s = tmp + p * plane_bytes;
        for (k = 0; k < plane_bytes / 2U; ++k) {
            scr[160U + k * 8U + p * 2U] = s[k * 2U];
            scr[160U + k * 8U + p * 2U + 1U] = s[k * 2U + 1U];
        }
    }
    free(tmp);
    return o == SPC_BITMAP_SIZE;
}

/* 597 masked palettes into 9552 words (big endian); false when truncated. */
static bool spc_unpack_palettes(const uint8_t *src, size_t n, uint8_t *pal)
{
    size_t i = 0, r;
    for (r = 0; r < 597U; ++r) {
        unsigned mask, c;
        if (n - i < 2 || i > n) return false;
        mask = xx_image_rd_u16be(src + i);
        i += 2;
        for (c = 0; c < 16; ++c) {
            uint8_t *dst = pal + (r * 16U + c) * 2U;
            if (mask & (1U << c)) {
                if (n - i < 2) return false;
                dst[0] = src[i];
                dst[1] = src[i + 1];
                i += 2;
            } else {
                dst[0] = dst[1] = 0;
            }
        }
    }
    return true;
}

static xx_image_status spu_load(const uint8_t *d, size_t n, const xx_image_load_options *o, xx_image *img)
{
    uint32_t blen, plen;
    bool compressed = spc_header(d, n, &blen, &plen);
    const uint8_t *scr, *pal;
    uint8_t *buf = NULL;
    xx_image_frame *f;
    xx_image_status st;
    bool ste;
    uint32_t x, y;
    if (!compressed) {
        if (n < SPU_SIZE) return XX_IMAGE_ERR_CORRUPT;
        scr = d;
        pal = d + XX_ST_SCREEN_SIZE;
    } else {
        bool ok;
        buf = (uint8_t *)malloc(XX_ST_SCREEN_SIZE + SPU_PAL_SIZE);
        if (!buf) return XX_IMAGE_ERR_MEMORY;
        ok = spc_unpack_bitmap(d + 12, blen, buf);
        ok = spc_unpack_palettes(d + 12 + blen, plen, buf + XX_ST_SCREEN_SIZE) && ok;
        if (!ok) {
            free(buf);
            return XX_IMAGE_ERR_CORRUPT;
        }
        scr = buf;
        pal = buf + XX_ST_SCREEN_SIZE;
    }
    st = xx_image_check_dimensions(320, 199, o);
    if (st != XX_IMAGE_OK) {
        free(buf);
        return st;
    }
    f = xx_image_add_frame(img, 320, 199);
    if (!f) {
        free(buf);
        return XX_IMAGE_ERR_MEMORY;
    }
    ste = xx_st_palette_is_ste(pal, 199U * 48U);
    for (y = 0; y < 199; ++y) {
        const uint8_t *row = scr + (size_t)(y + 1) * 160U;
        const uint8_t *lp = pal + (size_t)y * 96U;
        uint8_t *dst = f->rgba + (size_t)y * 320U * 4U;
        for (x = 0; x < 320; ++x) {
            const uint8_t *grp = row + (x >> 4) * 8U;
            unsigned bit = 15U - (x & 15U), c = 0, p;
            int x1;
            for (p = 0; p < 4; ++p) c |= ((xx_image_rd_u16be(grp + p * 2U) >> bit) & 1U) << p;
            x1 = 10 * (int)c + ((c & 1U) ? -5 : 1);
            if ((int)x >= x1 + 160) c += 32;
            else if ((int)x >= x1) c += 16;
            /* colour 0 of every set is black on Spectrum 512 (SPC never stores it) */
            xx_image_put_rgba(dst + x * 4U, (c & 15U) ? xx_st_color(xx_image_rd_u16be(lp + c * 2U), ste) : 0x000000FFU);
        }
    }
    free(buf);
    img->info.color_model = XX_IMAGE_COLOR_INDEXED;
    img->info.bits_per_pixel = 4;
    img->info.bits_per_sample = 4;
    img->info.channels = 1;
    img->info.palette_entries = 199U * 48U;
    img->info.frame_count = 1;
    img->info.is_compressed = compressed;
    XX_IMAGE_SET_STR(img->info.compression, compressed ? "Spectrum RLE" : "none");
    XX_IMAGE_SET_STR(img->info.pixel_format, "ST low 4 planes, 48 colours per line");
    XX_IMAGE_SET_STR(img->info.version, compressed ? "SPC" : "SPU");
    if (!o->skip_metadata) {
        xx_image_add_prop_bool(img, "Spectrum 512", "compressed", compressed);
        if (compressed) {
            xx_image_add_prop_uint(img, "Spectrum 512", "bitmap length", blen);
            xx_image_add_prop_uint(img, "Spectrum 512", "palette length", plen);
        }
    }
    return XX_IMAGE_OK;
}

const xx_image_codec xx_image_codec_spectrum512 = {
    "spectrum512",
    "Spectrum 512 (Atari ST)",
    "spu;spc",
    "image/x-spectrum512",
    XX_IMAGE_CODEC_LOAD | XX_IMAGE_CODEC_INFO,
    XX_FILE_TYPE_ATARI_SPECTRUM512,
    spu_probe,
    spu_load,
    NULL
};
