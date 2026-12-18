/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * DCX (multi-page PCX) checks shared by the codec and the reader: u32 LE
 * magic 987654321 (0x3ADE68B1), up to 1023 u32 page offsets ended by 0, each
 * pointing at a PCX image (manufacturer byte 0x0A).
 */
#ifndef XX_PCX_DCX_FORMAT_H
#define XX_PCX_DCX_FORMAT_H

#include "xxfclib/formats/image/xx_image_codec.h"

#define DCX_MAGIC 0x3ADE68B1U
#define DCX_MAX_PAGES 1023U

/* Number of pages (>= 1) or 0 when the header is not a DCX directory.
 * Offsets beyond n are only checked against total. */
static XXFC_MAYBE_UNUSED unsigned dcx_pages(const uint8_t *d, size_t n, uint64_t total)
{
    unsigned k;
    if (n < 8 || xx_image_rd_u32le(d) != DCX_MAGIC) return 0;
    for (k = 0; k < DCX_MAX_PAGES; ++k) {
        uint32_t off;
        if (8U + 4U * k > n) return 0;
        off = xx_image_rd_u32le(d + 4 + 4 * k);
        if (off == 0) break;
        if (off < 8U + 4U * (k + 1U) || off >= total) return 0;
        if (off < n && d[off] != 0x0A) return 0;
    }
    return k;
}

static XXFC_MAYBE_UNUSED int dcx_probe(const uint8_t *d, size_t n)
{
    return dcx_pages(d, n, n) ? 100 : 0;
}

static XXFC_MAYBE_UNUSED bool dcx_reader_check(const uint8_t *d, size_t n, int64_t total, int64_t *size)
{
    if (!dcx_pages(d, n, (uint64_t)total)) return false;
    *size = total;
    return true;
}

#endif
