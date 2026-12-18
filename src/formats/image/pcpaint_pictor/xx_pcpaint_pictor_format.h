/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * PC Paint / Pictor pictures (.pic, .clp; Mouse Systems), checks shared by the
 * codec and the reader.  Little endian header: u16 0x1234, u16 width, u16
 * height, u16 x offset, u16 y offset, u8 plane info (low nibble bits per
 * plane, high nibble planes - 1), u8 0xFF marker, u8 video mode, u16 palette
 * type, u16 palette size, palette bytes, u16 block count (0 = raw data), then
 * RLE blocks.
 */
#ifndef XX_PCPAINT_PICTOR_FORMAT_H
#define XX_PCPAINT_PICTOR_FORMAT_H

#include "xxfclib/formats/image/xx_image_codec.h"

static XXFC_MAYBE_UNUSED bool pic_header_ok(const uint8_t *d, size_t n)
{
    unsigned bits, planes;
    if (n < 17 || xx_image_rd_u16le(d) != 0x1234U) return false;
    if (!xx_image_rd_u16le(d + 2) || !xx_image_rd_u16le(d + 4)) return false;
    bits = d[10] & 15U;
    planes = (d[10] >> 4) + 1U;
    if (bits != 1 && bits != 2 && bits != 4 && bits != 8) return false;
    if (bits * planes > 8) return false;
    if (d[11] != 0xFF) return false;
    if (xx_image_rd_u16le(d + 13) > 5) return false;
    return 17U + xx_image_rd_u16le(d + 15) + 2U <= n;
}

static XXFC_MAYBE_UNUSED int pic_probe(const uint8_t *d, size_t n)
{
    return pic_header_ok(d, n) ? 50 : 0;
}

static XXFC_MAYBE_UNUSED bool pic_reader_check(const uint8_t *d, size_t n, int64_t total, int64_t *size)
{
    if (!pic_header_ok(d, n) || total < 19) return false;
    *size = total;
    return true;
}

#endif
