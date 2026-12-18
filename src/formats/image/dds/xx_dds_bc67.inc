/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * BC6H (BPTC_FLOAT) and BC7 (BPTC) block decoders for DirectDraw Surface (DDS).
 * Follows the Direct3D 11 / Khronos BPTC specification for 4x4 128-bit blocks.
 */

static inline uint32_t dds_get_bits(const uint8_t src[16], uint32_t *bit_pos, uint32_t count)
{
    uint32_t val = 0;
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t bp = (*bit_pos)++;
        if (bp < 128U) {
            val |= (uint32_t)((src[bp >> 3] >> (bp & 7U)) & 1U) << i;
        }
    }
    return val;
}

static inline uint32_t dds_get_bits_at(const uint8_t src[16], uint32_t start, uint32_t count)
{
    uint32_t pos = start;
    return dds_get_bits(src, &pos, count);
}

static inline uint32_t dds_rev_bits(uint32_t val, uint32_t nbits)
{
    uint32_t out = 0;
    for (uint32_t i = 0; i < nbits; ++i) {
        if (val & (1U << i)) out |= (1U << (nbits - 1U - i));
    }
    return out;
}

static inline int32_t dds_sign_extend(uint32_t val, uint32_t bits)
{
    uint32_t mask = 1U << (bits - 1U);
    val &= (1U << bits) - 1U;
    return (val & mask) ? (int32_t)(val | ~(mask - 1U)) : (int32_t)val;
}

/* Shared 2-subset partition shapes (BC6H uses 0..31, BC7 uses 0..63), 1 bit per pixel (p0 at LSB). */
static const uint16_t g_bptc_part2[64] = {
    0xCCCC, 0x8888, 0xEEEE, 0xECC8, 0xC880, 0xFEEC, 0xFEC8, 0xEC80,
    0xC800, 0xFFEC, 0xFE80, 0xE800, 0xFFE8, 0xFF00, 0xFFF0, 0xF000,
    0xF710, 0x008E, 0x7100, 0x08CE, 0x008C, 0x7310, 0x3100, 0x8CCE,
    0x088C, 0x3110, 0x6666, 0x366C, 0x17E8, 0x0FF0, 0x718E, 0x399C,
    0xAAAA, 0xF0F0, 0x5A5A, 0x33CC, 0x3C3C, 0x55AA, 0x9696, 0xA55A,
    0x73CE, 0x13C8, 0x324C, 0x3BDC, 0x6996, 0xC33C, 0x9966, 0x0660,
    0x0272, 0x04E4, 0x4E40, 0x2720, 0xC936, 0x936C, 0x39C6, 0x639C,
    0x9336, 0x9CC6, 0x817E, 0xE718, 0xCCF0, 0x0FCC, 0x7744, 0xEE22
};

/* BC7 3-subset partition patterns: 2 bits per pixel (0, 1, or 2), pixel 0 in bits 0..1. */
static const uint32_t g_bc7_part3[64] = {
    0xAA685050U, 0x6A5A5040U, 0x5A5A4200U, 0x5450A0A8U,
    0xA5A50000U, 0xA0A05050U, 0x5555A0A0U, 0x5A5A5050U,
    0xAA550000U, 0xAA555500U, 0xAAAA5500U, 0x90909090U,
    0x94949494U, 0xA4A4A4A4U, 0xA9A59450U, 0x2A0A4250U,
    0xA5945040U, 0x0A425054U, 0xA5A5A500U, 0x55A0A0A0U,
    0xA8A85454U, 0x6A6A4040U, 0xA4A45000U, 0x1A1A0500U,
    0x0050A4A4U, 0xAAA59090U, 0x14696914U, 0x69691400U,
    0xA08585A0U, 0xAA821414U, 0x50A4A450U, 0x6A5A0200U,
    0xA9A58000U, 0x5090A0A8U, 0xA8A09050U, 0x24242424U,
    0x00AA5500U, 0x24924924U, 0x24499224U, 0x50A50A50U,
    0x500AA550U, 0xAAAA4444U, 0x66660000U, 0xA5A0A5A0U,
    0x50A050A0U, 0x69286928U, 0x44AAAA44U, 0x66666600U,
    0xAA444444U, 0x54A854A8U, 0x95809580U, 0x96969600U,
    0xA85454A8U, 0x80959580U, 0xAA141414U, 0x96960000U,
    0xAAAA1414U, 0xA05050A0U, 0xA0A5A5A0U, 0x96000000U,
    0x40804080U, 0xA9A8A9A8U, 0xAAAAAA44U, 0x2A4A5254U
};

