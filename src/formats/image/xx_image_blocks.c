/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Shared GPU texture decoders: BC1..BC7, ETC1 / ETC2 / EAC, ASTC (2D LDR),
 * PVRTC1, uncompressed layouts and the Nintendo GX tiled formats.  See
 * xx_image_blocks.h for the conventions.
 *
 * References: Microsoft "BC6H / BC7 Format" pages, Khronos Data Format
 * Specification 1.3 (S3TC, RGTC, BPTC, ETC1, ETC2, ASTC chapters), the
 * OpenGL ES 3.0 appendix C (ETC2 / EAC), Imagination's PVRTC description
 * ("Texture compression using low-frequency signal modulation", Fenney 2003)
 * and the behaviour of its reference decompressor.
 */

#include "xx_image_blocks.h"

#include <stdlib.h>
#include <string.h>

/* ========================================================================= */
/* helpers                                                                   */
/* ========================================================================= */

static uint8_t blk_clamp255(int v)
{
    return (uint8_t)(v < 0 ? 0 : (v > 255 ? 255 : v));
}

static void blk_put(uint8_t *p, int r, int g, int b, int a)
{
    p[0] = (uint8_t)r;
    p[1] = (uint8_t)g;
    p[2] = (uint8_t)b;
    p[3] = (uint8_t)a;
}

/* Bit reader over a little-endian bit stream (bit 0 = LSB of byte 0); reads
 * past @p end give zero bits. */
typedef struct blk_bits {
    const uint8_t *data;
    unsigned pos;
    unsigned end;
} blk_bits;

static unsigned blk_read(blk_bits *b, unsigned count)
{
    unsigned v = 0;
    for (unsigned i = 0; i < count; ++i) {
        if (b->pos < b->end) v |= (unsigned)((b->data[b->pos >> 3] >> (b->pos & 7)) & 1U) << i;
        ++b->pos;
    }
    return v;
}

/* Half float to 0..255 scaled value (not rounded): negative and NaN give 0. */
static double blk_half_scaled(uint16_t h)
{
    unsigned e = (h >> 10) & 31U, m = h & 1023U;
    if (h & 0x8000U) return 0.0; /* negative (and -0) */
    if (e == 31) return m ? 0.0 : 255.0; /* NaN -> 0, +inf -> 255 */
    if (e == 0) return (double)m / 16777216.0 * 255.0; /* m * 2^-24 */
    if (e >= 15) return 255.0; /* >= 1.0 */
    return (double)(m + 1024U) / (double)(1UL << (25 - e)) * 255.0; /* (1 + m/1024) * 2^(e-15) */
}

uint8_t xx_image_half_to_u8(uint16_t h)
{
    return (uint8_t)(blk_half_scaled(h) + 0.5);
}

uint8_t xx_image_float_to_u8(uint32_t bits)
{
    float f;
    memcpy(&f, &bits, 4);
    if (!(f > 0.0f)) return 0; /* negative, zero, NaN */
    if (f >= 1.0f) return 255;
    return (uint8_t)(f * 255.0f + 0.5f);
}

/* ========================================================================= */
/* BC1 .. BC5                                                                */
/* ========================================================================= */

static void bc_color_table(const uint8_t *src, uint8_t pal[4][4], bool four, bool opaque)
{
    unsigned c0 = xx_image_rd_u16le(src), c1 = xx_image_rd_u16le(src + 2);
    unsigned r0 = (c0 >> 11) & 31, g0 = (c0 >> 5) & 63, b0 = c0 & 31;
    unsigned r1 = (c1 >> 11) & 31, g1 = (c1 >> 5) & 63, b1 = c1 & 31;
    blk_put(pal[0], (int)((r0 << 3) | (r0 >> 2)), (int)((g0 << 2) | (g0 >> 4)), (int)((b0 << 3) | (b0 >> 2)), 255);
    blk_put(pal[1], (int)((r1 << 3) | (r1 >> 2)), (int)((g1 << 2) | (g1 >> 4)), (int)((b1 << 3) | (b1 >> 2)), 255);
    if (four || c0 > c1) {
        for (int k = 0; k < 3; ++k) {
            pal[2][k] = (uint8_t)((2 * pal[0][k] + pal[1][k]) / 3);
            pal[3][k] = (uint8_t)((pal[0][k] + 2 * pal[1][k]) / 3);
        }
        pal[2][3] = pal[3][3] = 255;
    } else {
        for (int k = 0; k < 3; ++k) {
            pal[2][k] = (uint8_t)((pal[0][k] + pal[1][k]) / 2);
            pal[3][k] = 0;
        }
        pal[2][3] = 255;
        pal[3][3] = opaque ? 255 : 0;
    }
}

static void bc_color_block(const uint8_t *src, uint8_t *rgba, bool four, bool opaque)
{
    uint8_t pal[4][4];
    uint32_t code = xx_image_rd_u32le(src + 4);
    bc_color_table(src, pal, four, opaque);
    for (int i = 0; i < 16; ++i) memcpy(rgba + i * 4, pal[(code >> (2 * i)) & 3], 4);
}

/* The 8-value interpolated channel of BC3 alpha / BC4 / BC5. */
static void bc_alpha_values(const uint8_t *src, uint8_t out[16], bool is_signed)
{
    int a0 = src[0], a1 = src[1];
    uint8_t pal[8];
    uint64_t bits = 0;
    if (is_signed) { /* endpoints are int8; -1..1 maps to 0..255 */
        a0 = (int)(int8_t)src[0] + 128;
        a1 = (int)(int8_t)src[1] + 128;
    }
    pal[0] = (uint8_t)a0;
    pal[1] = (uint8_t)a1;
    if (a0 > a1) {
        for (int k = 1; k < 7; ++k) pal[k + 1] = (uint8_t)(((7 - k) * a0 + k * a1) / 7);
    } else {
        for (int k = 1; k < 5; ++k) pal[k + 1] = (uint8_t)(((5 - k) * a0 + k * a1) / 5);
        pal[6] = 0;
        pal[7] = 255;
    }
    for (int i = 0; i < 6; ++i) bits |= (uint64_t)src[2 + i] << (i * 8);
    for (int i = 0; i < 16; ++i) out[i] = pal[(bits >> (i * 3)) & 7];
}

void xx_image_bc1_block(const uint8_t *src, uint8_t *rgba, bool opaque)
{
    bc_color_block(src, rgba, false, opaque);
}

void xx_image_bc2_block(const uint8_t *src, uint8_t *rgba)
{
    bc_color_block(src + 8, rgba, true, true);
    for (int i = 0; i < 16; ++i) rgba[i * 4 + 3] = (uint8_t)(((src[i >> 1] >> ((i & 1) * 4)) & 15) * 17);
}

void xx_image_bc3_block(const uint8_t *src, uint8_t *rgba)
{
    uint8_t a[16];
    bc_color_block(src + 8, rgba, true, true);
    bc_alpha_values(src, a, false);
    for (int i = 0; i < 16; ++i) rgba[i * 4 + 3] = a[i];
}

void xx_image_bc4_block(const uint8_t *src, uint8_t *rgba, bool is_signed)
{
    uint8_t v[16];
    bc_alpha_values(src, v, is_signed);
    for (int i = 0; i < 16; ++i) blk_put(rgba + i * 4, v[i], v[i], v[i], 255);
}

void xx_image_bc5_block(const uint8_t *src, uint8_t *rgba, bool is_signed)
{
    uint8_t r[16], g[16];
    bc_alpha_values(src, r, is_signed);
    bc_alpha_values(src + 8, g, is_signed);
    for (int i = 0; i < 16; ++i) blk_put(rgba + i * 4, r[i], g[i], is_signed ? 128 : 0, 255);
}

/* ========================================================================= */
/* BC6H / BC7 (BPTC)                                                         */
/* ========================================================================= */

/* Subset of each pixel: 64 two-subset partitions, then 64 three-subset ones,
 * 2 bits per pixel, pixel 0 in the low bits. */
static const uint32_t bptc_part2[64] = {
    0x50505050U, 0x40404040U, 0x54545454U, 0x54505040U, 0x50404000U, 0x55545450U, 0x55545040U, 0x54504000U,
    0x50400000U, 0x55555450U, 0x55544000U, 0x54400000U, 0x55555440U, 0x55550000U, 0x55555500U, 0x55000000U,
    0x55150100U, 0x00004054U, 0x15010000U, 0x00405054U, 0x00004050U, 0x15050100U, 0x05010000U, 0x40505054U,
    0x00404050U, 0x05010100U, 0x14141414U, 0x05141450U, 0x01155440U, 0x00555500U, 0x15014054U, 0x05414150U,
    0x44444444U, 0x55005500U, 0x11441144U, 0x05055050U, 0x05500550U, 0x11114444U, 0x41144114U, 0x44111144U,
    0x15055054U, 0x01055040U, 0x05041050U, 0x05455150U, 0x14414114U, 0x50050550U, 0x41411414U, 0x00141400U,
    0x00041504U, 0x00105410U, 0x10541000U, 0x04150400U, 0x50410514U, 0x41051450U, 0x05415014U, 0x14054150U,
    0x41050514U, 0x41505014U, 0x40011554U, 0x54150140U, 0x50505500U, 0x00555050U, 0x15151010U, 0x54540404U,
};

static const uint32_t bptc_part3[64] = {
    0xAA685050U, 0x6A5A5040U, 0x5A5A4200U, 0x5450A0A8U, 0xA5A50000U, 0xA0A05050U, 0x5555A0A0U, 0x5A5A5050U,
    0xAA550000U, 0xAA555500U, 0xAAAA5500U, 0x90909090U, 0x94949494U, 0xA4A4A4A4U, 0xA9A59450U, 0x2A0A4250U,
    0xA5945040U, 0x0A425054U, 0xA5A5A500U, 0x55A0A0A0U, 0xA8A85454U, 0x6A6A4040U, 0xA4A45000U, 0x1A1A0500U,
    0x0050A4A4U, 0xAAA59090U, 0x14696914U, 0x69691400U, 0xA08585A0U, 0xAA821414U, 0x50A4A450U, 0x6A5A0200U,
    0xA9A58000U, 0x5090A0A8U, 0xA8A09050U, 0x24242424U, 0x00AA5500U, 0x24924924U, 0x24499224U, 0x50A50A50U,
    0x500AA550U, 0xAAAA4444U, 0x66660000U, 0xA5A0A5A0U, 0x50A050A0U, 0x69286928U, 0x44AAAA44U, 0x66666600U,
    0xAA444444U, 0x54A854A8U, 0x95809580U, 0x96969600U, 0xA85454A8U, 0x80959580U, 0xAA141414U, 0x96960000U,
    0xAAAA1414U, 0xA05050A0U, 0xA0A5A5A0U, 0x96000000U, 0x40804080U, 0xA9A8A9A8U, 0xAAAAAA44U, 0x2A4A5254U,
};

static const uint8_t bptc_anchor2[64] = {15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 2,  8,  2,  2,  8,
                                         8,  15, 2,  8,  2,  2,  8,  8,  2,  2,  15, 15, 6,  8,  2,  8,  15, 15, 2,  8,  2,  2,
                                         2,  15, 15, 6,  6,  2,  6,  8,  15, 15, 2,  2,  15, 15, 15, 15, 15, 2,  2,  15};
static const uint8_t bptc_anchor3a[64] = {3,  3,  15, 15, 8,  3,  15, 15, 8,  8,  6,  6,  6,  5,  3,  3,  3,  3,  8,  15, 3,  3,
                                          6,  10, 5,  8,  8,  6,  8,  5,  15, 15, 8,  15, 3,  5,  6,  10, 8,  15, 15, 3,  15, 5,
                                          15, 15, 15, 15, 3,  15, 5,  5,  5,  8,  5,  10, 5,  10, 8,  13, 15, 12, 3,  3};
static const uint8_t bptc_anchor3b[64] = {15, 8,  8,  3,  15, 15, 3,  8,  15, 15, 15, 15, 15, 15, 15, 8,  15, 8,  15, 3,  15, 8,
                                          15, 8,  3,  15, 6,  10, 15, 15, 10, 8,  15, 3,  15, 10, 10, 8,  9,  10, 6,  15, 8,  15,
                                          3,  6,  6,  8,  15, 3,  15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 3,  15, 15, 8};

static const uint8_t bptc_w2[4] = {0, 21, 43, 64};
static const uint8_t bptc_w3[8] = {0, 9, 18, 27, 37, 46, 55, 64};
static const uint8_t bptc_w4[16] = {0, 4, 9, 13, 17, 21, 26, 30, 34, 38, 43, 47, 51, 55, 60, 64};

static const uint8_t *bptc_weights(unsigned bits)
{
    return bits == 2 ? bptc_w2 : (bits == 3 ? bptc_w3 : bptc_w4);
}

