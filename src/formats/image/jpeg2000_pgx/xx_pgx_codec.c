/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * PGX, the single-component test format of the JPEG 2000 verification model
 * (ISO/IEC 15444-4): a text line "PG <ML|LM> <+|-> <precision> <width>
 * <height>" and raw samples of 1, 2 or 4 bytes (precision 1..8, 9..16,
 * 17..32) in the given byte order.  Load only; the component is shown as
 * gray, signed samples are offset by half the range, and the precision is
 * scaled to 8 bits (v * 255 / max, rounded).
 */

#include "xxfclib/formats/image/xx_image_codec.h"

#include <string.h>

typedef struct pgx_header {
    bool big_endian, is_signed;
    uint32_t precision, width, height;
    size_t data_offset;
} pgx_header;

static bool pgx_number(const uint8_t *d, size_t n, size_t *p, uint32_t *out)
{
    uint64_t v = 0;
    size_t digits = 0;
    while (*p < n && (d[*p] == ' ' || d[*p] == '\t')) ++*p;
    while (*p < n && d[*p] >= '0' && d[*p] <= '9') {
        v = v * 10 + (uint64_t)(d[*p] - '0');
        if (v > 0x7fffffffU) return false;
        ++*p;
        ++digits;
    }
    *out = (uint32_t)v;
    return digits > 0;
}

static bool pgx_parse(const uint8_t *d, size_t n, pgx_header *h)
{
    size_t p = 2;
    if (n < 11 || d[0] != 'P' || d[1] != 'G' || d[2] != ' ') return false;
    while (p < n && d[p] == ' ') ++p;
    if (p + 2 > n) return false;
    if (d[p] == 'M' && d[p + 1] == 'L') h->big_endian = true;
    else if (d[p] == 'L' && d[p + 1] == 'M') h->big_endian = false;
    else return false;
    p += 2;
    while (p < n && d[p] == ' ') ++p;
    h->is_signed = false;
    if (p < n && (d[p] == '+' || d[p] == '-')) h->is_signed = d[p++] == '-';
    if (!pgx_number(d, n, &p, &h->precision) || !pgx_number(d, n, &p, &h->width) || !pgx_number(d, n, &p, &h->height)) return false;
    if (h->precision < 1 || h->precision > 32 || !h->width || !h->height) return false;
    if (p < n && d[p] == '\r') ++p;
    if (p >= n || d[p] != '\n') return false;
    h->data_offset = p + 1;
    return true;
}

static int pgx_probe(const uint8_t *d, size_t n)
{
    pgx_header h;
    return pgx_parse(d, n < 64 ? n : 64, &h) ? 90 : 0;
}

static xx_image_status pgx_load(const uint8_t *d, size_t n, const xx_image_load_options *o, xx_image *img)
{
    pgx_header h;
    xx_image_frame *f;
    xx_image_status st;
    size_t bytes, count, avail;
    uint64_t max;
    if (!pgx_parse(d, n < 64 ? n : 64, &h)) return XX_IMAGE_ERR_FORMAT;
    st = xx_image_check_dimensions(h.width, h.height, o);
    if (st != XX_IMAGE_OK) return st;
    bytes = h.precision <= 8 ? 1 : h.precision <= 16 ? 2 : 4;
    count = (size_t)h.width * h.height;
    avail = (n - h.data_offset) / bytes;
    if (avail == 0) return XX_IMAGE_ERR_CORRUPT;
    f = xx_image_add_frame(img, h.width, h.height);
    if (!f) return XX_IMAGE_ERR_MEMORY;
    max = ((uint64_t)1 << h.precision) - 1;
    for (size_t i = 0; i < count; ++i) {
        uint8_t *dst = f->rgba + i * 4;
        uint64_t v = 0;
        dst[3] = 255;
        if (i >= avail) continue; /* truncated: the rest stays black */
        if (bytes == 1) v = d[h.data_offset + i];
        else if (bytes == 2) v = h.big_endian ? xx_image_rd_u16be(d + h.data_offset + i * 2) : xx_image_rd_u16le(d + h.data_offset + i * 2);
        else v = h.big_endian ? xx_image_rd_u32be(d + h.data_offset + i * 4) : xx_image_rd_u32le(d + h.data_offset + i * 4);
        if (h.is_signed) v += (uint64_t)1 << (h.precision - 1); /* two's complement: offset by half the range */
        v &= max;
        dst[0] = dst[1] = dst[2] = (uint8_t)((v * 255 + max / 2) / max);
    }
    img->info.color_model = XX_IMAGE_COLOR_GRAY;
    img->info.channels = 1;
    img->info.bits_per_sample = h.precision;
    img->info.bits_per_pixel = h.precision;
    XX_IMAGE_SET_STR(img->info.compression, "none");
    if (!o->skip_metadata) {
        xx_image_add_prop_uint(img, "PGX", "precision", h.precision);
        xx_image_add_prop_bool(img, "PGX", "signed", h.is_signed);
        xx_image_add_prop_text(img, "PGX", "byte order", h.big_endian ? "big endian" : "little endian");
    }
    return XX_IMAGE_OK;
}

const xx_image_codec xx_image_codec_pgx = {"pgx", "JPEG 2000 PGX", "pgx", "image/x-pgx", XX_IMAGE_CODEC_LOAD | XX_IMAGE_CODEC_INFO,
                                           1074 /* XX_FILE_TYPE_JPEG2000_PGX */, pgx_probe, pgx_load, NULL};