static const uint8_t g_bptc_anchor2[64] = {
    15,15,15,15,15,15,15,15, 15,15,15,15,15,15,15,15,
    15, 2, 8, 2, 2, 8, 8,15,  2, 8, 2, 2, 8, 8, 2, 2,
    15,15, 6, 8, 2, 8,15,15,  2, 8, 2, 2, 2,15,15, 6,
     6, 2, 6, 8,15,15, 2, 2, 15,15,15,15,15, 2, 2,15
};

static const uint8_t g_bc7_anchor3_1[64] = {
     3, 3,15,15, 8, 3,15,15,  8, 8, 6, 6, 6, 5, 3, 3,
     3, 3, 8,15, 3, 3, 6,10,  5, 8, 8, 6, 8, 5,15,15,
     8,15, 3, 5, 6,10, 8,15, 15, 3,15, 5,15,15,15,15,
     3,15, 5, 5, 5, 8, 5,10,  5,10, 8,13,15,12, 3, 3
};

static const uint8_t g_bc7_anchor3_2[64] = {
    15, 8, 8, 3,15,15, 3, 8, 15,15,15,15,15,15,15, 8,
    15, 8,15, 3,15, 8,15, 8,  3,15, 6,10,15,15,10, 8,
    15, 3,15,10,10, 8, 9,10,  6,15, 8,15, 3, 6, 6, 8,
    15, 3,15,15,15,15,15,15, 15,15,15,15, 3,15,15, 8
};

static const uint8_t g_bptc_w2[4]  = { 0, 21, 43, 64 };
static const uint8_t g_bptc_w3[8]  = { 0, 9, 18, 27, 37, 46, 55, 64 };
static const uint8_t g_bptc_w4[16] = { 0, 4, 9, 13, 17, 21, 26, 30, 34, 38, 43, 47, 51, 55, 60, 64 };