void xx_image_bc7_block(const uint8_t *src, uint8_t *rgba)
{
    /* subsets, partition bits, rotation bits, index selection bit, colour
     * bits, alpha bits, endpoint p-bits, shared p-bits, index bits, index2 bits */
    static const uint8_t modes[8][10] = {{3, 4, 0, 0, 4, 0, 1, 0, 3, 0}, {2, 6, 0, 0, 6, 0, 0, 1, 3, 0}, {3, 6, 0, 0, 5, 0, 0, 0, 2, 0},
                                         {2, 6, 0, 0, 7, 0, 1, 0, 2, 0}, {1, 0, 2, 1, 5, 6, 0, 0, 2, 3}, {1, 0, 2, 0, 7, 8, 0, 0, 2, 2},
                                         {1, 0, 0, 0, 7, 7, 1, 0, 4, 0}, {2, 6, 0, 0, 5, 5, 1, 0, 2, 0}};
    blk_bits b = {src, 0, 128};
    unsigned mode = 0, subsets, partition, rotation, index_sel, cbits, abits, ib, ib2;
    unsigned ep[6][4];
    unsigned idx[16], idx2[16];
    uint32_t part;
    unsigned anchors[3] = {0, 0, 0};
    const uint8_t *m;
    while (mode < 8 && !blk_read(&b, 1)) ++mode;
    if (mode >= 8) { /* reserved: transparent black */
        memset(rgba, 0, 64);
        return;
    }
    m = modes[mode];
    subsets = m[0];
    partition = blk_read(&b, m[1]);
    rotation = blk_read(&b, m[2]);
    index_sel = blk_read(&b, m[3]);
    cbits = m[4];
    abits = m[5];
    ib = m[8];
    ib2 = m[9];
    for (unsigned c = 0; c < 3; ++c)
        for (unsigned e = 0; e < subsets * 2; ++e) ep[e][c] = blk_read(&b, cbits);
    for (unsigned e = 0; e < subsets * 2; ++e) ep[e][3] = abits ? blk_read(&b, abits) : 255;
    if (m[6]) {
        for (unsigned e = 0; e < subsets * 2; ++e) {
            unsigned p = blk_read(&b, 1);
            for (unsigned c = 0; c < 4; ++c)
                if (c < 3 || abits) ep[e][c] = (ep[e][c] << 1) | p;
        }
        ++cbits;
        if (abits) ++abits;
    } else if (m[7]) {
        for (unsigned s = 0; s < subsets; ++s) {
            unsigned p = blk_read(&b, 1);
            for (unsigned e = s * 2; e < s * 2 + 2; ++e)
                for (unsigned c = 0; c < 3; ++c) ep[e][c] = (ep[e][c] << 1) | p;
        }
        ++cbits;
    }
    for (unsigned e = 0; e < subsets * 2; ++e) {
        for (unsigned c = 0; c < 3; ++c) {
            ep[e][c] <<= 8 - cbits;
            ep[e][c] |= ep[e][c] >> cbits;
        }
        if (abits && abits < 8) {
            ep[e][3] <<= 8 - abits;
            ep[e][3] |= ep[e][3] >> abits;
        }
    }
    part = subsets == 1 ? 0 : (subsets == 2 ? bptc_part2[partition] : bptc_part3[partition]);
    if (subsets == 2) anchors[1] = bptc_anchor2[partition];
    if (subsets == 3) {
        anchors[1] = bptc_anchor3a[partition];
        anchors[2] = bptc_anchor3b[partition];
    }
    for (unsigned i = 0; i < 16; ++i) {
        unsigned s = (part >> (2 * i)) & 3;
        idx[i] = blk_read(&b, i == anchors[s] ? ib - 1 : ib);
    }
    for (unsigned i = 0; i < 16; ++i) idx2[i] = ib2 ? blk_read(&b, i == 0 ? ib2 - 1 : ib2) : 0;
    for (unsigned i = 0; i < 16; ++i) {
        unsigned s = (part >> (2 * i)) & 3;
        const unsigned *e0 = ep[s * 2], *e1 = ep[s * 2 + 1];
        unsigned wc, wa;
        unsigned px[4];
        if (!ib2) {
            wc = wa = bptc_weights(ib)[idx[i]];
        } else if (index_sel) {
            wc = bptc_weights(ib2)[idx2[i]];
            wa = bptc_weights(ib)[idx[i]];
        } else {
            wc = bptc_weights(ib)[idx[i]];
            wa = bptc_weights(ib2)[idx2[i]];
        }
        for (unsigned c = 0; c < 3; ++c) px[c] = (e0[c] * (64 - wc) + e1[c] * wc + 32) >> 6;
        px[3] = (e0[3] * (64 - wa) + e1[3] * wa + 32) >> 6;
        if (rotation) {
            unsigned t = px[3];
            px[3] = px[rotation - 1];
            px[rotation - 1] = t;
        }
        blk_put(rgba + i * 4, (int)px[0], (int)px[1], (int)px[2], (int)px[3]);
    }
}

/* BC6H mode descriptions.  Each mode lists where every header bit goes:
 * entries are (endpoint component, bit) in stream order after the mode bits.
 * Components: 0..2 = r/g/b of endpoint 0 (w), 3..5 = endpoint 1 (x),
 * 6..8 = endpoint 2 (y), 9..11 = endpoint 3 (z), 12 = partition (d). */
#define B6(c, bit) (uint8_t)(((c) << 4) | (bit))
enum { RW = 0, GW, BW, RX, GX, BX, RY, GY, BY, RZ, GZ, BZ, DD };

/* Expands a run c[hi:lo] (low bit first in the stream). */
#define B6R2(c, a) B6(c, a), B6(c, a + 1)
#define B6R3(c, a) B6R2(c, a), B6(c, a + 2)
#define B6R4(c, a) B6R2(c, a), B6R2(c, a + 2)
#define B6R5(c, a) B6R4(c, a), B6(c, a + 4)
#define B6R6(c, a) B6R4(c, a), B6R2(c, a + 4)
#define B6R7(c, a) B6R4(c, a), B6R3(c, a + 4)
#define B6R8(c, a) B6R4(c, a), B6R4(c, a + 4)
#define B6R9(c, a) B6R8(c, a), B6(c, a + 8)
#define B6R10(c, a) B6R8(c, a), B6R2(c, a + 8)

typedef struct bc6_mode {
    uint8_t mode_bits;  /* 2 or 5 */
    uint8_t regions;    /* 1 or 2 */
    uint8_t transformed;
    uint8_t ep_bits;    /* endpoint 0 precision */
    uint8_t delta[3];   /* r, g, b precision of the other endpoints */
    uint8_t count;      /* header entries */
    uint8_t map[80];
} bc6_mode;

static const bc6_mode bc6_modes[14] = {
    /* 0x00: 10 5 5 5 */
    {2, 2, 1, 10, {5, 5, 5}, 80, {B6(GY, 4), B6(BY, 4), B6(BZ, 4), B6R10(RW, 0), B6R10(GW, 0), B6R10(BW, 0), B6R5(RX, 0), B6(GZ, 4), B6R4(GY, 0),
                                  B6R5(GX, 0), B6(BZ, 0), B6R4(GZ, 0), B6R5(BX, 0), B6(BZ, 1), B6R4(BY, 0), B6R5(RY, 0), B6(BZ, 2), B6R5(RZ, 0),
                                  B6(BZ, 3), B6R5(DD, 0)}},
    /* 0x01: 7 6 6 6 */
    {2, 2, 1, 7, {6, 6, 6}, 80, {B6(GY, 5), B6(GZ, 4), B6(GZ, 5), B6R7(RW, 0), B6(BZ, 0), B6(BZ, 1), B6(BY, 4), B6R7(GW, 0), B6(BY, 5),
                                 B6(BZ, 2), B6(GY, 4), B6R7(BW, 0), B6(BZ, 3), B6(BZ, 5), B6(BZ, 4), B6R6(RX, 0), B6R4(GY, 0), B6R6(GX, 0),
                                 B6R4(GZ, 0), B6R6(BX, 0), B6R4(BY, 0), B6R6(RY, 0), B6R6(RZ, 0), B6R5(DD, 0)}},
    /* 0x02: 11 5 4 4 */
    {5, 2, 1, 11, {5, 4, 4}, 77, {B6R10(RW, 0), B6R10(GW, 0), B6R10(BW, 0), B6R5(RX, 0), B6(RW, 10), B6R4(GY, 0), B6R4(GX, 0), B6(GW, 10),
                                  B6(BZ, 0), B6R4(GZ, 0), B6R4(BX, 0), B6(BW, 10), B6(BZ, 1), B6R4(BY, 0), B6R5(RY, 0), B6(BZ, 2), B6R5(RZ, 0),
                                  B6(BZ, 3), B6R5(DD, 0)}},
    /* 0x06: 11 4 5 4 */
    {5, 2, 1, 11, {4, 5, 4}, 77, {B6R10(RW, 0), B6R10(GW, 0), B6R10(BW, 0), B6R4(RX, 0), B6(RW, 10), B6(GZ, 4), B6R4(GY, 0), B6R5(GX, 0),
                                  B6(GW, 10), B6R4(GZ, 0), B6R4(BX, 0), B6(BW, 10), B6(BZ, 1), B6R4(BY, 0), B6R4(RY, 0), B6(BZ, 0), B6(BZ, 2),
                                  B6R4(RZ, 0), B6(GY, 4), B6(BZ, 3), B6R5(DD, 0)}},
    /* 0x0A: 11 4 4 5 */
    {5, 2, 1, 11, {4, 4, 5}, 77, {B6R10(RW, 0), B6R10(GW, 0), B6R10(BW, 0), B6R4(RX, 0), B6(RW, 10), B6(BY, 4), B6R4(GY, 0), B6R4(GX, 0),
                                  B6(GW, 10), B6(BZ, 0), B6R4(GZ, 0), B6R5(BX, 0), B6(BW, 10), B6R4(BY, 0), B6R4(RY, 0), B6(BZ, 1), B6(BZ, 2),
                                  B6R4(RZ, 0), B6(BZ, 4), B6(BZ, 3), B6R5(DD, 0)}},
    /* 0x0E: 9 5 5 5 */
    {5, 2, 1, 9, {5, 5, 5}, 77, {B6R9(RW, 0), B6(BY, 4), B6R9(GW, 0), B6(GY, 4), B6R9(BW, 0), B6(BZ, 4), B6R5(RX, 0), B6(GZ, 4), B6R4(GY, 0),
                                 B6R5(GX, 0), B6(BZ, 0), B6R4(GZ, 0), B6R5(BX, 0), B6(BZ, 1), B6R4(BY, 0), B6R5(RY, 0), B6(BZ, 2), B6R5(RZ, 0),
                                 B6(BZ, 3), B6R5(DD, 0)}},
    /* 0x12: 8 6 5 5 */
    {5, 2, 1, 8, {6, 5, 5}, 77, {B6R8(RW, 0), B6(GZ, 4), B6(BY, 4), B6R8(GW, 0), B6(BZ, 2), B6(GY, 4), B6R8(BW, 0), B6(BZ, 3), B6(BZ, 4),
                                 B6R6(RX, 0), B6R4(GY, 0), B6R5(GX, 0), B6(BZ, 0), B6R4(GZ, 0), B6R5(BX, 0), B6(BZ, 1), B6R4(BY, 0), B6R6(RY, 0),
                                 B6R6(RZ, 0), B6R5(DD, 0)}},
    /* 0x16: 8 5 6 5 */
    {5, 2, 1, 8, {5, 6, 5}, 77, {B6R8(RW, 0), B6(BZ, 0), B6(BY, 4), B6R8(GW, 0), B6(GY, 5), B6(GY, 4), B6R8(BW, 0), B6(GZ, 5), B6(BZ, 4),
                                 B6R5(RX, 0), B6(GZ, 4), B6R4(GY, 0), B6R6(GX, 0), B6R4(GZ, 0), B6R5(BX, 0), B6(BZ, 1), B6R4(BY, 0), B6R5(RY, 0),
                                 B6(BZ, 2), B6R5(RZ, 0), B6(BZ, 3), B6R5(DD, 0)}},
    /* 0x1A: 8 5 5 6 */
    {5, 2, 1, 8, {5, 5, 6}, 77, {B6R8(RW, 0), B6(BZ, 1), B6(BY, 4), B6R8(GW, 0), B6(BY, 5), B6(GY, 4), B6R8(BW, 0), B6(BZ, 5), B6(BZ, 4),
                                 B6R5(RX, 0), B6(GZ, 4), B6R4(GY, 0), B6R5(GX, 0), B6(BZ, 0), B6R4(GZ, 0), B6R6(BX, 0), B6R4(BY, 0), B6R5(RY, 0),
                                 B6(BZ, 2), B6R5(RZ, 0), B6(BZ, 3), B6R5(DD, 0)}},
    /* 0x1E: 6 6 6 6, not transformed */
    {5, 2, 0, 6, {6, 6, 6}, 77, {B6R6(RW, 0), B6(GZ, 4), B6(BZ, 0), B6(BZ, 1), B6(BY, 4), B6R6(GW, 0), B6(GY, 5), B6(BY, 5), B6(BZ, 2),
                                 B6(GY, 4), B6R6(BW, 0), B6(GZ, 5), B6(BZ, 3), B6(BZ, 5), B6(BZ, 4), B6R6(RX, 0), B6R4(GY, 0), B6R6(GX, 0),
                                 B6R4(GZ, 0), B6R6(BX, 0), B6R4(BY, 0), B6R6(RY, 0), B6R6(RZ, 0), B6R5(DD, 0)}},
    /* 0x03: 10 10, not transformed */
    {5, 1, 0, 10, {10, 10, 10}, 60, {B6R10(RW, 0), B6R10(GW, 0), B6R10(BW, 0), B6R10(RX, 0), B6R10(GX, 0), B6R10(BX, 0)}},
    /* 0x07: 11 9 */
    {5, 1, 1, 11, {9, 9, 9}, 60, {B6R10(RW, 0), B6R10(GW, 0), B6R10(BW, 0), B6R9(RX, 0), B6(RW, 10), B6R9(GX, 0), B6(GW, 10), B6R9(BX, 0),
                                  B6(BW, 10)}},
    /* 0x0B: 12 8 */
    {5, 1, 1, 12, {8, 8, 8}, 60, {B6R10(RW, 0), B6R10(GW, 0), B6R10(BW, 0), B6R8(RX, 0), B6(RW, 11), B6(RW, 10), B6R8(GX, 0), B6(GW, 11),
                                  B6(GW, 10), B6R8(BX, 0), B6(BW, 11), B6(BW, 10)}},
    /* 0x0F: 16 4 */
    {5, 1, 1, 16, {4, 4, 4}, 60, {B6R10(RW, 0), B6R10(GW, 0), B6R10(BW, 0), B6R4(RX, 0), B6(RW, 15), B6(RW, 14), B6(RW, 13), B6(RW, 12),
                                  B6(RW, 11), B6(RW, 10), B6R4(GX, 0), B6(GW, 15), B6(GW, 14), B6(GW, 13), B6(GW, 12), B6(GW, 11), B6(GW, 10),
                                  B6R4(BX, 0), B6(BW, 15), B6(BW, 14), B6(BW, 13), B6(BW, 12), B6(BW, 11), B6(BW, 10)}},
};

