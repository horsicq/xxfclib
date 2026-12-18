/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * MacPaint documents (.pntg, .mac), checks shared by the codec and the
 * reader.  An optional 128-byte MacBinary header (type "PNTG" at 65), then a
 * 512-byte header (u32 BE version 0, 2 or 3; 38 fill patterns of 8 bytes;
 * padding) and 720 scan lines of 72 bytes (576 x 720, 1 = black), PackBits
 * compressed.  No magic: accepted only when the version is valid and the
 * whole bitmap unpacks inside the file with at most 1 KiB left over.
 */
#ifndef XX_APPLE_MACPAINT_FORMAT_H
#define XX_APPLE_MACPAINT_FORMAT_H

#include "xxfclib/formats/image/xx_image_codec.h"

#include <string.h>

#define MAC_W 576U
#define MAC_H 720U
#define MAC_ROW 72U

/* Offset of the 512-byte header (0 or 128), or -1. */
static XXFC_MAYBE_UNUSED long mac_base(const uint8_t *d, size_t n)
{
    size_t base = 0;
    uint32_t v;
    if (n >= 128 + 512 && d[0] == 0 && d[1] >= 1 && d[1] <= 63 && memcmp(d + 65, "PNTG", 4) == 0) base = 128;
    if (n < base + 512) return -1;
    v = xx_image_rd_u32be(d + base);
    if (v != 0 && v != 2 && v != 3) return -1;
    return (long)base;
}

/* Unpacks the bitmap (out may be NULL); returns the end offset or 0. */
static XXFC_MAYBE_UNUSED size_t mac_unpack(const uint8_t *d, size_t n, size_t at, uint8_t *out)
{
    size_t total = (size_t)MAC_ROW * MAC_H, pos = 0;
    while (pos < total) {
        unsigned c;
        if (at >= n) return 0;
        c = d[at++];
        if (c < 128) {
            size_t k = c + 1U;
            if (at + k > n || pos + k > total) return 0;
            if (out) memcpy(out + pos, d + at, k);
            at += k;
            pos += k;
        } else if (c > 128) {
            size_t k = 257U - c;
            if (at >= n || pos + k > total) return 0;
            if (out) memset(out + pos, d[at], k);
            at++;
            pos += k;
        }
    }
    return at;
}

static XXFC_MAYBE_UNUSED bool mac_check(const uint8_t *d, size_t n, size_t *end)
{
    long base = mac_base(d, n);
    size_t e;
    if (base < 0) return false;
    e = mac_unpack(d, n, (size_t)base + 512U, NULL);
    if (!e || n - e > 1024) return false;
    if (end) *end = e;
    return true;
}

static XXFC_MAYBE_UNUSED int mac_probe(const uint8_t *d, size_t n)
{
    return mac_check(d, n, NULL) ? 40 : 0;
}

static XXFC_MAYBE_UNUSED bool mac_reader_check(const uint8_t *d, size_t n, int64_t total, int64_t *size)
{
    size_t e;
    if ((int64_t)n != total || !mac_check(d, n, &e)) return false;
    *size = total;
    return true;
}

#endif
