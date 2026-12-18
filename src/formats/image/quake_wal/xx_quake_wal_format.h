/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Quake II texture (.wal) checks shared by the codec and the reader.  No
 * magic: char name[32], u32 width, u32 height, u32 offsets[4] of the four
 * mip levels (full, 1/2, 1/4, 1/8 size; 8-bit indices into the Quake II
 * palette, which is not stored), char next_name[32], u32 flags, contents,
 * value (100 bytes).  Accepted only when the mip offsets chain exactly.
 */
#ifndef XX_QUAKE_WAL_FORMAT_H
#define XX_QUAKE_WAL_FORMAT_H

#include "xxfclib/formats/image/xx_image_codec.h"

static XXFC_MAYBE_UNUSED bool wal_names_ok(const uint8_t *p)
{
    unsigned i;
    bool end = false;
    for (i = 0; i < 32; ++i) {
        if (p[i] == 0) end = true;
        else if (end || p[i] < 0x20 || p[i] > 0x7E) return false;
    }
    return true;
}

/* End of the last mip level, or 0 when d is not a .wal header. */
static XXFC_MAYBE_UNUSED uint64_t wal_end(const uint8_t *d, size_t n)
{
    uint32_t w, h;
    uint64_t off[4], size;
    unsigned k;
    if (n < 100 || !wal_names_ok(d) || !wal_names_ok(d + 56)) return 0;
    w = xx_image_rd_u32le(d + 32);
    h = xx_image_rd_u32le(d + 36);
    if (w == 0 || h == 0 || w > 8192 || h > 8192) return 0;
    for (k = 0; k < 4; ++k) off[k] = xx_image_rd_u32le(d + 40 + 4 * k);
    if (off[0] < 100) return 0;
    size = (uint64_t)w * h;
    for (k = 1; k < 4; ++k) {
        if (off[k] != off[k - 1] + size) return 0;
        size = (uint64_t)(w >> k) * (h >> k);
    }
    return off[3] + size;
}

static XXFC_MAYBE_UNUSED int wal_probe(const uint8_t *d, size_t n)
{
    uint64_t end = wal_end(d, n);
    return end && end <= n ? 60 : 0;
}

static XXFC_MAYBE_UNUSED bool wal_reader_check(const uint8_t *d, size_t n, int64_t total, int64_t *size)
{
    uint64_t end = wal_end(d, n);
    if (!end || end > (uint64_t)total) return false;
    *size = (int64_t)end;
    return true;
}

#endif