static int bc6_sign_extend(int v, unsigned bits)
{
    int m = 1 << (bits - 1);
    v &= (1 << bits) - 1;
    return (v ^ m) - m;
}

static int bc6_unquantize(int v, unsigned bits, bool is_signed)
{
    if (!is_signed) {
        if (bits >= 15) return v;
        if (v == 0) return 0;
        if (v == (1 << bits) - 1) return 0xFFFF;
        return ((v << 16) + 0x8000) >> bits;
    } else {
        int s = 0, u;
        if (bits >= 16) return v;
        if (v < 0) {
            s = 1;
            v = -v;
        }
        if (v == 0) u = 0;
        else if (v >= (1 << (bits - 1)) - 1) u = 0x7FFF;
        else u = ((v << 15) + 0x4000) >> (bits - 1);
        return s ? -u : u;
    }
}

/* Interpolated 16-bit value to the bits of a half float. */
static uint16_t bc6_finish(int v, bool is_signed)
{
    if (!is_signed) return (uint16_t)((v * 31) >> 6);
    if (v < 0) return (uint16_t)(0x8000 | (((-v) * 31) >> 5));
    return (uint16_t)((v * 31) >> 5);
}

void xx_image_bc6h_block(const uint8_t *src, uint8_t *rgba, bool is_signed)
{
    static const int8_t mode_index[32] = {0, 1, 2, 10, 0, 1, 3, 11, 0, 1, 4, 12, 0, 1, 5, 13, 0, 1, 6, -1, 0, 1, 7, -1, 0, 1, 8, -1, 0, 1, 9, -1};
    blk_bits b = {src, 0, 128};
    int e[13];
    int mi = mode_index[src[0] & 31];
    const bc6_mode *m;
    unsigned partition, ib;
    uint32_t part;
    int ep[4][3];
    for (int i = 0; i < 16; ++i) blk_put(rgba + i * 4, 0, 0, 0, 255);
    if (mi < 0) return; /* reserved mode: black */
    m = &bc6_modes[mi];
    memset(e, 0, sizeof(e));
    blk_read(&b, m->mode_bits);
    for (unsigned i = 0; i < m->count; ++i) e[m->map[i] >> 4] |= (int)blk_read(&b, 1) << (m->map[i] & 15);
    partition = (unsigned)e[DD];
    for (int c = 0; c < 3; ++c) {
        ep[0][c] = e[c];
        if (is_signed) ep[0][c] = bc6_sign_extend(ep[0][c], m->ep_bits);
        for (unsigned k = 1; k < m->regions * 2U; ++k) {
            int v = e[k * 3 + (unsigned)c];
            if (m->transformed) {
                v = bc6_sign_extend(v, m->delta[c]);
                v = (ep[0][c] + v) & ((1 << m->ep_bits) - 1);
                if (is_signed) v = bc6_sign_extend(v, m->ep_bits);
            } else if (is_signed) {
                v = bc6_sign_extend(v, m->delta[c]);
            }
            ep[k][c] = v;
        }
    }
    for (unsigned k = 0; k < m->regions * 2U; ++k)
        for (int c = 0; c < 3; ++c) ep[k][c] = bc6_unquantize(ep[k][c], m->ep_bits, is_signed);
    part = m->regions == 2 ? bptc_part2[partition] : 0;
    ib = m->regions == 2 ? 3 : 4;
    for (unsigned i = 0; i < 16; ++i) {
        unsigned s = (part >> (2 * i)) & 3;
        unsigned anchor = s ? bptc_anchor2[partition] : 0;
        unsigned w = bptc_weights(ib)[blk_read(&b, i == anchor ? ib - 1 : ib)];
        for (int c = 0; c < 3; ++c) {
            int v = (ep[s * 2][c] * (int)(64 - w) + ep[s * 2 + 1][c] * (int)w + 32) >> 6;
            rgba[i * 4 + (unsigned)c] = (uint8_t)blk_half_scaled(bc6_finish(v, is_signed)); /* truncated, as other decoders do */
        }
    }
}

/* ========================================================================= */
/* ETC1 / ETC2 / EAC                                                         */
/* ========================================================================= */

static const int16_t etc_modifiers[8][2] = {{2, 8}, {5, 17}, {9, 29}, {13, 42}, {18, 60}, {24, 80}, {33, 106}, {47, 183}};
static const uint8_t etc_distance[8] = {3, 6, 11, 16, 23, 32, 41, 64};
static const int8_t eac_modifiers[16][8] = {
    {-3, -6, -9, -15, 2, 5, 8, 14}, {-3, -7, -10, -13, 2, 6, 9, 12}, {-2, -5, -8, -13, 1, 4, 7, 12}, {-2, -4, -6, -13, 1, 3, 5, 12},
    {-3, -6, -8, -12, 2, 5, 7, 11}, {-3, -7, -9, -11, 2, 6, 8, 10},  {-4, -7, -8, -11, 3, 6, 7, 10}, {-3, -5, -8, -11, 2, 4, 7, 10},
    {-2, -6, -8, -10, 1, 5, 7, 9},  {-2, -5, -8, -10, 1, 4, 7, 9},   {-2, -4, -8, -10, 1, 3, 7, 9},  {-2, -5, -7, -10, 1, 4, 6, 9},
    {-3, -4, -7, -10, 2, 3, 6, 9},  {-1, -2, -3, -10, 0, 1, 2, 9},   {-4, -6, -8, -9, 3, 5, 7, 8},   {-3, -5, -7, -9, 2, 4, 6, 8}};

static uint64_t etc_word(const uint8_t *s)
{
    return ((uint64_t)xx_image_rd_u32be(s) << 32) | xx_image_rd_u32be(s + 4);
}

static unsigned etc_field(uint64_t v, unsigned high, unsigned count)
{
    return (unsigned)(v >> (high + 1 - count)) & ((1U << count) - 1);
}

/* Pixel index of texel k (k = x * 4 + y): 0..3. */
static unsigned etc_index(uint64_t v, unsigned k)
{
    return (unsigned)(((v >> (15 + k)) & 2) | ((v >> k) & 1));
}

static void etc_px(uint8_t *rgba, unsigned k, int r, int g, int b, int a)
{
    uint8_t *p = rgba + ((k & 3) * 4 + (k >> 2)) * 4; /* k = x * 4 + y */
    p[0] = blk_clamp255(r);
    p[1] = blk_clamp255(g);
    p[2] = blk_clamp255(b);
    p[3] = (uint8_t)a;
}

/* mode: 0 = ETC1, 1 = ETC2 RGB, 2 = ETC2 punch-through. */
static void etc_rgb_block(const uint8_t *src, uint8_t *rgba, int mode)
{
    uint64_t v = etc_word(src);
    bool diff = ((v >> 33) & 1) != 0;
    bool opaque = true;
    int base[2][3];
    if (mode == 2) {
        opaque = diff;
        diff = true;
    }
    if (!diff) {
        for (int c = 0; c < 3; ++c) {
            int a = (int)etc_field(v, 63 - (unsigned)c * 8, 4), b = (int)etc_field(v, 59 - (unsigned)c * 8, 4);
            base[0][c] = a * 17;
            base[1][c] = b * 17;
        }
    } else {
        int col[3], dlt[3], sum[3];
        for (int c = 0; c < 3; ++c) {
            col[c] = (int)etc_field(v, 63 - (unsigned)c * 8, 5);
            dlt[c] = (int)etc_field(v, 58 - (unsigned)c * 8, 3);
            if (dlt[c] >= 4) dlt[c] -= 8;
            sum[c] = col[c] + dlt[c];
        }
        if (mode != 0 && (sum[0] < 0 || sum[0] > 31)) { /* T mode */
            int c1[3], c2[3], paint[4][3];
            int d = etc_distance[(etc_field(v, 35, 2) << 1) | etc_field(v, 32, 1)];
            c1[0] = (int)((etc_field(v, 60, 2) << 2) | etc_field(v, 57, 2)) * 17;
            c1[1] = (int)etc_field(v, 55, 4) * 17;
            c1[2] = (int)etc_field(v, 51, 4) * 17;
            c2[0] = (int)etc_field(v, 47, 4) * 17;
            c2[1] = (int)etc_field(v, 43, 4) * 17;
            c2[2] = (int)etc_field(v, 39, 4) * 17;
            for (int c = 0; c < 3; ++c) {
                paint[0][c] = c1[c];
                paint[1][c] = c2[c] + d;
                paint[2][c] = c2[c];
                paint[3][c] = c2[c] - d;
            }
            for (unsigned k = 0; k < 16; ++k) {
                unsigned i = etc_index(v, k);
                if (!opaque && i == 2) etc_px(rgba, k, 0, 0, 0, 0);
                else etc_px(rgba, k, paint[i][0], paint[i][1], paint[i][2], 255);
            }
            return;
        }
        if (mode != 0 && (sum[1] < 0 || sum[1] > 31)) { /* H mode */
            int c1[3], c2[3], paint[4][3];
            unsigned di = (etc_field(v, 34, 1) << 2) | (etc_field(v, 32, 1) << 1);
            int d;
            c1[0] = (int)etc_field(v, 62, 4) * 17;
            c1[1] = (int)((etc_field(v, 58, 3) << 1) | etc_field(v, 52, 1)) * 17;
            c1[2] = (int)((etc_field(v, 51, 1) << 3) | etc_field(v, 49, 3)) * 17;
            c2[0] = (int)etc_field(v, 46, 4) * 17;
            c2[1] = (int)etc_field(v, 42, 4) * 17;
            c2[2] = (int)etc_field(v, 38, 4) * 17;
            if (((c1[0] << 16) | (c1[1] << 8) | c1[2]) >= ((c2[0] << 16) | (c2[1] << 8) | c2[2])) di |= 1;
            d = etc_distance[di];
            for (int c = 0; c < 3; ++c) {
                paint[0][c] = c1[c] + d;
                paint[1][c] = c1[c] - d;
                paint[2][c] = c2[c] + d;
                paint[3][c] = c2[c] - d;
            }
            for (unsigned k = 0; k < 16; ++k) {
                unsigned i = etc_index(v, k);
                if (!opaque && i == 2) etc_px(rgba, k, 0, 0, 0, 0);
                else etc_px(rgba, k, paint[i][0], paint[i][1], paint[i][2], 255);
            }
            return;
        }
        if (mode != 0 && (sum[2] < 0 || sum[2] > 31)) { /* planar mode, always opaque */
            int o[3], h[3], vv[3];
            unsigned t;
            t = etc_field(v, 62, 6);
            o[0] = (int)((t << 2) | (t >> 4));
            t = (etc_field(v, 56, 1) << 6) | etc_field(v, 54, 6);
            o[1] = (int)((t << 1) | (t >> 6));
            t = (etc_field(v, 48, 1) << 5) | (etc_field(v, 44, 2) << 3) | etc_field(v, 41, 3);
            o[2] = (int)((t << 2) | (t >> 4));
            t = (etc_field(v, 38, 5) << 1) | etc_field(v, 32, 1);
            h[0] = (int)((t << 2) | (t >> 4));
            t = etc_field(v, 31, 7);
            h[1] = (int)((t << 1) | (t >> 6));
            t = etc_field(v, 24, 6);
            h[2] = (int)((t << 2) | (t >> 4));
            t = etc_field(v, 18, 6);
            vv[0] = (int)((t << 2) | (t >> 4));
            t = etc_field(v, 12, 7);
            vv[1] = (int)((t << 1) | (t >> 6));
            t = etc_field(v, 5, 6);
            vv[2] = (int)((t << 2) | (t >> 4));
            for (unsigned k = 0; k < 16; ++k) {
                int x = (int)(k >> 2), y = (int)(k & 3);
                int px[3];
                for (int c = 0; c < 3; ++c) px[c] = (x * (h[c] - o[c]) + y * (vv[c] - o[c]) + 4 * o[c] + 2) >> 2;
                etc_px(rgba, k, px[0], px[1], px[2], 255);
            }
            return;
        }
        for (int c = 0; c < 3; ++c) {
            int s = sum[c] & 31; /* ETC1: wraps (not produced by encoders) */
            base[0][c] = (col[c] << 3) | (col[c] >> 2);
            base[1][c] = (s << 3) | (s >> 2);
        }
    }
    {
        unsigned table[2] = {etc_field(v, 39, 3), etc_field(v, 36, 3)};
        bool flip = (v >> 32) & 1;
        for (unsigned k = 0; k < 16; ++k) {
            unsigned x = k >> 2, y = k & 3;
            unsigned sub = flip ? (y >= 2) : (x >= 2);
            unsigned i = etc_index(v, k);
            int m;
            if (!opaque) {
                if (i == 2) {
                    etc_px(rgba, k, 0, 0, 0, 0);
                    continue;
                }
                m = (i == 0) ? 0 : (i == 1 ? etc_modifiers[table[sub]][1] : -etc_modifiers[table[sub]][1]);
            } else {
                m = etc_modifiers[table[sub]][i & 1];
                if (i & 2) m = -m;
            }
            etc_px(rgba, k, base[sub][0] + m, base[sub][1] + m, base[sub][2] + m, 255);
        }
    }
}

