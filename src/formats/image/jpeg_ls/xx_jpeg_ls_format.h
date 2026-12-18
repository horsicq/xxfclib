/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * JPEG-LS (ITU-T T.87 | ISO/IEC 14495-1) checks shared by the codec and the
 * reader: SOI, then marker segments (APPn, COM, LSE, DRI) up to the SOF55
 * frame header (FF F7: u16 length, u8 P, u16 height, u16 width, u8 Nf, Nf x
 * {Ci, Hi:Vi, Tq}).  A baseline/progressive JPEG SOF before SOF55 rejects.
 */
#ifndef XX_JPEG_LS_FORMAT_H
#define XX_JPEG_LS_FORMAT_H

#include "xxfclib/formats/image/xx_image_codec.h"

/* Offset of the SOF55 segment's length field, or 0. */
static XXFC_MAYBE_UNUSED size_t jls_find_sof(const uint8_t *d, size_t n)
{
    size_t at = 2;
    unsigned segments = 0;
    if (n < 4 || d[0] != 0xFF || d[1] != 0xD8) return 0;
    while (at + 4 <= n && segments++ < 256) {
        unsigned m, len;
        if (d[at] != 0xFF) return 0;
        m = d[at + 1];
        if (m == 0xFF) {
            ++at;
            continue;
        }
        len = xx_image_rd_u16be(d + at + 2);
        if (len < 2) return 0;
        if (m == 0xF7) {
            unsigned p, nf;
            if (len < 6 + 3 || at + 2 + len > n) return 0;
            p = d[at + 4];
            nf = d[at + 9];
            if (p < 2 || p > 16 || nf < 1 || nf > 4 || len != 6U + 3U * nf + 2U) return 0;
            return at + 2;
        }
        if ((m >= 0xE0 && m <= 0xEF) || m == 0xFE || m == 0xF8 || m == 0xDD) {
            at += 2U + len;
            continue;
        }
        return 0;
    }
    return 0;
}

static XXFC_MAYBE_UNUSED int jls_probe(const uint8_t *d, size_t n)
{
    return jls_find_sof(d, n) ? 96 : 0; /* above the jpeg codec's 95 */
}

static XXFC_MAYBE_UNUSED bool jls_reader_check(const uint8_t *d, size_t n, int64_t total, int64_t *size)
{
    if (!jls_find_sof(d, n)) return false;
    *size = total;
    return true;
}

#endif
