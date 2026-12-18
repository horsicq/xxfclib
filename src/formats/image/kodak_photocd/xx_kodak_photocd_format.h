/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Kodak Photo CD image packs (.pcd), checks shared by the codec and the
 * reader: "PCD_IPI" at 0x800, the orientation in the low 2 bits of the byte
 * at 0xE02, the Base/16 (192 x 128) image at 0x2000, Base/4 (384 x 256) at
 * 0xB800 and Base (768 x 512) at 0x30000, each stored as pairs of rows
 * {Y row, Y row, C1 row of w/2, C2 row of w/2} (PhotoYCC 4:2:0).  The higher
 * resolutions (4Base, 16Base) are Huffman-coded residuals and not decoded.
 */
#ifndef XX_KODAK_PHOTOCD_FORMAT_H
#define XX_KODAK_PHOTOCD_FORMAT_H

#include "xxfclib/formats/image/xx_image_codec.h"

#include <string.h>

#define PCD_BASE_AT 0x30000U
#define PCD_BASE_W 768U
#define PCD_BASE_H 512U

static XXFC_MAYBE_UNUSED bool pcd_header_ok(const uint8_t *d, size_t n)
{
    return n >= 0x808 && memcmp(d + 0x800, "PCD_IPI", 7) == 0;
}

static XXFC_MAYBE_UNUSED int pcd_probe(const uint8_t *d, size_t n)
{
    return pcd_header_ok(d, n) ? 90 : 0;
}

static XXFC_MAYBE_UNUSED bool pcd_reader_check(const uint8_t *d, size_t n, int64_t total, int64_t *size)
{
    if (!pcd_header_ok(d, n) || total < (int64_t)(0xB800U + 384U * 256U * 3U / 2U)) return false;
    *size = total;
    return true;
}

#endif