void xx_image_etc1_block(const uint8_t *src, uint8_t *rgba)
{
    etc_rgb_block(src, rgba, 0);
}

void xx_image_etc2_rgb_block(const uint8_t *src, uint8_t *rgba, bool punchthrough)
{
    etc_rgb_block(src, rgba, punchthrough ? 2 : 1);
}

void xx_image_etc2_rgba_block(const uint8_t *src, uint8_t *rgba)
{
    uint64_t v = etc_word(src);
    int base = (int)etc_field(v, 63, 8), mul = (int)etc_field(v, 55, 4);
    unsigned table = etc_field(v, 51, 4);
    etc_rgb_block(src + 8, rgba, 1);
    for (unsigned k = 0; k < 16; ++k) {
        unsigned i = (unsigned)(v >> (45 - 3 * k)) & 7;
        rgba[((k & 3) * 4 + (k >> 2)) * 4 + 3] = blk_clamp255(base + eac_modifiers[table][i] * mul);
    }
}

/* One EAC 11-bit channel as 16 values 0..255 at the texel positions. */
static void eac_r11_values(const uint8_t *src, uint8_t out[16], bool is_signed)
{
    uint64_t v = etc_word(src);
    int mul = (int)etc_field(v, 55, 4);
    unsigned table = etc_field(v, 51, 4);
    int base = (int)etc_field(v, 63, 8);
    if (is_signed) {
        base = (int)(int8_t)base;
        if (base == -128) base = -127;
    }
    for (unsigned k = 0; k < 16; ++k) {
        unsigned i = (unsigned)(v >> (45 - 3 * k)) & 7;
        int m = eac_modifiers[table][i], t;
        m = mul ? m * mul * 8 : m;
        if (is_signed) {
            t = base * 8 + m;
            if (t < -1023) t = -1023;
            if (t > 1023) t = 1023;
            t = ((t + 1023) * 255 + 1023) / 2046; /* -1..1 -> 0..255 */
        } else {
            t = base * 8 + 4 + m;
            if (t < 0) t = 0;
            if (t > 2047) t = 2047;
            t = (t * 255 + 1023) / 2047;
        }
        out[(k & 3) * 4 + (k >> 2)] = (uint8_t)t;
    }
}

void xx_image_eac_r11_block(const uint8_t *src, uint8_t *rgba, bool is_signed)
{
    uint8_t r[16];
    eac_r11_values(src, r, is_signed);
    for (int i = 0; i < 16; ++i) blk_put(rgba + i * 4, r[i], r[i], r[i], 255);
}

void xx_image_eac_rg11_block(const uint8_t *src, uint8_t *rgba, bool is_signed)
{
    uint8_t r[16], g[16];
    eac_r11_values(src, r, is_signed);
    eac_r11_values(src + 8, g, is_signed);
    for (int i = 0; i < 16; ++i) blk_put(rgba + i * 4, r[i], g[i], is_signed ? 128 : 0, 255);
}

/* ========================================================================= */
/* ASTC (2D, LDR profile)                                                    */
/* ========================================================================= */

typedef struct astc_range {
    uint16_t levels;
    uint8_t bits;
    uint8_t trits;
    uint8_t quints;
} astc_range;

static const astc_range astc_ranges[21] = {{2, 1, 0, 0},  {3, 0, 1, 0},  {4, 2, 0, 0},  {5, 0, 0, 1},   {6, 1, 1, 0},   {8, 3, 0, 0},   {10, 1, 0, 1},
                                           {12, 2, 1, 0}, {16, 4, 0, 0}, {20, 2, 0, 1}, {24, 3, 1, 0},  {32, 5, 0, 0},  {40, 3, 0, 1},  {48, 4, 1, 0},
                                           {64, 6, 0, 0}, {80, 4, 0, 1}, {96, 5, 1, 0}, {128, 7, 0, 0}, {160, 5, 0, 1}, {192, 6, 1, 0}, {256, 8, 0, 0}};

static unsigned astc_bise_bits(unsigned range, unsigned n)
{
    const astc_range *r = &astc_ranges[range];
    return n * r->bits + (r->trits ? (8 * n + 4) / 5 : 0) + (r->quints ? (7 * n + 2) / 3 : 0);
}

static unsigned astc_get(const uint8_t *src, unsigned pos, unsigned count)
{
    blk_bits b = {src, pos, 128};
    return blk_read(&b, count);
}

static void astc_trits(unsigned T, unsigned t[5])
{
    unsigned C;
    if (((T >> 2) & 7) == 7) {
        C = ((T >> 5) << 2) | (T & 3);
        t[4] = t[3] = 2;
    } else {
        C = T & 31;
        if (((T >> 5) & 3) == 3) {
            t[4] = 2;
            t[3] = (T >> 7) & 1;
        } else {
            t[4] = (T >> 7) & 1;
            t[3] = (T >> 5) & 3;
        }
    }
    if ((C & 3) == 3) {
        t[2] = 2;
        t[1] = (C >> 4) & 1;
        t[0] = (((C >> 3) & 1) << 1) | (((C >> 2) & 1) & ~((C >> 3) & 1));
    } else if (((C >> 2) & 3) == 3) {
        t[2] = 2;
        t[1] = 2;
        t[0] = C & 3;
    } else {
        t[2] = (C >> 4) & 1;
        t[1] = (C >> 2) & 3;
        t[0] = (((C >> 1) & 1) << 1) | ((C & 1) & ~((C >> 1) & 1));
    }
}

static void astc_quints(unsigned Q, unsigned q[3])
{
    unsigned C;
    if (((Q >> 1) & 3) == 3 && ((Q >> 5) & 3) == 0) {
        unsigned q0 = Q & 1;
        q[2] = (q0 << 2) | ((((Q >> 4) & 1) & ~q0) << 1) | (((Q >> 3) & 1) & ~q0);
        q[1] = q[0] = 4;
        return;
    }
    if (((Q >> 1) & 3) == 3) {
        q[2] = 4;
        C = (((Q >> 3) & 3) << 3) | ((~(Q >> 5) & 3) << 1) | (Q & 1);
    } else {
        q[2] = (Q >> 5) & 3;
        C = Q & 31;
    }
    if ((C & 7) == 5) {
        q[1] = 4;
        q[0] = (C >> 3) & 3;
    } else {
        q[1] = (C >> 3) & 3;
        q[0] = C & 7;
    }
}

/* Decodes n BISE values from the reader: the plain bits into m[], the trit /
 * quint (0 when the range has none) into d[]. */
static void astc_bise(blk_bits *b, unsigned range, unsigned n, uint8_t *m, uint8_t *d)
{
    const astc_range *r = &astc_ranges[range];
    unsigned bits = r->bits;
    if (r->trits) {
        static const uint8_t tb[5] = {2, 2, 1, 2, 1}, ts[5] = {0, 2, 4, 5, 7};
        for (unsigned i = 0; i < n; i += 5) {
            unsigned mm[5], t[5], T = 0;
            for (unsigned k = 0; k < 5; ++k) {
                mm[k] = blk_read(b, bits);
                T |= blk_read(b, tb[k]) << ts[k];
            }
            astc_trits(T, t);
            for (unsigned k = 0; k < 5 && i + k < n; ++k) {
                m[i + k] = (uint8_t)mm[k];
                d[i + k] = (uint8_t)t[k];
            }
        }
    } else if (r->quints) {
        static const uint8_t qb[3] = {3, 2, 2}, qs[3] = {0, 3, 5};
        for (unsigned i = 0; i < n; i += 3) {
            unsigned mm[3], q[3], Q = 0;
            for (unsigned k = 0; k < 3; ++k) {
                mm[k] = blk_read(b, bits);
                Q |= blk_read(b, qb[k]) << qs[k];
            }
            astc_quints(Q, q);
            for (unsigned k = 0; k < 3 && i + k < n; ++k) {
                m[i + k] = (uint8_t)mm[k];
                d[i + k] = (uint8_t)q[k];
            }
        }
    } else {
        for (unsigned i = 0; i < n; ++i) {
            m[i] = (uint8_t)blk_read(b, bits);
            d[i] = 0;
        }
    }
}

static unsigned astc_unquant_color(unsigned range, unsigned m, unsigned d)
{
    const astc_range *r = &astc_ranges[range];
    unsigned bits = r->bits, A, B = 0, C = 0, T, x;
    if (!r->trits && !r->quints) { /* bit replication to 8 bits */
        unsigned v = m << (8 - bits), have = bits;
        while (have < 8) {
            v |= v >> have;
            have *= 2;
        }
        return v & 255;
    }
    A = (m & 1) ? 0x1FF : 0;
    x = m >> 1;
    if (r->trits) {
        switch (bits) {
        case 1: C = 204; break;
        case 2: C = 93; B = (x << 8) | (x << 4) | (x << 2) | (x << 1); break;
        case 3: C = 44; B = (x << 7) | (x << 2) | x; break;
        case 4: C = 22; B = (x << 6) | x; break;
        case 5: C = 11; B = (x << 5) | (x >> 2); break;
        default: C = 5; B = (x << 4) | (x >> 4); break;
        }
    } else {
        switch (bits) {
        case 1: C = 113; break;
        case 2: C = 54; B = (x << 8) | (x << 3) | (x << 2); break;
        case 3: C = 26; B = (x << 7) | (x << 1) | (x >> 1); break;
        case 4: C = 13; B = (x << 6) | (x >> 1); break;
        default: C = 6; B = (x << 5) | (x >> 3); break;
        }
    }
    T = d * C + B;
    T ^= A;
    return (A & 0x80) | (T >> 2);
}

