/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * SPIDER (electron microscopy, Wadsworth Center) 2D images and image stacks.
 * The header is a record of 32-bit floats (big or little endian; the byte
 * order whose header validates is used).  1-based words: 2 NROW (height),
 * 5 IFORM (1 = 2D image), 12 NSAM (width), 13 LABREC, 22 LABBYT (header
 * bytes = LABREC * LENBYT), 23 LENBYT, 24 ISTACK, 26 MAXIM (images in a
 * stack), 27 IMGNUM.  Words 1, 2, 5, 12, 13, 22, 23 must be integers.
 * Pixels: NROW x NSAM float32 after the header; in a stack (ISTACK > 0) image
 * k (0-based) follows its own header at 2 * LABBYT + k * (LABBYT + NROW *
 * NSAM * 4).  Floats are tone-mapped to grey per frame (min..max, see
 * xx_image_tonemap.h).  Load only.
 */

#include "xxfclib/formats/image/xx_image_codec.h"
#include "../../image/xx_image_tonemap.h"

#include <stdlib.h>
#include <string.h>

static bool spi_int(double v)
{
    return xx_tm_finite(v) && v >= -2147483648.0 && v <= 2147483647.0 && (double)(long long)v == v;
}

/* Header length in bytes, or 0. h receives words 1..27 at h[1..27]. */
static size_t spi_header(const uint8_t *d, size_t n, bool be, double *h)
{
    static const int ints[] = {1, 2, 5, 12, 13, 22, 23};
    unsigned i;
    int iform;
    double labbyt;
    if (n < 27 * 4) return 0;
    h[0] = 99;
    for (i = 1; i <= 27; ++i) h[i] = xx_tm_f32(d + (i - 1) * 4, be);
    for (i = 0; i < 7; ++i)
        if (!spi_int(h[ints[i]])) return 0;
    iform = (int)h[5];
    if (iform != 1 && iform != 3 && iform != -11 && iform != -12 && iform != -21 && iform != -22) return 0;
    labbyt = h[22];
    if (labbyt != h[13] * h[23] || labbyt < 27 * 4 || labbyt > 1e9) return 0;
    return (size_t)labbyt;
}

static int spi_probe(const uint8_t *d, size_t n)
{
    double h[28];
    size_t len = spi_header(d, n, true, h);
    if (!len) len = spi_header(d, n, false, h);
    if (!len || (int)h[5] != 1 || h[2] < 1 || h[12] < 1) return 0;
    return 70;
}

static xx_image_status spi_load(const uint8_t *d, size_t n, const xx_image_load_options *o, xx_image *img)
{
    double h[28];
    bool be = true;
    size_t len = spi_header(d, n, true, h), count, k, images = 1, first;
    uint32_t w, ht;
    double *buf;
    xx_image_status st;
    if (!len) {
        be = false;
        len = spi_header(d, n, false, h);
    }
    if (!len) return n < 108 ? XX_IMAGE_ERR_CORRUPT : XX_IMAGE_ERR_FORMAT;
    if ((int)h[5] != 1) return XX_IMAGE_ERR_UNSUPPORTED; /* volumes and Fourier transforms */
    if (h[12] < 1 || h[2] < 1 || h[12] > 1e6 || h[2] > 1e6) return XX_IMAGE_ERR_CORRUPT;
    w = (uint32_t)h[12];
    ht = (uint32_t)h[2];
    st = xx_image_check_dimensions(w, ht, o);
    if (st != XX_IMAGE_OK) return st;
    count = (size_t)w * ht;
    first = len;
    if (spi_int(h[24]) && h[24] > 0 && spi_int(h[27]) && h[27] == 0) {
        images = (spi_int(h[26]) && h[26] >= 1 && h[26] < 1e6) ? (size_t)h[26] : 1;
        first = 2 * len;
    }
    buf = (double *)malloc(count * sizeof(double));
    if (!buf) return XX_IMAGE_ERR_MEMORY;
    for (k = 0; k < images; ++k) {
        size_t at = first + k * (len + count * 4), i;
        xx_image_frame *f;
        if (!xx_image_in_range(n, at, count * 4)) {
            if (k == 0) {
                free(buf);
                return XX_IMAGE_ERR_CORRUPT;
            }
            break;
        }
        for (i = 0; i < count; ++i) buf[i] = xx_tm_f32(d + at + i * 4, be);
        f = xx_image_add_frame(img, w, ht);
        if (!f) {
            free(buf);
            return XX_IMAGE_ERR_MEMORY;
        }
        xx_tm_gray(buf, count, f->rgba);
        if (o->first_frame_only) break;
        if ((uint64_t)(img->frame_count + 1) * count > xx_image_codec_max_pixels(o)) break;
    }
    free(buf);
    img->info.color_model = XX_IMAGE_COLOR_GRAY;
    img->info.channels = 1;
    img->info.bits_per_sample = 32;
    img->info.bits_per_pixel = 32;
    img->info.frame_count = (uint32_t)images;
    XX_IMAGE_SET_STR(img->info.compression, "none");
    XX_IMAGE_SET_STR(img->info.pixel_format, be ? "float32 BE (tone-mapped)" : "float32 LE (tone-mapped)");
    if (!o->skip_metadata) {
        xx_image_add_prop_uint(img, "SPIDER", "header bytes", len);
        xx_image_add_prop_int(img, "SPIDER", "iform", (int64_t)h[5]);
        xx_image_add_prop_bool(img, "SPIDER", "big endian", be);
        xx_image_add_prop_uint(img, "SPIDER", "images", images);
    }
    return XX_IMAGE_OK;
}

const xx_image_codec xx_image_codec_spider = {
    "spider",
    "SPIDER image",
    "spi;spider",
    "image/x-spider",
    XX_IMAGE_CODEC_LOAD | XX_IMAGE_CODEC_MULTIFRAME | XX_IMAGE_CODEC_INFO,
    XX_FILE_TYPE_MICROSCOPY_SPIDER,
    spi_probe,
    spi_load,
    NULL
};