static void dds_decode_bc7_block(const uint8_t *src, uint8_t *dst_rgba, uint32_t w, uint32_t h,
                                 uint32_t bx, uint32_t by)
{
    typedef struct {
        uint8_t ns, pb, rb, isb, cb, ab, epb, spb, ib, ib2;
    } bc7_mode_info;

    static const bc7_mode_info modes[8] = {
        { 3, 4, 0, 0, 4, 0, 1, 0, 3, 0 },
        { 2, 6, 0, 0, 6, 0, 0, 1, 3, 0 },
        { 3, 6, 0, 0, 5, 0, 0, 0, 2, 0 },
        { 2, 6, 0, 0, 7, 0, 1, 0, 2, 0 },
        { 1, 0, 2, 1, 5, 6, 0, 0, 2, 3 },
        { 1, 0, 2, 0, 7, 8, 0, 0, 2, 2 },
        { 1, 0, 0, 0, 7, 7, 1, 0, 4, 0 },
        { 2, 6, 0, 0, 5, 5, 1, 0, 2, 0 }
    };

    uint32_t mode = 0;
    while (mode < 8U && ((src[0] >> mode) & 1U) == 0U) mode++;
    if (mode >= 8U) {
        /* Reserved mode: transparent black per BPTC spec */
        for (uint32_t py = 0; py < 4; ++py) {
            uint32_t y = by * 4U + py;
            if (y >= h) break;
            for (uint32_t px = 0; px < 4; ++px) {
                uint32_t x = bx * 4U + px;
                if (x >= w) continue;
                uint8_t *d = dst_rgba + ((size_t)y * w + x) * 4U;
                d[0] = d[1] = d[2] = d[3] = 0;
            }
        }
        return;
    }

    const bc7_mode_info *mi = &modes[mode];
    uint32_t bit_pos = mode + 1U;
    uint32_t part = mi->pb ? dds_get_bits(src, &bit_pos, mi->pb) : 0U;
    uint32_t rot  = mi->rb ? dds_get_bits(src, &bit_pos, mi->rb) : 0U;
    uint32_t isel = mi->isb ? dds_get_bits(src, &bit_pos, 1U) : 0U;

    uint8_t ep[6][4];
    memset(ep, 0, sizeof(ep));
    uint32_t num_ep = (uint32_t)mi->ns * 2U;

    for (uint32_t ch = 0; ch < 3U; ++ch) {
        for (uint32_t e = 0; e < num_ep; ++e) {
            ep[e][ch] = (uint8_t)dds_get_bits(src, &bit_pos, mi->cb);
        }
    }
    if (mi->ab > 0U) {
        for (uint32_t e = 0; e < num_ep; ++e) {
            ep[e][3] = (uint8_t)dds_get_bits(src, &bit_pos, mi->ab);
        }
    }
    if (mi->epb > 0U) {
        for (uint32_t e = 0; e < num_ep; ++e) {
            uint8_t pbit = (uint8_t)dds_get_bits(src, &bit_pos, 1U);
            ep[e][0] = (uint8_t)((ep[e][0] << 1) | pbit);
            ep[e][1] = (uint8_t)((ep[e][1] << 1) | pbit);
            ep[e][2] = (uint8_t)((ep[e][2] << 1) | pbit);
            if (mi->ab > 0U) ep[e][3] = (uint8_t)((ep[e][3] << 1) | pbit);
        }
    } else if (mi->spb > 0U) {
        for (uint32_t s = 0; s < mi->ns; ++s) {
            uint8_t pbit = (uint8_t)dds_get_bits(src, &bit_pos, 1U);
            for (uint32_t k = 0; k < 2U; ++k) {
                uint32_t e = s * 2U + k;
                ep[e][0] = (uint8_t)((ep[e][0] << 1) | pbit);
                ep[e][1] = (uint8_t)((ep[e][1] << 1) | pbit);
                ep[e][2] = (uint8_t)((ep[e][2] << 1) | pbit);
            }
        }
    }

    uint32_t cprec = mi->cb + mi->epb + mi->spb;
    uint32_t aprec = mi->ab + mi->epb + mi->spb;
    for (uint32_t e = 0; e < num_ep; ++e) {
        for (uint32_t ch = 0; ch < 3U; ++ch) {
            uint32_t v = ep[e][ch];
            ep[e][ch] = (uint8_t)((v << (8U - cprec)) | (v >> (2U * cprec - 8U)));
        }
        if (mi->ab > 0U) {
            uint32_t v = ep[e][3];
            ep[e][3] = (uint8_t)((v << (8U - aprec)) | (v >> (2U * aprec - 8U)));
        } else {
            ep[e][3] = 255U;
        }
    }

    uint8_t idx1[16], idx2[16];
    for (uint32_t i = 0; i < 16U; ++i) {
        uint32_t bits = mi->ib;
        if (i == 0U ||
            (mi->ns == 2U && i == g_bptc_anchor2[part]) ||
            (mi->ns == 3U && (i == g_bc7_anchor3_1[part] || i == g_bc7_anchor3_2[part]))) {
            bits -= 1U;
        }
        idx1[i] = (uint8_t)dds_get_bits(src, &bit_pos, bits);
    }
    if (mi->ib2 > 0U) {
        for (uint32_t i = 0; i < 16U; ++i) {
            uint32_t bits = (i == 0U) ? (mi->ib2 - 1U) : mi->ib2;
            idx2[i] = (uint8_t)dds_get_bits(src, &bit_pos, bits);
        }
    } else {
        memcpy(idx2, idx1, 16);
    }

    const uint8_t *w1 = (mi->ib == 2U) ? g_bptc_w2 : (mi->ib == 3U) ? g_bptc_w3 : g_bptc_w4;
    const uint8_t *w2 = (mi->ib2 == 0U) ? w1 : ((mi->ib2 == 2U) ? g_bptc_w2 : g_bptc_w3);

    for (uint32_t py = 0; py < 4U; ++py) {
        uint32_t y = by * 4U + py;
        if (y >= h) break;
        for (uint32_t px = 0; px < 4U; ++px) {
            uint32_t x = bx * 4U + px;
            if (x >= w) continue;
            uint32_t pi = py * 4U + px;
            uint32_t subset = 0U;
            if (mi->ns == 2U) {
                subset = (g_bptc_part2[part] >> pi) & 1U;
            } else if (mi->ns == 3U) {
                subset = (g_bc7_part3[part] >> (pi * 2U)) & 3U;
            }
            uint32_t cw = isel ? w2[idx2[pi]] : w1[idx1[pi]];
            uint32_t aw = (mi->ib2 > 0U) ? (isel ? w1[idx1[pi]] : w2[idx2[pi]]) : w1[idx1[pi]];
            uint32_t e0 = subset * 2U;
            uint32_t e1 = subset * 2U + 1U;
            uint8_t c[4];
            for (uint32_t ch = 0; ch < 3U; ++ch) {
                c[ch] = (uint8_t)(((64U - cw) * ep[e0][ch] + cw * ep[e1][ch] + 32U) >> 6);
            }
            c[3] = (uint8_t)(((64U - aw) * ep[e0][3] + aw * ep[e1][3] + 32U) >> 6);

            if (rot == 1U) { uint8_t t = c[0]; c[0] = c[3]; c[3] = t; }
            else if (rot == 2U) { uint8_t t = c[1]; c[1] = c[3]; c[3] = t; }
            else if (rot == 3U) { uint8_t t = c[2]; c[2] = c[3]; c[3] = t; }

            uint8_t *d = dst_rgba + ((size_t)y * w + x) * 4U;
            d[0] = c[0];
            d[1] = c[1];
            d[2] = c[2];
            d[3] = c[3];
        }
    }
}