static unsigned astc_unquant_weight(unsigned range, unsigned m, unsigned d)
{
    const astc_range *r = &astc_ranges[range];
    unsigned bits = r->bits, T;
    if (!r->trits && !r->quints) {
        unsigned v = m << (6 - bits), have = bits;
        while (have < 6) {
            v |= v >> have;
            have *= 2;
        }
        T = v & 63;
    } else if (bits == 0) {
        static const uint8_t t3[3] = {0, 32, 63}, q5[5] = {0, 16, 32, 47, 63};
        T = r->trits ? t3[d] : q5[d];
    } else {
        unsigned A = (m & 1) ? 0x7F : 0, B = 0, C, x = m >> 1;
        if (r->trits) {
            if (bits == 1) C = 50;
            else if (bits == 2) {
                C = 23;
                B = (x << 6) | (x << 2) | x;
            } else {
                C = 11;
                B = (x << 5) | x;
            }
        } else {
            if (bits == 1) C = 28;
            else {
                C = 13;
                B = (x << 6) | (x << 1);
            }
        }
        T = d * C + B;
        T ^= A;
        T = (A & 0x20) | (T >> 2);
    }
    if (T > 32) ++T;
    return T;
}

static uint32_t astc_hash52(uint32_t p)
{
    p ^= p >> 15;
    p -= p << 17;
    p += p << 7;
    p += p << 4;
    p ^= p >> 5;
    p += p << 16;
    p ^= p >> 7;
    p ^= p >> 3;
    p ^= p << 6;
    p ^= p >> 17;
    return p;
}

static unsigned astc_select_partition(unsigned seed, unsigned x, unsigned y, unsigned count, bool small_block)
{
    uint32_t rnum;
    unsigned s[12], sh1, sh2, sh3, a, b, c, d;
    if (small_block) {
        x <<= 1;
        y <<= 1;
    }
    seed += (count - 1) * 1024;
    rnum = astc_hash52(seed);
    s[0] = rnum & 15;
    s[1] = (rnum >> 4) & 15;
    s[2] = (rnum >> 8) & 15;
    s[3] = (rnum >> 12) & 15;
    s[4] = (rnum >> 16) & 15;
    s[5] = (rnum >> 20) & 15;
    s[6] = (rnum >> 24) & 15;
    s[7] = (rnum >> 28) & 15;
    s[8] = (rnum >> 18) & 15;
    s[9] = (rnum >> 22) & 15;
    s[10] = (rnum >> 26) & 15;
    s[11] = ((rnum >> 30) | (rnum << 2)) & 15;
    for (int i = 0; i < 12; ++i) s[i] *= s[i];
    if (seed & 1) {
        sh1 = (seed & 2) ? 4 : 5;
        sh2 = (count == 3) ? 6 : 5;
    } else {
        sh1 = (count == 3) ? 6 : 5;
        sh2 = (seed & 2) ? 4 : 5;
    }
    sh3 = (seed & 0x10) ? sh1 : sh2;
    s[0] >>= sh1;
    s[1] >>= sh2;
    s[2] >>= sh1;
    s[3] >>= sh2;
    s[4] >>= sh1;
    s[5] >>= sh2;
    s[6] >>= sh1;
    s[7] >>= sh2;
    s[8] >>= sh3;
    s[9] >>= sh3;
    s[10] >>= sh3;
    s[11] >>= sh3;
    a = (s[0] * x + s[1] * y + (rnum >> 14)) & 0x3F; /* z = 0 */
    b = (s[2] * x + s[3] * y + (rnum >> 10)) & 0x3F;
    c = (s[4] * x + s[5] * y + (rnum >> 6)) & 0x3F;
    d = (s[6] * x + s[7] * y + (rnum >> 2)) & 0x3F;
    if (count < 4) d = 0;
    if (count < 3) c = 0;
    if (a >= b && a >= c && a >= d) return 0;
    if (b >= c && b >= d) return 1;
    if (c >= d) return 2;
    return 3;
}

static void astc_bit_transfer(int *a, int *b)
{
    *b >>= 1;
    *b |= *a & 0x80;
    *a >>= 1;
    *a &= 0x3F;
    if (*a & 0x20) *a -= 0x40;
}

static int astc_half(int v) /* floor(v / 2) */
{
    return v >= 0 ? v >> 1 : -((1 - v) >> 1);
}

static void astc_blue_contract(int *c)
{
    c[0] = astc_half(c[0] + c[2]);
    c[1] = astc_half(c[1] + c[2]);
}

/* Decodes one endpoint pair; false for the HDR modes. */
static bool astc_endpoints(unsigned cem, const int *v, int e0[4], int e1[4])
{
    int t[8];
    switch (cem) {
    case 0:
        e0[0] = e0[1] = e0[2] = v[0];
        e1[0] = e1[1] = e1[2] = v[1];
        e0[3] = e1[3] = 255;
        break;
    case 1: {
        int l0 = (v[0] >> 2) | (v[1] & 0xC0), l1 = l0 + (v[1] & 0x3F);
        if (l1 > 255) l1 = 255;
        e0[0] = e0[1] = e0[2] = l0;
        e1[0] = e1[1] = e1[2] = l1;
        e0[3] = e1[3] = 255;
        break;
    }
    case 4:
        e0[0] = e0[1] = e0[2] = v[0];
        e1[0] = e1[1] = e1[2] = v[1];
        e0[3] = v[2];
        e1[3] = v[3];
        break;
    case 5:
        memcpy(t, v, 4 * sizeof(int));
        astc_bit_transfer(&t[1], &t[0]);
        astc_bit_transfer(&t[3], &t[2]);
        e0[0] = e0[1] = e0[2] = t[0];
        e0[3] = t[2];
        e1[0] = e1[1] = e1[2] = t[0] + t[1];
        e1[3] = t[2] + t[3];
        break;
    case 6:
    case 10:
        for (int c = 0; c < 3; ++c) {
            e0[c] = (v[c] * v[3]) >> 8;
            e1[c] = v[c];
        }
        e0[3] = cem == 10 ? v[4] : 255;
        e1[3] = cem == 10 ? v[5] : 255;
        break;
    case 8:
    case 12:
        if (v[1] + v[3] + v[5] >= v[0] + v[2] + v[4]) {
            for (int c = 0; c < 3; ++c) {
                e0[c] = v[c * 2];
                e1[c] = v[c * 2 + 1];
            }
            e0[3] = cem == 12 ? v[6] : 255;
            e1[3] = cem == 12 ? v[7] : 255;
        } else {
            for (int c = 0; c < 3; ++c) {
                e0[c] = v[c * 2 + 1];
                e1[c] = v[c * 2];
            }
            e0[3] = cem == 12 ? v[7] : 255;
            e1[3] = cem == 12 ? v[6] : 255;
            astc_blue_contract(e0);
            astc_blue_contract(e1);
        }
        break;
    case 9:
    case 13:
        memcpy(t, v, (cem == 13 ? 8 : 6) * sizeof(int));
        astc_bit_transfer(&t[1], &t[0]);
        astc_bit_transfer(&t[3], &t[2]);
        astc_bit_transfer(&t[5], &t[4]);
        if (cem == 13) astc_bit_transfer(&t[7], &t[6]);
        if (t[1] + t[3] + t[5] >= 0) {
            for (int c = 0; c < 3; ++c) {
                e0[c] = t[c * 2];
                e1[c] = t[c * 2] + t[c * 2 + 1];
            }
            e0[3] = cem == 13 ? t[6] : 255;
            e1[3] = cem == 13 ? t[6] + t[7] : 255;
        } else {
            for (int c = 0; c < 3; ++c) {
                e0[c] = t[c * 2] + t[c * 2 + 1];
                e1[c] = t[c * 2];
            }
            e0[3] = cem == 13 ? t[6] + t[7] : 255;
            e1[3] = cem == 13 ? t[6] : 255;
            astc_blue_contract(e0);
            astc_blue_contract(e1);
        }
        break;
    default:
        return false; /* HDR endpoint modes 2, 3, 7, 11, 14, 15 */
    }
    for (int c = 0; c < 4; ++c) {
        e0[c] = blk_clamp255(e0[c]);
        e1[c] = blk_clamp255(e1[c]);
    }
    return true;
}

void xx_image_astc_block(const uint8_t *src, unsigned bw, unsigned bh, bool srgb, uint8_t *rgba)
{
    unsigned mode = src[0] | ((unsigned)(src[1] & 7) << 8);
    unsigned W, H, R, A, B, D = 0, Hp = 0, parts, nw, wbits, widx, cem[4], extra = 0, ncol = 0, cbits, cidx, ccs = 0, seed = 0;
    uint8_t rev[16], wm[64], wd[64], cm[18], cd[18];
    uint8_t weights[64];
    int cv[18], ep[4][2][4];
    blk_bits rd;
    bool small_block = bw * bh < 31;

    for (unsigned i = 0; i < bw * bh; ++i) blk_put(rgba + i * 4, 255, 0, 255, 255); /* error colour */
    if (bw < 4 || bh < 4 || bw > 12 || bh > 12) return;

    if ((mode & 0x1FF) == 0x1FC) { /* void extent */
        unsigned s0, s1, t0, t1;
        if (mode & 0x200) return;              /* HDR */
        if (astc_get(src, 10, 2) != 3) return; /* reserved bits */
        s0 = astc_get(src, 12, 13);
        s1 = astc_get(src, 25, 13);
        t0 = astc_get(src, 38, 13);
        t1 = astc_get(src, 51, 13);
        if (!(s0 == 0x1FFF && s1 == 0x1FFF && t0 == 0x1FFF && t1 == 0x1FFF) && (s0 >= s1 || t0 >= t1)) return;
        for (unsigned i = 0; i < bw * bh; ++i) blk_put(rgba + i * 4, src[9], src[11], src[13], src[15]);
        return;
    }
    if ((mode & 15) == 0) return; /* reserved */
    A = (mode >> 5) & 3;
    if (mode & 3) {
        R = ((mode >> 4) & 1) | ((mode & 3) << 1);
        B = (mode >> 7) & 3;
        D = (mode >> 10) & 1;
        Hp = (mode >> 9) & 1;
        switch ((mode >> 2) & 3) {
        case 0: W = B + 4; H = A + 2; break;
        case 1: W = B + 8; H = A + 2; break;
        case 2: W = A + 2; H = B + 8; break;
        default:
            if (B & 2) {
                W = (B & 1) + 2;
                H = A + 2;
            } else {
                W = A + 2;
                H = (B & 1) + 6;
            }
            break;
        }
    } else {
        R = ((mode >> 4) & 1) | (((mode >> 2) & 3) << 1);
        D = (mode >> 10) & 1;
        Hp = (mode >> 9) & 1;
        switch ((mode >> 7) & 3) {
        case 0: W = 12; H = A + 2; break;
        case 1: W = A + 2; H = 12; break;
        case 3:
            if (A == 0) {
                W = 6;
                H = 10;
            } else if (A == 1) {
                W = 10;
                H = 6;
            } else return; /* reserved */
            break;
        default:
            W = A + 6;
            H = ((mode >> 9) & 3) + 6;
            D = 0;
            Hp = 0;
            break;
        }
    }
    if (R < 2) return;
    widx = (R - 2) + 6 * Hp;
    if (W > bw || H > bh) return;
    nw = W * H * (D + 1);
    if (nw > 64) return;
    wbits = astc_bise_bits(widx, nw);
    if (wbits < 24 || wbits > 96) return;
    parts = astc_get(src, 11, 2) + 1;
    if (D && parts == 4) return;

    if (parts == 1) {
        cem[0] = astc_get(src, 13, 4);
    } else {
        unsigned field = astc_get(src, 23, 6);
        seed = astc_get(src, 13, 10);
        if ((field & 3) == 0) {
            for (unsigned p = 0; p < parts && p < 4; ++p) cem[p] = (field >> 2) & 15;
        } else {
            unsigned base = (field & 3) - 1, bit = 2;
            extra = 3 * parts - 4;
            field |= astc_get(src, 128 - wbits - extra, extra) << 6;
            for (unsigned p = 0; p < parts && p < 4; ++p, ++bit) cem[p] = (((field >> bit) & 1) + base) << 2;
            for (unsigned p = 0; p < parts && p < 4; ++p, bit += 2) cem[p] |= (field >> bit) & 3;
        }
    }
    for (unsigned p = 0; p < parts && p < 4; ++p) ncol += ((cem[p] >> 2) + 1) * 2;
    if (ncol > 18) return;
    {
        int avail = (parts == 1 ? 111 : 99) - (int)wbits - (int)extra - (D ? 2 : 0);
        if (avail < 0) return;
        cbits = (unsigned)avail;
    }
    for (cidx = 21; cidx > 4; --cidx)
        if (astc_bise_bits(cidx - 1, ncol) <= cbits) break;
    if (cidx <= 4) return; /* fewer than 6 levels: illegal */
    --cidx;
    if (D) ccs = astc_get(src, 128 - wbits - extra - 2, 2);

    /* colour endpoints */
    rd.data = src;
    rd.pos = parts == 1 ? 17 : 29;
    rd.end = rd.pos + astc_bise_bits(cidx, ncol);
    astc_bise(&rd, cidx, ncol, cm, cd);
    for (unsigned i = 0; i < ncol; ++i) cv[i] = (int)astc_unquant_color(cidx, cm[i], cd[i]);
    {
        unsigned at = 0;
        for (unsigned p = 0; p < parts && p < 4; ++p) {
            if (!astc_endpoints(cem[p], cv + at, ep[p][0], ep[p][1])) return;
            at += ((cem[p] >> 2) + 1) * 2;
        }
    }

    /* weights: stored from bit 127 downwards */
    for (unsigned i = 0; i < 16; ++i) {
        unsigned v = src[15 - i];
        v = ((v & 0xF0) >> 4) | ((v & 0x0F) << 4);
        v = ((v & 0xCC) >> 2) | ((v & 0x33) << 2);
        v = ((v & 0xAA) >> 1) | ((v & 0x55) << 1);
        rev[i] = (uint8_t)v;
    }
    rd.data = rev;
    rd.pos = 0;
    rd.end = wbits;
    astc_bise(&rd, widx, nw, wm, wd);
    for (unsigned i = 0; i < nw; ++i) weights[i] = (uint8_t)astc_unquant_weight(widx, wm[i], wd[i]);

    {
        unsigned Ds = (1024 + bw / 2) / (bw - 1), Dt = (1024 + bh / 2) / (bh - 1);
        unsigned planes = D + 1;
        for (unsigned y = 0; y < bh; ++y) {
            for (unsigned x = 0; x < bw; ++x) {
                unsigned gs = (Ds * x * (W - 1) + 32) >> 6, gt = (Dt * y * (H - 1) + 32) >> 6;
                unsigned js = gs >> 4, fs = gs & 15, jt = gt >> 4, ft = gt & 15;
                unsigned v0 = js + jt * W;
                unsigned w11 = (fs * ft + 8) >> 4, w10 = ft - w11, w01 = fs - w11, w00 = 16 - fs - ft + w11;
                unsigned wt[2] = {0, 0};
                unsigned p = parts > 1 ? astc_select_partition(seed, x, y, parts, small_block) : 0;
                uint8_t *out = rgba + (y * bw + x) * 4;
                for (unsigned pl = 0; pl < planes; ++pl) {
                    unsigned sum = 8;
                    unsigned i00 = v0, i01 = v0 + 1, i10 = v0 + W, i11 = v0 + W + 1;
                    if (i00 * planes + pl < nw) sum += weights[i00 * planes + pl] * w00;
                    if (i01 * planes + pl < nw) sum += weights[i01 * planes + pl] * w01;
                    if (i10 * planes + pl < nw) sum += weights[i10 * planes + pl] * w10;
                    if (i11 * planes + pl < nw) sum += weights[i11 * planes + pl] * w11;
                    wt[pl] = sum >> 4;
                }
                for (unsigned c = 0; c < 4; ++c) {
                    unsigned w = (D && c == ccs) ? wt[1] : wt[0];
                    unsigned c0 = (unsigned)ep[p][0][c], c1 = (unsigned)ep[p][1][c];
                    if (srgb && c < 3) {
                        c0 = (c0 << 8) | 0x80;
                        c1 = (c1 << 8) | 0x80;
                    } else {
                        c0 = (c0 << 8) | c0;
                        c1 = (c1 << 8) | c1;
                    }
                    out[c] = (uint8_t)(((c0 * (64 - w) + c1 * w + 32) >> 6) >> 8);
                }
            }
        }
    }
}

