/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * CIPA DC-007 Multi-Picture Object (.mpo), checks shared by the codec and the
 * reader.  The file is a JPEG whose APP2 segment "MPF\0" holds a TIFF-style
 * header and an MP Index IFD: tag 0xB001 NumberOfImages (LONG), tag 0xB002
 * MPEntry (UNDEFINED, 16 bytes per image: u32 attribute, u32 size, u32 offset
 * relative to the TIFF header, 0 for the first image, u16 dependent 1/2).
 * Only the APP segments before the first SOF/SOS are searched.
 */
#ifndef XX_CIPA_MPO_FORMAT_H
#define XX_CIPA_MPO_FORMAT_H

#include "xxfclib/formats/image/xx_image_codec.h"

#include <string.h>

#define MPO_MAX_IMAGES 64U

typedef struct mpo_info {
    unsigned count;
    uint32_t size[MPO_MAX_IMAGES];
    uint64_t offset[MPO_MAX_IMAGES]; /* absolute */
} mpo_info;

static XXFC_MAYBE_UNUSED uint32_t mpo_rd32(const uint8_t *p, bool be)
{
    return be ? xx_image_rd_u32be(p) : xx_image_rd_u32le(p);
}

static XXFC_MAYBE_UNUSED unsigned mpo_rd16(const uint8_t *p, bool be)
{
    return be ? xx_image_rd_u16be(p) : xx_image_rd_u16le(p);
}

/* Parses the MPF payload @p t (@p tn bytes, starting at the TIFF header, which
 * lies at absolute offset @p base); entries whose image lies outside total are
 * dropped.  *declared receives NumberOfImages. */
static XXFC_MAYBE_UNUSED bool mpo_parse_mpf(const uint8_t *t, size_t tn, uint64_t base, uint64_t total, mpo_info *mi, uint32_t *declared)
{
    size_t ifd, k, entries;
    bool be;
    uint32_t num = 0, eoff = 0, ecount = 0;
    memset(mi, 0, sizeof(*mi));
    if (declared) *declared = 0;
    if (tn < 8) return false;
    if (t[0] == 'M' && t[1] == 'M') be = true;
    else if (t[0] == 'I' && t[1] == 'I') be = false;
    else return false;
    if (mpo_rd16(t + 2, be) != 42) return false;
    ifd = mpo_rd32(t + 4, be);
    if (ifd + 2 > tn) return false;
    entries = mpo_rd16(t + ifd, be);
    if (ifd + 2 + entries * 12 > tn) return false;
    for (k = 0; k < entries; ++k) {
        const uint8_t *e = t + ifd + 2 + k * 12;
        unsigned tag = mpo_rd16(e, be);
        if (tag == 0xB001) num = mpo_rd32(e + 8, be);
        else if (tag == 0xB002) {
            ecount = mpo_rd32(e + 4, be);
            eoff = mpo_rd32(e + 8, be);
        }
    }
    if (num < 1 || num > 0x0FFFFFFFU || ecount != num * 16U || (uint64_t)eoff + ecount > tn) return false;
    if (declared) *declared = num;
    if (num > MPO_MAX_IMAGES) num = MPO_MAX_IMAGES;
    for (k = 0; k < num; ++k) {
        const uint8_t *e = t + eoff + k * 16;
        uint32_t size = mpo_rd32(e + 4, be), off = mpo_rd32(e + 8, be);
        uint64_t abs = k == 0 ? 0 : base + off;
        if (k == 0 && off != 0) return false;
        if (size < 4 || abs + size > total) continue;
        mi->size[mi->count] = size;
        mi->offset[mi->count] = abs;
        ++mi->count;
    }
    return mi->count > 0;
}

/* Parses the MP index; entries whose image lies outside total are dropped. */
static XXFC_MAYBE_UNUSED bool mpo_parse(const uint8_t *d, size_t n, uint64_t total, mpo_info *mi)
{
    size_t at = 2;
    memset(mi, 0, sizeof(*mi));
    if (n < 4 || d[0] != 0xFF || d[1] != 0xD8) return false;
    while (at + 4 <= n) {
        unsigned marker, len;
        if (d[at] != 0xFF) return false;
        marker = d[at + 1];
        if (marker == 0xFF) {
            ++at;
            continue;
        }
        if (marker == 0xDA || (marker >= 0xC0 && marker <= 0xCF && marker != 0xC4 && marker != 0xC8 && marker != 0xCC)) return false;
        len = xx_image_rd_u16be(d + at + 2);
        if (len < 2 || at + 2 + len > n) return false;
        if (marker == 0xE2 && len >= 2 + 4 + 8 && memcmp(d + at + 4, "MPF\0", 4) == 0) return mpo_parse_mpf(d + at + 8, len - 6, at + 8, total, mi, NULL);
        at += 2 + len;
    }
    return false;
}

/* Above the jpeg codec's 95 so MPO files reach this codec. */
static XXFC_MAYBE_UNUSED int mpo_probe(const uint8_t *d, size_t n)
{
    mpo_info mi;
    return mpo_parse(d, n, (uint64_t)-1, &mi) && mi.count >= 1 ? 97 : 0;
}

static XXFC_MAYBE_UNUSED bool mpo_reader_check(const uint8_t *d, size_t n, int64_t total, int64_t *size)
{
    mpo_info mi;
    unsigned k;
    uint64_t end = 0;
    if (!mpo_parse(d, n, (uint64_t)total, &mi)) return false;
    for (k = 0; k < mi.count; ++k)
        if (mi.offset[k] + mi.size[k] > end) end = mi.offset[k] + mi.size[k];
    *size = (int64_t)end;
    return true;
}

#endif