static int32_t dds_bc6h_unquantize(int32_t val, uint32_t prec, bool is_signed)
{
    if (!is_signed) {
        if (prec >= 15U || val <= 0) return val;
        if (val >= (int32_t)((1U << prec) - 1U)) return 0xFFFF;
        return ((val << (16U - prec)) + (1 << (15U - prec)));
    } else {
        int32_t s = 0;
        if (prec >= 16U) return val;
        if (val == 0) return 0;
        if (val < 0) {
            s = 1;
            val = -val;
        }
        int32_t unq;
        if (val >= (int32_t)((1U << (prec - 1U)) - 1U)) {
            unq = 0x7FFF;
        } else {
            unq = ((val << (16U - prec)) + (1 << (15U - prec)));
        }
        return s ? -unq : unq;
    }
}

static uint16_t dds_bc6h_finish_unquantize(int32_t val, bool is_signed)
{
    if (!is_signed) {
        return (uint16_t)((val * 31) >> 6);
    } else {
        int32_t s = 0;
        if (val < 0) {
            s = 1;
            val = -val;
        }
        uint16_t mag = (uint16_t)((val * 31) >> 5);
        return s ? (uint16_t)(0x8000U | mag) : mag;
    }
}

static uint8_t dds_f16_to_u8(uint16_t h)
{
    uint32_t sign = (h >> 15) & 1U;
    uint32_t exp = (h >> 10) & 0x1FU;
    uint32_t mant = h & 0x3FFU;
    float f;
    if (sign || (exp == 0 && mant == 0)) return 0;
    if (exp == 31U) return 255;
    if (exp == 0U) {
        f = ((float)mant / 1024.0f) * (1.0f / 16384.0f);
    } else {
        float base = (1024.0f + (float)mant) / 1024.0f;
        int e = (int)exp - 15;
        if (e >= 0) return 255; /* >= 1.0 */
        f = base * (1.0f / (float)(1U << (unsigned)(-e)));
    }
    if (f <= 0.0f) return 0;
    if (f >= 1.0f) return 255;
    return (uint8_t)(f * 255.0f);
}