/* ========================================================================= */
/* PVRTC1                                                                    */
/* ========================================================================= */

static void pvrtc_color(uint32_t c, bool second, int out[4])
{
    if (!second) {
        if (c & 0x8000U) {
            out[0] = (int)((c & 0x7C00U) >> 10);
            out[1] = (int)((c & 0x3E0U) >> 5);
            out[2] = (int)((c & 0x1EU) | ((c & 0x1EU) >> 4));
            out[3] = 15;
        } else {
            out[0] = (int)(((c & 0xF00U) >> 7) | ((c & 0xF00U) >> 11));
            out[1] = (int)(((c & 0xF0U) >> 3) | ((c & 0xF0U) >> 7));
            out[2] = (int)(((c & 0xEU) << 1) | ((c & 0xEU) >> 2));
            out[3] = (int)((c & 0x7000U) >> 11);
        }
    } else {
        if (c & 0x80000000U) {
            out[0] = (int)((c & 0x7C000000U) >> 26);
            out[1] = (int)((c & 0x3E00000U) >> 21);
            out[2] = (int)((c & 0x1F0000U) >> 16);
            out[3] = 15;
        } else {
            out[0] = (int)(((c & 0xF000000U) >> 23) | ((c & 0xF000000U) >> 27));
            out[1] = (int)(((c & 0xF00000U) >> 19) | ((c & 0xF00000U) >> 23));
            out[2] = (int)(((c & 0xF0000U) >> 15) | ((c & 0xF0000U) >> 19));
            out[3] = (int)((c & 0x70000000U) >> 27);
        }
    }
}

/* Bilinear upscale of the colours of four neighbouring words to the
 * ww x 4 pixels between their centres; out[y * ww + x][4]. */
static void pvrtc_interpolate(const int P[4], const int Q[4], const int R[4], const int S[4], unsigned ww, int out[32][4])
{
    for (unsigned x = 0; x < ww; ++x) {
        for (int c = 0; c < 4; ++c) {
            int top = P[c] * (int)ww + (int)x * (Q[c] - P[c]);
            int bottom = R[c] * (int)ww + (int)x * (S[c] - R[c]);
            for (unsigned y = 0; y < 4; ++y) {
                int v = 4 * top + (int)y * (bottom - top);
                if (ww == 8) out[y * ww + x][c] = c < 3 ? (v >> 7) + (v >> 2) : (v >> 5) + (v >> 1);
                else out[y * ww + x][c] = c < 3 ? (v >> 6) + (v >> 1) : (v >> 4) + v;
            }
        }
    }
}

/* Modulation values (and, for 2 bpp, modes) of one word into the 2x2 word
 * window at (ox, oy). */
static void pvrtc_modulation(uint32_t bits, uint32_t color, unsigned ox, unsigned oy, unsigned ww, uint8_t val[16][8], uint8_t mode[16][8])
{
    unsigned m = color & 1;
    if (ww == 8) {
        if (m) {
            if (bits & 1) {
                m = (bits & (1UL << 20)) ? 3 : 2; /* V-only : H-only */
                if (bits & (1UL << 21)) bits |= (1UL << 20);
                else bits &= ~(1UL << 20);
            }
            if (bits & 2) bits |= 1;
            else bits &= ~1UL;
            for (unsigned y = 0; y < 4; ++y)
                for (unsigned x = 0; x < 8; ++x) {
                    mode[x + ox][y + oy] = (uint8_t)m;
                    if (((x ^ y) & 1) == 0) {
                        val[x + ox][y + oy] = (uint8_t)(bits & 3);
                        bits >>= 2;
                    } else {
                        val[x + ox][y + oy] = 0;
                    }
                }
        } else {
            for (unsigned y = 0; y < 4; ++y)
                for (unsigned x = 0; x < 8; ++x) {
                    mode[x + ox][y + oy] = 0;
                    val[x + ox][y + oy] = (bits & 1) ? 3 : 0;
                    bits >>= 1;
                }
        }
    } else {
        static const uint8_t t0[4] = {0, 3, 5, 8}, t1[4] = {0, 4, 14, 8}; /* 14 = 4 with punch-through alpha */
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < 4; ++x) {
                val[x + ox][y + oy] = m ? t1[bits & 3] : t0[bits & 3];
                mode[x + ox][y + oy] = 0;
                bits >>= 2;
            }
    }
}

static int pvrtc_mod_value(uint8_t val[16][8], uint8_t mode[16][8], unsigned x, unsigned y, unsigned ww)
{
    static const uint8_t rep[4] = {0, 3, 5, 8};
    if (ww != 8) return val[x][y];
    if (mode[x][y] == 0 || ((x ^ y) & 1) == 0) return rep[val[x][y]];
    if (mode[x][y] == 1) return (rep[val[x][y - 1]] + rep[val[x][y + 1]] + rep[val[x - 1][y]] + rep[val[x + 1][y]] + 2) / 4;
    if (mode[x][y] == 2) return (rep[val[x - 1][y]] + rep[val[x + 1][y]] + 1) / 2;
    return (rep[val[x][y - 1]] + rep[val[x][y + 1]] + 1) / 2;
}

static uint32_t pvrtc_twiddle(uint32_t xsize, uint32_t ysize, uint32_t x, uint32_t y)
{
    uint32_t min = xsize, max_value = y, tw = 0, src = 1, dst = 1;
    unsigned shift = 0;
    if (ysize < xsize) {
        min = ysize;
        max_value = x;
    }
    while (src < min) {
        if (y & src) tw |= dst;
        if (x & src) tw |= dst << 1;
        src <<= 1;
        dst <<= 2;
        ++shift;
    }
    max_value >>= shift;
    return tw | (max_value << (2 * shift));
}

/* width and height are powers of two, at least two words each way. */
static void pvrtc_decode(const uint8_t *data, uint32_t width, uint32_t height, unsigned bpp, uint8_t *rgba)
{
    unsigned ww = bpp == 2 ? 8 : 4;
    uint32_t nx = width / ww, ny = height / 4;
    for (uint32_t wy = 0; wy < ny; ++wy) {
        for (uint32_t wx = 0; wx < nx; ++wx) {
            /* the window starts at the centre of word (wx - 1, wy - 1) */
            uint32_t px = (wx + nx - 1) % nx, py = (wy + ny - 1) % ny;
            uint32_t wxs[4], wys[4];
            uint8_t val[16][8], mode[16][8];
            int ca[4][4], cb[4][4];
            int upa[32][4], upb[32][4];
            wxs[0] = wxs[2] = px;
            wxs[1] = wxs[3] = wx;
            wys[0] = wys[1] = py;
            wys[2] = wys[3] = wy;
            for (int k = 0; k < 4; ++k) {
                const uint8_t *w = data + (size_t)pvrtc_twiddle(nx, ny, wxs[k], wys[k]) * 8;
                uint32_t mod = xx_image_rd_u32le(w), col = xx_image_rd_u32le(w + 4);
                pvrtc_modulation(mod, col, (k & 1) ? ww : 0, (k & 2) ? 4 : 0, ww, val, mode);
                pvrtc_color(col, false, ca[k]);
                pvrtc_color(col, true, cb[k]);
            }
            pvrtc_interpolate(ca[0], ca[1], ca[2], ca[3], ww, upa);
            pvrtc_interpolate(cb[0], cb[1], cb[2], cb[3], ww, upb);
            for (unsigned y = 0; y < 4; ++y) {
                for (unsigned x = 0; x < ww; ++x) {
                    int m = pvrtc_mod_value(val, mode, x + ww / 2, y + 2, ww);
                    bool punch = false;
                    uint32_t ox = (px * ww + ww / 2 + x) % width, oy = (py * 4 + 2 + y) % height;
                    uint8_t *out = rgba + ((size_t)oy * width + ox) * 4;
                    if (m > 10) {
                        punch = true;
                        m -= 10;
                    }
                    for (int c = 0; c < 4; ++c) out[c] = (uint8_t)((upa[y * ww + x][c] * (8 - m) + upb[y * ww + x][c] * m) / 8);
                    if (punch) out[3] = 0;
                }
            }
        }
    }
}

/* ========================================================================= */
/* format table and level decoding                                           */
/* ========================================================================= */

static const uint8_t astc_footprints[14][2] = {{4, 4}, {5, 4}, {5, 5}, {6, 5}, {6, 6}, {8, 5}, {8, 6}, {8, 8}, {10, 5}, {10, 6}, {10, 8}, {10, 10}, {12, 10}, {12, 12}};

xx_image_block_format xx_image_block_astc(unsigned bw, unsigned bh)
{
    for (int i = 0; i < 14; ++i)
        if (astc_footprints[i][0] == bw && astc_footprints[i][1] == bh) return (xx_image_block_format)(XX_IMAGE_BLOCK_ASTC_4x4 + i);
    return XX_IMAGE_BLOCK_NONE;
}

