/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Pixar Image Computer (.pxr / .picio) checks shared by the codec and the
 * reader: magic 80 E8 00 00, a 512-byte header (u16 LE height at 416, width at
 * 418, channel/depth description at 424 and 426); "dumped" pixel data at 1024.
 */
#ifndef XX_PIXAR_PXR_FORMAT_H
#define XX_PIXAR_PXR_FORMAT_H

#include "xxfclib/formats/image/xx_image_codec.h"

static XXFC_MAYBE_UNUSED int pxr_probe(const uint8_t *d, size_t n)
{
    if (n < 512 || d[0] != 0x80 || d[1] != 0xE8 || d[2] != 0 || d[3] != 0) return 0;
    if (!xx_image_rd_u16le(d + 416) || !xx_image_rd_u16le(d + 418)) return 0;
    return 90;
}

static XXFC_MAYBE_UNUSED bool pxr_reader_check(const uint8_t *d, size_t n, int64_t total, int64_t *size)
{
    if (pxr_probe(d, n) <= 0 || total < 1024) return false;
    *size = total;
    return true;
}

#endif