static void dds_decode_bc6h_block(const uint8_t *src, uint8_t *dst_rgba, uint32_t w, uint32_t h,
                                  uint32_t bx, uint32_t by, bool is_signed)
{
    /* Exact D3D11 BC6H mode table (modes mapped by 2-bit / 5-bit prefix) */
    uint32_t m2 = src[0] & 0x03U;
    uint32_t m5 = src[0] & 0x1FU;
    int mode = -1;
    if (m2 == 0U) mode = 0;
    else if (m2 == 1U) mode = 1;
    else {
        static const int8_t map5[32] = {
            -1,-1, 2,10,-1,-1, 3,11,-1,-1, 4,12,-1,-1, 5,13,
            -1,-1, 6,-1,-1,-1, 7,-1,-1,-1, 8,-1,-1,-1, 9,-1
        };
        mode = map5[m5];
    }

    if (mode < 0) {
        for (uint32_t py = 0; py < 4U; ++py) {
            uint32_t y = by * 4U + py;
            if (y >= h) break;
            for (uint32_t px = 0; px < 4U; ++px) {
                uint32_t x = bx * 4U + px;
                if (x >= w) continue;
                uint8_t *d = dst_rgba + ((size_t)y * w + x) * 4U;
                d[0] = d[1] = d[2] = 0;
                d[3] = 255;
            }
        }
        return;
    }

    /* Base endpoint precision, delta bits [r, g, b], transformed flag, subsets */
    static const uint8_t ep_bits[14] = { 10, 7, 11, 11, 11, 9, 8, 8, 8, 6, 10, 11, 12, 16 };
    static const uint8_t dl_bits[14][3] = {
        {5,5,5}, {6,6,6}, {5,4,4}, {4,5,4}, {4,4,5},
        {5,5,5}, {6,5,5}, {5,6,5}, {5,5,6}, {6,6,6},
        {10,10,10}, {9,9,9}, {8,8,8}, {4,4,4}
    };
    static const uint8_t transformed[14] = { 1,1,1,1,1,1,1,1,1,0,0,1,1,1 };
    static const uint8_t subsets[14]     = { 2,2,2,2,2,2,2,2,2,2,1,1,1,1 };

    uint32_t epb = ep_bits[mode];
    uint32_t dbr = dl_bits[mode][0], dbg = dl_bits[mode][1], dbb = dl_bits[mode][2];
    uint32_t ns = subsets[mode];
    int32_t ep[4][3];
    memset(ep, 0, sizeof(ep));

    /* Decode scrambled BC6H header bits (82 bits before partition/indices) */
    uint32_t r0 = 0, g0 = 0, b0 = 0, r1 = 0, g1 = 0, b1 = 0, r2 = 0, g2 = 0, b2 = 0, r3 = 0, g3 = 0, b3 = 0;
    #define GBIT(s, n) dds_get_bits_at(src, (s), (n))
    switch (mode) {
    case 0: /* 00: 10.5.5.5 */
        g2 |= GBIT(2,1) << 4; b2 |= GBIT(3,1) << 4; b3 |= GBIT(4,1) << 4;
        r0 = GBIT(5,10); g0 = GBIT(15,10); b0 = GBIT(25,10);
        r1 = GBIT(35,5); g3 |= GBIT(40,1) << 4; g2 |= GBIT(41,4);
        g1 = GBIT(45,5); b3 |= GBIT(50,1); g3 |= GBIT(51,4);
        b1 = GBIT(55,5); b3 |= GBIT(60,1) << 1; b2 |= GBIT(61,4);
        r2 = GBIT(65,5); b3 |= GBIT(70,1) << 2;
        r3 = GBIT(71,5); b3 |= GBIT(76,1) << 3;
        break;
    case 1: /* 01: 7.6.6.6 */
        g2 |= GBIT(2,1) << 5; g3 |= GBIT(3,1) << 4; g3 |= GBIT(4,1) << 5;
        r0 = GBIT(5,7); b3 |= GBIT(12,1); b3 |= GBIT(13,1) << 1; b2 |= GBIT(14,1) << 4;
        g0 = GBIT(15,7); b2 |= GBIT(22,1) << 5; b3 |= GBIT(23,1) << 2; g2 |= GBIT(24,1) << 4;
        b0 = GBIT(25,7); b3 |= GBIT(32,1) << 3; b3 |= GBIT(33,1) << 5; b3 |= GBIT(34,1) << 4;
        r1 = GBIT(35,6); g2 |= GBIT(41,4);
        g1 = GBIT(45,6); g3 |= GBIT(51,4);
        b1 = GBIT(55,6); b2 |= GBIT(61,4);
        r2 = GBIT(65,6); r3 = GBIT(71,6);
        break;
    case 2: /* 00010: 11.5.4.4 */
        r0 = GBIT(5,10); g0 = GBIT(15,10); b0 = GBIT(25,10);
        r1 = GBIT(35,5); r0 |= GBIT(40,1) << 10; g2 = GBIT(41,4);
        g1 = GBIT(45,4); g0 |= GBIT(49,1) << 10; b3 |= GBIT(50,1); g3 = GBIT(51,4);
        b1 = GBIT(55,4); b0 |= GBIT(59,1) << 10; b3 |= GBIT(60,1) << 1; b2 = GBIT(61,4);
        r2 = GBIT(65,5); b3 |= GBIT(70,1) << 2;
        r3 = GBIT(71,5); b3 |= GBIT(76,1) << 3;
        break;
    case 3: /* 00110: 11.4.5.4 */
        r0 = GBIT(5,10); g0 = GBIT(15,10); b0 = GBIT(25,10);
        r1 = GBIT(35,4); r0 |= GBIT(39,1) << 10; g3 |= GBIT(40,1) << 4; g2 = GBIT(41,4);
        g1 = GBIT(45,5); g0 |= GBIT(50,1) << 10; g3 |= GBIT(51,4);
        b1 = GBIT(55,4); b0 |= GBIT(59,1) << 10; b3 |= GBIT(60,1) << 1; b2 = GBIT(61,4);
        r2 = GBIT(65,4); b3 |= GBIT(69,1);
        b3 |= GBIT(70,1) << 2; r3 = GBIT(71,4);
        g2 |= GBIT(75,1) << 4; b3 |= GBIT(76,1) << 3;
        break;
    case 4: /* 01010: 11.4.4.5 */
        r0 = GBIT(5,10); g0 = GBIT(15,10); b0 = GBIT(25,10);
        r1 = GBIT(35,4); r0 |= GBIT(39,1) << 10; b2 |= GBIT(40,1) << 4; g2 = GBIT(41,4);
        g1 = GBIT(45,4); g0 |= GBIT(49,1) << 10; b3 |= GBIT(50,1); g3 = GBIT(51,4);
        b1 = GBIT(55,5); b0 |= GBIT(60,1) << 10; b2 |= GBIT(61,4);
        r2 = GBIT(65,4); b3 |= GBIT(69,1) << 1;
        b3 |= GBIT(70,1) << 2; r3 = GBIT(71,4);
        b3 |= GBIT(75,1) << 4; b3 |= GBIT(76,1) << 3;
        break;
    case 5: /* 01110: 9.5.5.5 */
        r0 = GBIT(5,9); b2 |= GBIT(14,1) << 4;
        g0 = GBIT(15,9); g2 |= GBIT(24,1) << 4;
        b0 = GBIT(25,9); b3 |= GBIT(34,1) << 4;
        r1 = GBIT(35,5); g3 |= GBIT(40,1) << 4; g2 |= GBIT(41,4);
        g1 = GBIT(45,5); b3 |= GBIT(50,1); g3 |= GBIT(51,4);
        b1 = GBIT(55,5); b3 |= GBIT(60,1) << 1; b2 |= GBIT(61,4);
        r2 = GBIT(65,5); b3 |= GBIT(70,1) << 2;
        r3 = GBIT(71,5); b3 |= GBIT(76,1) << 3;
        break;
    case 6: /* 10010: 8.6.5.5 */
        r0 = GBIT(5,8); g3 |= GBIT(13,1) << 4; b2 |= GBIT(14,1) << 4;
        g0 = GBIT(15,8); b3 |= GBIT(23,1) << 2; g2 |= GBIT(24,1) << 4;
        b0 = GBIT(25,8); b3 |= GBIT(33,1) << 3; b3 |= GBIT(34,1) << 4;
        r1 = GBIT(35,6); g2 |= GBIT(41,4);
        g1 = GBIT(45,5); b3 |= GBIT(50,1); g3 |= GBIT(51,4);
        b1 = GBIT(55,5); b3 |= GBIT(60,1) << 1; b2 |= GBIT(61,4);
        r2 = GBIT(65,6); r3 = GBIT(71,6);
        break;
    case 7: /* 10110: 8.5.6.5 */
        r0 = GBIT(5,8); b3 |= GBIT(13,1); b2 |= GBIT(14,1) << 4;
        g0 = GBIT(15,8); g2 |= GBIT(23,1) << 5; g2 |= GBIT(24,1) << 4;
        b0 = GBIT(25,8); g3 |= GBIT(33,1) << 5; b3 |= GBIT(34,1) << 4;
        r1 = GBIT(35,5); g3 |= GBIT(40,1) << 4; g2 |= GBIT(41,4);
        g1 = GBIT(45,6); g3 |= GBIT(51,4);
        b1 = GBIT(55,5); b3 |= GBIT(60,1) << 1; b2 |= GBIT(61,4);
        r2 = GBIT(65,5); b3 |= GBIT(70,1) << 2;
        r3 = GBIT(71,5); b3 |= GBIT(76,1) << 3;
        break;
    case 8: /* 11010: 8.5.5.6 */
        r0 = GBIT(5,8); b3 |= GBIT(13,1) << 1; b2 |= GBIT(14,1) << 4;
        g0 = GBIT(15,8); b2 |= GBIT(23,1) << 5; g2 |= GBIT(24,1) << 4;
        b0 = GBIT(25,8); b3 |= GBIT(33,1) << 5; b3 |= GBIT(34,1) << 4;
        r1 = GBIT(35,5); g3 |= GBIT(40,1) << 4; g2 |= GBIT(41,4);
        g1 = GBIT(45,5); b3 |= GBIT(50,1); g3 |= GBIT(51,4);
        b1 = GBIT(55,6); b2 |= GBIT(61,4);
        r2 = GBIT(65,5); b3 |= GBIT(70,1) << 2;
        r3 = GBIT(71,5); b3 |= GBIT(76,1) << 3;
        break;
    case 9: /* 11110: 6.6.6.6 */
        r0 = GBIT(5,6); g3 |= GBIT(11,1) << 4; b3 |= GBIT(12,2); b2 |= GBIT(14,1) << 4;
        g0 = GBIT(15,6); g2 |= GBIT(21,1) << 5; b2 |= GBIT(22,1) << 5; b3 |= GBIT(23,1) << 2; g2 |= GBIT(24,1) << 4;
        b0 = GBIT(25,6); g3 |= GBIT(31,1) << 5; b3 |= GBIT(32,1) << 3; b3 |= GBIT(33,1) << 5; b3 |= GBIT(34,1) << 4;
        r1 = GBIT(35,6); g2 |= GBIT(41,4);
        g1 = GBIT(45,6); g3 |= GBIT(51,4);
        b1 = GBIT(55,6); b2 |= GBIT(61,4);
        r2 = GBIT(65,6); r3 = GBIT(71,6);
        break;
    case 10: /* 00011: 1-subset 10 */
        r0 = GBIT(5,10); g0 = GBIT(15,10); b0 = GBIT(25,10);
        r1 = GBIT(35,10); g1 = GBIT(45,10); b1 = GBIT(55,10);
        break;
    case 11: /* 00111: 1-subset 11.9 */
        r0 = GBIT(5,10); g0 = GBIT(15,10); b0 = GBIT(25,10);
        r1 = GBIT(35,9); r0 |= GBIT(44,1) << 10;
        g1 = GBIT(45,9); g0 |= GBIT(54,1) << 10;
        b1 = GBIT(55,9); b0 |= GBIT(64,1) << 10;
        break;
    case 12: /* 01011: 1-subset 12.8 */
        r0 = GBIT(5,10); g0 = GBIT(15,10); b0 = GBIT(25,10);
        r1 = GBIT(35,8); r0 |= dds_rev_bits(GBIT(43,2), 2) << 10;
        g1 = GBIT(45,8); g0 |= dds_rev_bits(GBIT(53,2), 2) << 10;
        b1 = GBIT(55,8); b0 |= dds_rev_bits(GBIT(63,2), 2) << 10;
        break;
    case 13: /* 01111: 1-subset 16.4 */
        r0 = GBIT(5,10); g0 = GBIT(15,10); b0 = GBIT(25,10);
        r1 = GBIT(35,4); r0 |= dds_rev_bits(GBIT(39,6), 6) << 10;
        g1 = GBIT(45,4); g0 |= dds_rev_bits(GBIT(49,6), 6) << 10;
        b1 = GBIT(55,4); b0 |= dds_rev_bits(GBIT(59,6), 6) << 10;
        break;
    }
    #undef GBIT

    ep[0][0] = is_signed ? dds_sign_extend(r0, epb) : (int32_t)r0;
    ep[0][1] = is_signed ? dds_sign_extend(g0, epb) : (int32_t)g0;
    ep[0][2] = is_signed ? dds_sign_extend(b0, epb) : (int32_t)b0;

    if (transformed[mode]) {
        uint32_t mask = (1U << epb) - 1U;
        ep[1][0] = (ep[0][0] + dds_sign_extend(r1, dbr)) & (int32_t)mask;
        ep[1][1] = (ep[0][1] + dds_sign_extend(g1, dbg)) & (int32_t)mask;
        ep[1][2] = (ep[0][2] + dds_sign_extend(b1, dbb)) & (int32_t)mask;
        if (is_signed) {
            ep[1][0] = dds_sign_extend((uint32_t)ep[1][0], epb);
            ep[1][1] = dds_sign_extend((uint32_t)ep[1][1], epb);
            ep[1][2] = dds_sign_extend((uint32_t)ep[1][2], epb);
        }
        if (ns == 2U) {
            ep[2][0] = (ep[0][0] + dds_sign_extend(r2, dbr)) & (int32_t)mask;
            ep[2][1] = (ep[0][1] + dds_sign_extend(g2, dbg)) & (int32_t)mask;
            ep[2][2] = (ep[0][2] + dds_sign_extend(b2, dbb)) & (int32_t)mask;
            ep[3][0] = (ep[0][0] + dds_sign_extend(r3, dbr)) & (int32_t)mask;
            ep[3][1] = (ep[0][1] + dds_sign_extend(g3, dbg)) & (int32_t)mask;
            ep[3][2] = (ep[0][2] + dds_sign_extend(b3, dbb)) & (int32_t)mask;
            if (is_signed) {
                for (uint32_t k = 2; k < 4U; ++k) {
                    for (uint32_t ch = 0; ch < 3U; ++ch) {
                        ep[k][ch] = dds_sign_extend((uint32_t)ep[k][ch], epb);
                    }
                }
            }
        }
    } else {
        ep[1][0] = is_signed ? dds_sign_extend(r1, dbr) : (int32_t)r1;
        ep[1][1] = is_signed ? dds_sign_extend(g1, dbg) : (int32_t)g1;
        ep[1][2] = is_signed ? dds_sign_extend(b1, dbb) : (int32_t)b1;
        if (ns == 2U) {
            ep[2][0] = is_signed ? dds_sign_extend(r2, dbr) : (int32_t)r2;
            ep[2][1] = is_signed ? dds_sign_extend(g2, dbg) : (int32_t)g2;
            ep[2][2] = is_signed ? dds_sign_extend(b2, dbb) : (int32_t)b2;
            ep[3][0] = is_signed ? dds_sign_extend(r3, dbr) : (int32_t)r3;
            ep[3][1] = is_signed ? dds_sign_extend(g3, dbg) : (int32_t)g3;
            ep[3][2] = is_signed ? dds_sign_extend(b3, dbb) : (int32_t)b3;
        }
    }

    for (uint32_t i = 0; i < ns * 2U; ++i) {
        for (uint32_t ch = 0; ch < 3U; ++ch) {
            ep[i][ch] = dds_bc6h_unquantize(ep[i][ch], epb, is_signed);
        }
    }

    uint32_t part = (ns == 2U) ? dds_get_bits_at(src, 77U, 5U) : 0U;
    uint32_t bit_pos = (ns == 2U) ? 82U : 65U;
    uint32_t ib = (ns == 2U) ? 3U : 4U;
    const uint8_t *weights = (ns == 2U) ? g_bptc_w3 : g_bptc_w4;

    uint8_t idx[16];
    for (uint32_t i = 0; i < 16U; ++i) {
        uint32_t bits = ib;
        if (i == 0U || (ns == 2U && i == g_bptc_anchor2[part])) bits -= 1U;
        idx[i] = (uint8_t)dds_get_bits(src, &bit_pos, bits);
    }

    for (uint32_t py = 0; py < 4U; ++py) {
        uint32_t y = by * 4U + py;
        if (y >= h) break;
        for (uint32_t px = 0; px < 4U; ++px) {
            uint32_t x = bx * 4U + px;
            if (x >= w) continue;
            uint32_t pi = py * 4U + px;
            uint32_t sub = (ns == 2U) ? ((g_bptc_part2[part] >> pi) & 1U) : 0U;
            uint32_t wt = weights[idx[pi]];
            uint32_t e0 = sub * 2U;
            uint32_t e1 = sub * 2U + 1U;
            uint8_t *d = dst_rgba + ((size_t)y * w + x) * 4U;
            for (uint32_t ch = 0; ch < 3U; ++ch) {
                int32_t interp = (((64 - (int32_t)wt) * ep[e0][ch]) + ((int32_t)wt * ep[e1][ch]) + 32) >> 6;
                uint16_t hf = dds_bc6h_finish_unquantize(interp, is_signed);
                d[ch] = dds_f16_to_u8(hf);
            }
            d[3] = 255U;
        }
    }
}