void xx_image_block_dims(xx_image_block_format f, unsigned *bw, unsigned *bh, unsigned *bytes)
{
    unsigned w = 4, h = 4, n = 8;
    if (f <= XX_IMAGE_BLOCK_NONE || f >= XX_IMAGE_BLOCK_COUNT) {
        w = h = n = 0;
    } else if (f >= XX_IMAGE_BLOCK_ASTC_4x4) {
        w = astc_footprints[f - XX_IMAGE_BLOCK_ASTC_4x4][0];
        h = astc_footprints[f - XX_IMAGE_BLOCK_ASTC_4x4][1];
        n = 16;
    } else if (f == XX_IMAGE_BLOCK_PVRTC1_2BPP) {
        w = 8;
    } else if (f == XX_IMAGE_BLOCK_BC2 || f == XX_IMAGE_BLOCK_BC3 || f == XX_IMAGE_BLOCK_BC5U || f == XX_IMAGE_BLOCK_BC5S || f == XX_IMAGE_BLOCK_BC6H_UF ||
               f == XX_IMAGE_BLOCK_BC6H_SF || f == XX_IMAGE_BLOCK_BC7 || f == XX_IMAGE_BLOCK_ETC2_RGBA || f == XX_IMAGE_BLOCK_EAC_RG11U ||
               f == XX_IMAGE_BLOCK_EAC_RG11S) {
        n = 16;
    }
    if (bw) *bw = w;
    if (bh) *bh = h;
    if (bytes) *bytes = n;
}

const char *xx_image_block_name(xx_image_block_format f)
{
    static const char *const names[XX_IMAGE_BLOCK_COUNT] = {
        "",          "BC1",       "BC1 RGB",        "BC2",       "BC3",             "BC4",         "BC4 signed",  "BC5",        "BC5 signed",
        "BC6H UF16", "BC6H SF16", "BC7",            "ETC1",      "ETC2 RGB8",       "ETC2 RGB8A1", "ETC2 RGBA8",  "EAC R11",    "EAC R11 signed",
        "EAC RG11",  "EAC RG11 signed", "PVRTC1 2bpp", "PVRTC1 4bpp", "ASTC 4x4",   "ASTC 5x4",    "ASTC 5x5",    "ASTC 6x5",   "ASTC 6x6",
        "ASTC 8x5",  "ASTC 8x6",  "ASTC 8x8",       "ASTC 10x5", "ASTC 10x6",       "ASTC 10x8",   "ASTC 10x10",  "ASTC 12x10", "ASTC 12x12"};
    return (f > XX_IMAGE_BLOCK_NONE && f < XX_IMAGE_BLOCK_COUNT) ? names[f] : "";
}

bool xx_image_block_has_alpha(xx_image_block_format f)
{
    switch (f) {
    case XX_IMAGE_BLOCK_BC1_RGB:
    case XX_IMAGE_BLOCK_BC4U:
    case XX_IMAGE_BLOCK_BC4S:
    case XX_IMAGE_BLOCK_BC5U:
    case XX_IMAGE_BLOCK_BC5S:
    case XX_IMAGE_BLOCK_BC6H_UF:
    case XX_IMAGE_BLOCK_BC6H_SF:
    case XX_IMAGE_BLOCK_ETC1:
    case XX_IMAGE_BLOCK_ETC2_RGB:
    case XX_IMAGE_BLOCK_EAC_R11U:
    case XX_IMAGE_BLOCK_EAC_R11S:
    case XX_IMAGE_BLOCK_EAC_RG11U:
    case XX_IMAGE_BLOCK_EAC_RG11S:
    case XX_IMAGE_BLOCK_NONE:
        return false;
    default:
        return true;
    }
}

static bool blk_pow2(uint32_t v)
{
    return v && !(v & (v - 1));
}

uint64_t xx_image_block_data_size(xx_image_block_format f, uint32_t w, uint32_t h)
{
    unsigned bw, bh, n;
    xx_image_block_dims(f, &bw, &bh, &n);
    if (!n || !w || !h) return 0;
    if (f == XX_IMAGE_BLOCK_PVRTC1_2BPP || f == XX_IMAGE_BLOCK_PVRTC1_4BPP) {
        uint64_t pw = w < 2 * bw ? 2 * bw : w, ph = h < 8 ? 8 : h;
        if (!blk_pow2(w) || !blk_pow2(h)) return 0;
        return pw * ph * (f == XX_IMAGE_BLOCK_PVRTC1_2BPP ? 2 : 4) / 8;
    }
    return (((uint64_t)w + bw - 1) / bw) * (((uint64_t)h + bh - 1) / bh) * n;
}

xx_image_status xx_image_block_decode(xx_image_block_format f, const uint8_t *data, size_t size, uint32_t w, uint32_t h, uint32_t flags, uint8_t *rgba)
{
    unsigned bw, bh, n;
    uint64_t need = xx_image_block_data_size(f, w, h);
    uint8_t tmp[12 * 12 * 4];
    uint32_t nbx, nby;
    if (!need || !data || !rgba) return XX_IMAGE_ERR_UNSUPPORTED;
    if (need > size) return XX_IMAGE_ERR_CORRUPT;
    xx_image_block_dims(f, &bw, &bh, &n);
    if (f == XX_IMAGE_BLOCK_PVRTC1_2BPP || f == XX_IMAGE_BLOCK_PVRTC1_4BPP) {
        unsigned bpp = f == XX_IMAGE_BLOCK_PVRTC1_2BPP ? 2 : 4;
        uint32_t pw = w < 2 * bw ? 2 * bw : w, ph = h < 8 ? 8 : h;
        if (pw == w && ph == h) {
            pvrtc_decode(data, w, h, bpp, rgba);
        } else { /* small levels are stored as the minimum size */
            uint8_t *stored = (uint8_t *)malloc((size_t)pw * ph * 4); /* only one of the two sizes is below the minimum */
            if (!stored) return XX_IMAGE_ERR_MEMORY;
            pvrtc_decode(data, pw, ph, bpp, stored);
            for (uint32_t y = 0; y < h; ++y) memcpy(rgba + (size_t)y * w * 4, stored + (size_t)y * pw * 4, (size_t)w * 4);
            free(stored);
        }
        return XX_IMAGE_OK;
    }
    nbx = (w + bw - 1) / bw;
    nby = (h + bh - 1) / bh;
    for (uint32_t by = 0; by < nby; ++by) {
        for (uint32_t bx = 0; bx < nbx; ++bx) {
            const uint8_t *s = data + ((size_t)by * nbx + bx) * n;
            uint32_t cw = w - bx * bw < bw ? w - bx * bw : bw, ch = h - by * bh < bh ? h - by * bh : bh;
            switch (f) {
            case XX_IMAGE_BLOCK_BC1: xx_image_bc1_block(s, tmp, false); break;
            case XX_IMAGE_BLOCK_BC1_RGB: xx_image_bc1_block(s, tmp, true); break;
            case XX_IMAGE_BLOCK_BC2: xx_image_bc2_block(s, tmp); break;
            case XX_IMAGE_BLOCK_BC3: xx_image_bc3_block(s, tmp); break;
            case XX_IMAGE_BLOCK_BC4U: xx_image_bc4_block(s, tmp, false); break;
            case XX_IMAGE_BLOCK_BC4S: xx_image_bc4_block(s, tmp, true); break;
            case XX_IMAGE_BLOCK_BC5U: xx_image_bc5_block(s, tmp, false); break;
            case XX_IMAGE_BLOCK_BC5S: xx_image_bc5_block(s, tmp, true); break;
            case XX_IMAGE_BLOCK_BC6H_UF: xx_image_bc6h_block(s, tmp, false); break;
            case XX_IMAGE_BLOCK_BC6H_SF: xx_image_bc6h_block(s, tmp, true); break;
            case XX_IMAGE_BLOCK_BC7: xx_image_bc7_block(s, tmp); break;
            case XX_IMAGE_BLOCK_ETC1: xx_image_etc1_block(s, tmp); break;
            case XX_IMAGE_BLOCK_ETC2_RGB: xx_image_etc2_rgb_block(s, tmp, false); break;
            case XX_IMAGE_BLOCK_ETC2_RGB_A1: xx_image_etc2_rgb_block(s, tmp, true); break;
            case XX_IMAGE_BLOCK_ETC2_RGBA: xx_image_etc2_rgba_block(s, tmp); break;
            case XX_IMAGE_BLOCK_EAC_R11U: xx_image_eac_r11_block(s, tmp, false); break;
            case XX_IMAGE_BLOCK_EAC_R11S: xx_image_eac_r11_block(s, tmp, true); break;
            case XX_IMAGE_BLOCK_EAC_RG11U: xx_image_eac_rg11_block(s, tmp, false); break;
            case XX_IMAGE_BLOCK_EAC_RG11S: xx_image_eac_rg11_block(s, tmp, true); break;
            default: xx_image_astc_block(s, bw, bh, (flags & XX_IMAGE_BLOCK_SRGB) != 0, tmp); break;
            }
            for (uint32_t y = 0; y < ch; ++y) memcpy(rgba + ((size_t)(by * bh + y) * w + (size_t)bx * bw) * 4, tmp + (size_t)y * bw * 4, (size_t)cw * 4);
        }
    }
    return XX_IMAGE_OK;
}

/* ========================================================================= */
/* uncompressed layouts                                                      */
/* ========================================================================= */

xx_image_status xx_image_layout_unpack(const xx_image_layout *l, const uint8_t *data, size_t size, uint32_t w, uint32_t h, size_t stride, uint8_t *rgba)
{
    unsigned bpp;
    bool be;
    if (!l || !data || !rgba || !w || !h) return XX_IMAGE_ERR_ARGUMENT;
    bpp = l->bytes;
    be = (l->flags & XX_IMAGE_LAYOUT_BIG_ENDIAN) != 0;
    if (!bpp || bpp > 16 || ((l->kind == XX_IMAGE_LAYOUT_UNORM || l->kind == XX_IMAGE_LAYOUT_SNORM) && bpp > 8)) return XX_IMAGE_ERR_UNSUPPORTED;
    if (stride < (size_t)w * bpp) return XX_IMAGE_ERR_ARGUMENT;
    if (size < (size_t)w * bpp || (size - (size_t)w * bpp) / stride < (size_t)h - 1) return XX_IMAGE_ERR_CORRUPT;
    for (uint32_t y = 0; y < h; ++y) {
        const uint8_t *s = data + (size_t)y * stride;
        uint8_t *d = rgba + (size_t)y * w * 4;
        for (uint32_t x = 0; x < w; ++x, s += bpp, d += 4) {
            if (l->kind == XX_IMAGE_LAYOUT_HALF || l->kind == XX_IMAGE_LAYOUT_FLOAT) {
                unsigned es = l->kind == XX_IMAGE_LAYOUT_HALF ? 2 : 4;
                for (int c = 0; c < 4; ++c) {
                    const uint8_t *e = s + (size_t)l->shift[c] * es;
                    if (!l->bits[c] || (l->shift[c] + 1U) * es > bpp) d[c] = c == 3 ? 255 : 0;
                    else if (es == 2) d[c] = xx_image_half_to_u8(be ? xx_image_rd_u16be(e) : xx_image_rd_u16le(e));
                    else d[c] = xx_image_float_to_u8(be ? xx_image_rd_u32be(e) : xx_image_rd_u32le(e));
                }
            } else {
                uint64_t word = 0;
                for (unsigned k = 0; k < bpp; ++k) word |= (uint64_t)s[k] << (be ? (bpp - 1 - k) * 8 : k * 8);
                for (int c = 0; c < 4; ++c) {
                    unsigned bits = l->bits[c];
                    uint64_t max, v;
                    if (!bits || bits > 32 || l->shift[c] > 63) {
                        d[c] = c == 3 ? 255 : 0;
                        continue;
                    }
                    max = (1ULL << bits) - 1;
                    v = (word >> l->shift[c]) & max;
                    if (l->kind == XX_IMAGE_LAYOUT_SNORM) {
                        int64_t sv = (int64_t)v, half = (int64_t)(max >> 1); /* half = 2^(bits-1) - 1 */
                        if (v > (uint64_t)half) sv = (int64_t)v - (int64_t)max - 1;
                        if (sv < -half) sv = -half;
                        d[c] = half ? (uint8_t)(((uint64_t)(sv + half) * 255 + (uint64_t)half) / (uint64_t)(2 * half)) : 0;
                    } else if (bits == 8) {
                        d[c] = (uint8_t)v;
                    } else {
                        d[c] = (uint8_t)((v * 255 + max / 2) / max);
                    }
                }
            }
            if (l->flags & XX_IMAGE_LAYOUT_GREY) d[1] = d[2] = d[0];
        }
    }
    return XX_IMAGE_OK;
}

/* ========================================================================= */
/* Nintendo GX                                                               */
/* ========================================================================= */

static void gx_tile(unsigned format, unsigned *tw, unsigned *th, unsigned *bytes)
{
    switch (format) {
    case XX_IMAGE_GX_I4:
    case XX_IMAGE_GX_CI4:
    case XX_IMAGE_GX_CMPR:
        *tw = 8;
        *th = 8;
        *bytes = 32;
        break;
    case XX_IMAGE_GX_I8:
    case XX_IMAGE_GX_IA4:
    case XX_IMAGE_GX_CI8:
        *tw = 8;
        *th = 4;
        *bytes = 32;
        break;
    case XX_IMAGE_GX_IA8:
    case XX_IMAGE_GX_RGB565:
    case XX_IMAGE_GX_RGB5A3:
    case XX_IMAGE_GX_CI14X2:
        *tw = 4;
        *th = 4;
        *bytes = 32;
        break;
    case XX_IMAGE_GX_RGBA8:
        *tw = 4;
        *th = 4;
        *bytes = 64;
        break;
    default:
        *tw = *th = *bytes = 0;
        break;
    }
}

uint64_t xx_image_gx_data_size(unsigned format, uint32_t w, uint32_t h)
{
    unsigned tw, th, n;
    gx_tile(format, &tw, &th, &n);
    if (!n || !w || !h) return 0;
    return (((uint64_t)w + tw - 1) / tw) * (((uint64_t)h + th - 1) / th) * n;
}

static uint32_t gx_5to8(uint32_t v)
{
    return (v << 3) | (v >> 2);
}

static uint32_t gx_6to8(uint32_t v)
{
    return (v << 2) | (v >> 4);
}

static uint32_t gx_rgb565(uint32_t v)
{
    return (gx_5to8((v >> 11) & 31) << 24) | (gx_6to8((v >> 5) & 63) << 16) | (gx_5to8(v & 31) << 8) | 255U;
}

static uint32_t gx_rgb5a3(uint32_t v)
{
    uint32_t a;
    if (v & 0x8000U) return (gx_5to8((v >> 10) & 31) << 24) | (gx_5to8((v >> 5) & 31) << 16) | (gx_5to8(v & 31) << 8) | 255U;
    a = (v >> 12) & 7;
    a = (a << 5) | (a << 2) | (a >> 1);
    return ((((v >> 8) & 15) * 17U) << 24) | ((((v >> 4) & 15) * 17U) << 16) | (((v & 15) * 17U) << 8) | a;
}

uint32_t xx_image_gx_palette_color(unsigned palette_format, uint16_t v)
{
    if (palette_format == 0) { /* IA8: alpha byte, then intensity */
        uint32_t i = v & 255U, a = (uint32_t)v >> 8;
        return (i << 24) | (i << 16) | (i << 8) | a;
    }
    return palette_format == 1 ? gx_rgb565(v) : gx_rgb5a3(v);
}

/* Without a palette (it is in another file) the index is shown as a grey level. */
static uint32_t gx_pal(unsigned format, const uint32_t *palette, uint32_t count, uint32_t index)
{
    uint32_t v;
    if (palette) return index < count ? palette[index] : 0;
    v = format == XX_IMAGE_GX_CI4 ? index * 17U : (format == XX_IMAGE_GX_CI8 ? index : index >> 6);
    return (v << 24) | (v << 16) | (v << 8) | 255U;
}

xx_image_status xx_image_gx_decode(unsigned format, const uint8_t *data, size_t size, uint32_t w, uint32_t h, const uint32_t *palette, uint32_t palette_count,
                                   uint8_t *rgba)
{
    unsigned tw, th, n;
    uint64_t need = xx_image_gx_data_size(format, w, h);
    if (!need || !data || !rgba) return XX_IMAGE_ERR_UNSUPPORTED;
    if (need > size) return XX_IMAGE_ERR_CORRUPT;
    gx_tile(format, &tw, &th, &n);
    for (uint32_t ty = 0; ty < h; ty += th) {
        for (uint32_t tx = 0; tx < w; tx += tw, data += n) {
            uint32_t tile[64];
            if (format == XX_IMAGE_GX_CMPR) {
                for (unsigned sb = 0; sb < 4; ++sb) {
                    const uint8_t *s = data + sb * 8;
                    uint32_t c0 = xx_image_rd_u16be(s), c1 = xx_image_rd_u16be(s + 2);
                    uint32_t ch[4][4];
                    uint32_t col[4];
                    ch[0][0] = gx_5to8((c0 >> 11) & 31);
                    ch[0][1] = gx_6to8((c0 >> 5) & 63);
                    ch[0][2] = gx_5to8(c0 & 31);
                    ch[1][0] = gx_5to8((c1 >> 11) & 31);
                    ch[1][1] = gx_6to8((c1 >> 5) & 63);
                    ch[1][2] = gx_5to8(c1 & 31);
                    ch[0][3] = ch[1][3] = ch[2][3] = ch[3][3] = 255;
                    for (int k = 0; k < 3; ++k) {
                        if (c0 > c1) { /* the console blends with 3/8 and 5/8 */
                            ch[2][k] = (ch[1][k] * 3 + ch[0][k] * 5) >> 3;
                            ch[3][k] = (ch[0][k] * 3 + ch[1][k] * 5) >> 3;
                        } else {
                            ch[2][k] = ch[3][k] = (ch[0][k] + ch[1][k]) / 2;
                        }
                    }
                    if (c0 <= c1) ch[3][3] = 0; /* the average again, transparent */
                    for (int k = 0; k < 4; ++k) col[k] = (ch[k][0] << 24) | (ch[k][1] << 16) | (ch[k][2] << 8) | ch[k][3];
                    for (unsigned y = 0; y < 4; ++y)
                        for (unsigned x = 0; x < 4; ++x) tile[((sb >> 1) * 4 + y) * 8 + (sb & 1) * 4 + x] = col[(s[4 + y] >> (6 - 2 * x)) & 3];
                }
            } else {
                for (unsigned i = 0; i < tw * th; ++i) {
                    uint32_t v;
                    switch (format) {
                    case XX_IMAGE_GX_I4:
                        v = ((data[i >> 1] >> ((i & 1) ? 0 : 4)) & 15) * 17U;
                        tile[i] = (v << 24) | (v << 16) | (v << 8) | 255U;
                        break;
                    case XX_IMAGE_GX_I8:
                        v = data[i];
                        tile[i] = (v << 24) | (v << 16) | (v << 8) | 255U;
                        break;
                    case XX_IMAGE_GX_IA4:
                        v = (data[i] & 15) * 17U;
                        tile[i] = (v << 24) | (v << 16) | (v << 8) | ((data[i] >> 4) * 17U);
                        break;
                    case XX_IMAGE_GX_IA8:
                        v = data[i * 2 + 1];
                        tile[i] = (v << 24) | (v << 16) | (v << 8) | data[i * 2];
                        break;
                    case XX_IMAGE_GX_RGB565:
                        tile[i] = gx_rgb565(xx_image_rd_u16be(data + i * 2));
                        break;
                    case XX_IMAGE_GX_RGB5A3:
                        tile[i] = gx_rgb5a3(xx_image_rd_u16be(data + i * 2));
                        break;
                    case XX_IMAGE_GX_RGBA8:
                        tile[i] = ((uint32_t)data[i * 2 + 1] << 24) | ((uint32_t)data[32 + i * 2] << 16) | ((uint32_t)data[32 + i * 2 + 1] << 8) | data[i * 2];
                        break;
                    case XX_IMAGE_GX_CI4:
                        tile[i] = gx_pal(format, palette, palette_count, (data[i >> 1] >> ((i & 1) ? 0 : 4)) & 15U);
                        break;
                    case XX_IMAGE_GX_CI8:
                        tile[i] = gx_pal(format, palette, palette_count, data[i]);
                        break;
                    default:
                        tile[i] = gx_pal(format, palette, palette_count, xx_image_rd_u16be(data + i * 2) & 0x3FFFU);
                        break;
                    }
                }
            }
            for (unsigned y = 0; y < th && ty + y < h; ++y)
                for (unsigned x = 0; x < tw && tx + x < w; ++x) xx_image_put_rgba(rgba + ((size_t)(ty + y) * w + tx + x) * 4, tile[y * tw + x]);
        }
    }
    return XX_IMAGE_OK;
}

/* ========================================================================= */
/* one texel format = block format or layout; shared by the containers       */
/* ========================================================================= */

uint64_t xx_image_texel_level_size(const xx_image_texel_format *f, uint32_t w, uint32_t h, unsigned row_align)
{
    uint64_t row;
    if (!f || !w || !h) return 0;
    if (f->block != XX_IMAGE_BLOCK_NONE) return xx_image_block_data_size(f->block, w, h);
    if (!f->layout.bytes) return 0;
    row = (uint64_t)w * f->layout.bytes;
    if (row_align > 1) row = (row + row_align - 1) / row_align * row_align;
    return row * h;
}

xx_image_status xx_image_texel_decode_frame(xx_image *img, const xx_image_texel_format *f, const uint8_t *data, size_t size, uint32_t w, uint32_t h,
                                            unsigned row_align, const xx_image_load_options *o)
{
    xx_image_status st = xx_image_check_dimensions(w, h, o);
    uint64_t need, total = (uint64_t)w * h;
    xx_image_frame *fr;
    if (st != XX_IMAGE_OK) return st;
    for (size_t i = 0; i < img->frame_count; ++i) total += (uint64_t)img->frames[i].width * img->frames[i].height;
    if (total > xx_image_codec_max_pixels(o)) return XX_IMAGE_ERR_LIMIT; /* all frames together */
    need = xx_image_texel_level_size(f, w, h, row_align);
    if (!need) return XX_IMAGE_ERR_UNSUPPORTED;
    if (!data || need > size) return XX_IMAGE_ERR_CORRUPT;
    fr = xx_image_add_frame(img, w, h);
    if (!fr) return XX_IMAGE_ERR_MEMORY;
    if (f->block != XX_IMAGE_BLOCK_NONE) return xx_image_block_decode(f->block, data, size, w, h, f->block_flags, fr->rgba);
    return xx_image_layout_unpack(&f->layout, data, size, w, h, (size_t)(need / h), fr->rgba);
}

void xx_image_texel_describe(xx_image *img, const xx_image_texel_format *f)
{
    xx_image_info *in = &img->info;
    if (f->block != XX_IMAGE_BLOCK_NONE) {
        unsigned bw, bh, n;
        xx_image_block_dims(f->block, &bw, &bh, &n);
        in->has_alpha = xx_image_block_has_alpha(f->block);
        in->is_compressed = true;
        in->is_lossy = true;
        in->bits_per_pixel = (n * 8 + bw * bh / 2) / (bw * bh);
        in->bits_per_sample = 8;
        in->channels = in->has_alpha ? 4 : 3;
        in->color_model = in->has_alpha ? XX_IMAGE_COLOR_RGBA : XX_IMAGE_COLOR_RGB;
        XX_IMAGE_SET_STR(in->compression, xx_image_block_name(f->block));
        XX_IMAGE_SET_STR(in->pixel_format, xx_image_block_name(f->block));
    } else {
        const xx_image_layout *l = &f->layout;
        unsigned n = 0;
        for (int c = 0; c < 4; ++c) n += l->bits[c] ? 1 : 0;
        in->has_alpha = l->bits[3] != 0;
        in->is_compressed = false;
        in->bits_per_pixel = l->bytes * 8U;
        in->bits_per_sample = l->bits[0];
        in->channels = n;
        if (l->flags & XX_IMAGE_LAYOUT_GREY) in->color_model = in->has_alpha ? XX_IMAGE_COLOR_GRAY_ALPHA : XX_IMAGE_COLOR_GRAY;
        else in->color_model = in->has_alpha ? XX_IMAGE_COLOR_RGBA : XX_IMAGE_COLOR_RGB;
        XX_IMAGE_SET_STR(in->compression, "none");
    }
}

bool xx_image_layout_channels(xx_image_layout *l, const char *order, unsigned element_bytes, unsigned kind, bool big_endian)
{
    unsigned n = 0;
    bool is_float = kind == XX_IMAGE_LAYOUT_HALF || kind == XX_IMAGE_LAYOUT_FLOAT;
    memset(l, 0, sizeof(*l));
    while (order[n]) ++n;
    if (!n || n > 4 || !element_bytes || n * element_bytes > 16) return false;
    if (is_float ? element_bytes != (kind == XX_IMAGE_LAYOUT_HALF ? 2U : 4U) : (element_bytes > 2 || n * element_bytes > 8)) return false;
    l->bytes = (uint8_t)(n * element_bytes);
    l->kind = (uint8_t)kind;
    if (big_endian && element_bytes > 1) l->flags |= XX_IMAGE_LAYOUT_BIG_ENDIAN;
    for (unsigned i = 0; i < n; ++i) {
        int c;
        switch (order[i]) {
        case 'r': c = 0; break;
        case 'g': c = 1; break;
        case 'b': c = 2; break;
        case 'a': c = 3; break;
        case 'l':
            c = 0;
            l->flags |= XX_IMAGE_LAYOUT_GREY;
            break;
        case 'x': continue;
        default: return false;
        }
        l->bits[c] = (uint8_t)(element_bytes * 8);
        if (is_float) l->shift[c] = (uint8_t)i;
        else if (l->flags & XX_IMAGE_LAYOUT_BIG_ENDIAN) l->shift[c] = (uint8_t)((n - 1 - i) * element_bytes * 8);
        else l->shift[c] = (uint8_t)(i * element_bytes * 8);
    }
    return true;
}
