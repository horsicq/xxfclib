/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * ITU-T T.81 Annex D/F QM-coder arithmetic entropy decoder for SOF9 (sequential
 * arithmetic), SOF10 (progressive arithmetic), and DAC conditioning tables.
 */

typedef struct jpeg_arith_prob {
    uint16_t qe;
    uint8_t nmps;
    uint8_t nlps;
    uint8_t sw;
} jpeg_arith_prob;

static const jpeg_arith_prob g_arith_qe[113] = {
    { 0x5A1D,   1,   1, 1 }, { 0x2586,   2,  14, 0 }, { 0x1114,   3,  16, 0 }, { 0x080B,   4,  18, 0 },
    { 0x03D8,   5,  20, 0 }, { 0x01DA,   6,  23, 0 }, { 0x00E5,   7,  25, 0 }, { 0x006F,   8,  28, 0 },
    { 0x0036,   9,  30, 0 }, { 0x001A,  10,  33, 0 }, { 0x000D,  11,  35, 0 }, { 0x0006,  12,   9, 0 },
    { 0x0003,  13,  10, 0 }, { 0x0001,  13,  12, 0 }, { 0x5A7F,  15,  15, 1 }, { 0x3F25,  16,  36, 0 },
    { 0x2CF2,  17,  38, 0 }, { 0x207C,  18,  39, 0 }, { 0x17B9,  19,  40, 0 }, { 0x1182,  20,  42, 0 },
    { 0x0CEF,  21,  43, 0 }, { 0x09A1,  22,  45, 0 }, { 0x072F,  23,  46, 0 }, { 0x055C,  24,  48, 0 },
    { 0x0406,  25,  49, 0 }, { 0x0303,  26,  51, 0 }, { 0x0240,  27,  52, 0 }, { 0x01B1,  28,  54, 0 },
    { 0x0144,  29,  56, 0 }, { 0x00F5,  30,  57, 0 }, { 0x00B7,  31,  59, 0 }, { 0x008A,  32,  60, 0 },
    { 0x0068,  33,  62, 0 }, { 0x004E,  34,  63, 0 }, { 0x003B,  35,  32, 0 }, { 0x002C,   9,  33, 0 },
    { 0x5AE1,  37,  37, 1 }, { 0x484C,  38,  64, 0 }, { 0x3A0D,  39,  65, 0 }, { 0x2EF1,  40,  67, 0 },
    { 0x261F,  41,  68, 0 }, { 0x1F33,  42,  69, 0 }, { 0x19A8,  43,  70, 0 }, { 0x1518,  44,  72, 0 },
    { 0x1177,  45,  73, 0 }, { 0x0E74,  46,  74, 0 }, { 0x0BFB,  47,  75, 0 }, { 0x09F8,  48,  77, 0 },
    { 0x0861,  49,  78, 0 }, { 0x0706,  50,  79, 0 }, { 0x05CD,  51,  48, 0 }, { 0x04DE,  52,  50, 0 },
    { 0x040F,  53,  50, 0 }, { 0x0363,  54,  51, 0 }, { 0x02D4,  55,  52, 0 }, { 0x025C,  56,  53, 0 },
    { 0x01F8,  57,  54, 0 }, { 0x01A4,  58,  55, 0 }, { 0x0160,  59,  56, 0 }, { 0x0125,  60,  57, 0 },
    { 0x00F6,  61,  58, 0 }, { 0x00CB,  62,  59, 0 }, { 0x00AB,  63,  61, 0 }, { 0x008F,  32,  61, 0 },
    { 0x5B12,  65,  65, 1 }, { 0x4D04,  66,  80, 0 }, { 0x412C,  67,  81, 0 }, { 0x37D8,  68,  82, 0 },
    { 0x2FE8,  69,  83, 0 }, { 0x293C,  70,  84, 0 }, { 0x2379,  71,  86, 0 }, { 0x1EDF,  72,  87, 0 },
    { 0x1AA9,  73,  87, 0 }, { 0x174E,  74,  72, 0 }, { 0x1424,  75,  72, 0 }, { 0x119C,  76,  74, 0 },
    { 0x0F6B,  77,  74, 0 }, { 0x0D51,  78,  75, 0 }, { 0x0BB6,  79,  77, 0 }, { 0x0A40,  48,  77, 0 },
    { 0x5832,  81,  80, 1 }, { 0x4D1C,  82,  88, 0 }, { 0x438E,  83,  89, 0 }, { 0x3BDD,  84,  90, 0 },
    { 0x34EE,  85,  91, 0 }, { 0x2EAE,  86,  92, 0 }, { 0x299A,  87,  93, 0 }, { 0x2516,  71,  86, 0 },
    { 0x5570,  89,  88, 1 }, { 0x4CA9,  90,  95, 0 }, { 0x44D9,  91,  96, 0 }, { 0x3E22,  92,  97, 0 },
    { 0x3824,  93,  99, 0 }, { 0x32B4,  94,  99, 0 }, { 0x2E17,  86,  93, 0 }, { 0x56A8,  96,  95, 1 },
    { 0x4F46,  97, 101, 0 }, { 0x47E5,  98, 102, 0 }, { 0x41CF,  99, 103, 0 }, { 0x3C3D, 100, 104, 0 },
    { 0x375E,  93,  99, 0 }, { 0x5231, 105, 105, 0 }, { 0x4C0F, 106, 106, 0 }, { 0x4639, 107, 107, 0 },
    { 0x415E, 103, 103, 0 }, { 0x5627, 106, 105, 1 }, { 0x50E7, 107, 108, 0 }, { 0x4B85, 103, 109, 0 },
    { 0x5597, 109, 108, 1 }, { 0x504F, 107, 110, 0 }, { 0x5A10, 111, 110, 1 }, { 0x5522, 109, 112, 0 },
    { 0x59EB, 111, 112, 1 }
};

typedef struct {
    const uint8_t *data;
    size_t size;
    size_t pos;
    uint32_t c;
    uint32_t a;
    int ct;
    uint8_t marker;
    bool truncated;
    uint8_t dc_L[4];
    uint8_t dc_U[4];
    uint8_t ac_kx[4];
    uint8_t dc_stats[4][64];
    uint8_t ac_stats[4][256];
    uint8_t fixed_bin[4];
    int dc_context[4];
} jpeg_arith_dec;

static uint8_t jpeg_arith_next_byte(jpeg_arith_dec *e)
{
    if (e->marker != 0) return 0;
    if (e->pos >= e->size) {
        e->truncated = true;
        return 0;
    }
    uint8_t c = e->data[e->pos++];
    if (c == 0xFF) {
        while (e->pos < e->size && e->data[e->pos] == 0xFF) ++e->pos;
        if (e->pos >= e->size) {
            e->truncated = true;
            return 0;
        }
        uint8_t m = e->data[e->pos++];
        if (m != 0x00) {
            e->marker = m;
            return 0;
        }
    }
    return c;
}

static void jpeg_arith_start_scan(jpeg_arith_dec *e)
{
    e->a = 0x10000U;
    uint32_t b1 = jpeg_arith_next_byte(e);
    uint32_t b2 = jpeg_arith_next_byte(e);
    e->c = (b1 << 24) | (b2 << 16);
    e->ct = 0;
    memset(e->dc_stats, 0, sizeof(e->dc_stats));
    memset(e->ac_stats, 0, sizeof(e->ac_stats));
    memset(e->fixed_bin, 0, sizeof(e->fixed_bin));
    memset(e->dc_context, 0, sizeof(e->dc_context));
}

static void jpeg_arith_init(jpeg_arith_dec *e, const uint8_t *data, size_t size, size_t start_pos,
                            const uint8_t dc_L[4], const uint8_t dc_U[4], const uint8_t ac_kx[4])
{
    memset(e, 0, sizeof(*e));
    e->data = data;
    e->size = size;
    e->pos = start_pos;
    memcpy(e->dc_L, dc_L, 4);
    memcpy(e->dc_U, dc_U, 4);
    memcpy(e->ac_kx, ac_kx, 4);
    jpeg_arith_start_scan(e);
}

static void jpeg_arith_restart(jpeg_arith_dec *e)
{
    if (e->marker != 0) {
        if (e->marker >= 0xD0 && e->marker <= 0xD7) {
            e->marker = 0;
        } else {
            return;
        }
    } else {
        while (e->pos < e->size) {
            if (e->data[e->pos++] != 0xFF) continue;
            while (e->pos < e->size && e->data[e->pos] == 0xFF) ++e->pos;
            if (e->pos >= e->size) {
                e->truncated = true;
                break;
            }
            uint8_t m = e->data[e->pos++];
            if (m == 0x00) continue;
            if (m < 0xD0 || m > 0xD7) e->marker = m;
            break;
        }
    }
    jpeg_arith_start_scan(e);
}

static int jpeg_arith_decode_bit(jpeg_arith_dec *e, uint8_t *st, bool adapt)
{
    uint8_t sval = *st;
    uint8_t idx = sval >> 1;
    uint8_t mps = sval & 1U;
    if (idx >= 113U) idx = 0U;
    const jpeg_arith_prob *pr = &g_arith_qe[idx];
    uint32_t qe = pr->qe;
    uint32_t a_new = e->a - qe;
    uint32_t ch = e->c >> 16;
    int d;

    if (ch < a_new) {
        e->a = a_new;
        if (e->a >= 0x8000U) {
            return (int)mps;
        }
        if (e->a < qe) {
            d = (int)(mps ^ 1U);
            if (adapt) *st = (uint8_t)((pr->nlps << 1) | (mps ^ pr->sw));
        } else {
            d = (int)mps;
            if (adapt) *st = (uint8_t)((pr->nmps << 1) | mps);
        }
    } else {
        e->c -= (a_new << 16);
        e->a = qe;
        if (a_new < qe) {
            d = (int)mps;
            if (adapt) *st = (uint8_t)((pr->nmps << 1) | mps);
        } else {
            d = (int)(mps ^ 1U);
            if (adapt) *st = (uint8_t)((pr->nlps << 1) | (mps ^ pr->sw));
        }
    }

    while (e->a < 0x8000U) {
        if (e->ct == 0) {
            uint32_t b = jpeg_arith_next_byte(e);
            e->c |= (b << 8);
            e->ct = 8;
        }
        e->a <<= 1;
        e->c <<= 1;
        e->ct--;
    }
    return d;
}

static int jpeg_arith_decode_dc(jpeg_arith_dec *e, int tbl, int ci)
{
    uint8_t *st = e->dc_stats[tbl] + e->dc_context[ci];
    int diff = 0;

    if (jpeg_arith_decode_bit(e, &st[0], true)) {
        int sign = jpeg_arith_decode_bit(e, &st[1], true);
        if (!jpeg_arith_decode_bit(e, &st[2 + sign], true)) {
            diff = sign ? -1 : 1;
        } else {
            st = e->dc_stats[tbl] + 20;
            int m = 2;
            if (jpeg_arith_decode_bit(e, st, true)) {
                st++;
                while (m < 16384 && jpeg_arith_decode_bit(e, st, true)) {
                    m <<= 1;
                    st++;
                }
                st += 14;
                int v = m;
                for (int k = m >> 1; k > 0; k >>= 1) {
                    if (jpeg_arith_decode_bit(e, st, true)) v |= k;
                }
                v += 1;
                diff = sign ? -v : v;
            } else {
                diff = sign ? -2 : 2;
            }
        }
    }

    int mag = diff < 0 ? -diff : diff;
    int l_bound = e->dc_L[tbl] ? (1 << (e->dc_L[tbl] - 1)) : 0;
    int u_bound = e->dc_U[tbl] ? (1 << (e->dc_U[tbl] - 1)) : 0;
    if (mag <= l_bound) {
        e->dc_context[ci] = 0;
    } else if (mag > u_bound) {
        e->dc_context[ci] = 12 + (diff > 0 ? 0 : 4);
    } else {
        e->dc_context[ci] = (diff > 0) ? 4 : 8;
    }
    return diff;
}

static void jpeg_arith_decode_ac(jpeg_arith_dec *e, int16_t *block, int tbl, int ss, int se, int al)
{
    uint8_t kx = e->ac_kx[tbl];
    for (int k = ss; k <= se; ++k) {
        uint8_t *st = e->ac_stats[tbl] + 3 * (k - 1);
        if (jpeg_arith_decode_bit(e, &st[0], true)) break; /* EOB */
        while (k <= se && !jpeg_arith_decode_bit(e, &st[1], true)) {
            k++;
            st += 3;
        }
        if (k > se) break;

        uint8_t fixed = 0;
        int sign = jpeg_arith_decode_bit(e, &fixed, false);
        int v;
        if (!jpeg_arith_decode_bit(e, &st[2], true)) {
            v = 1;
        } else if (!jpeg_arith_decode_bit(e, &st[2], true)) {
            v = 2;
        } else {
            uint8_t *xst = e->ac_stats[tbl] + ((k <= (int)kx) ? 189 : 217);
            int m = 2;
            while (m < 16384 && jpeg_arith_decode_bit(e, xst, true)) {
                m <<= 1;
                xst++;
            }
            xst += 14;
            v = m;
            for (int b = m >> 1; b > 0; b >>= 1) {
                if (jpeg_arith_decode_bit(e, xst, true)) v |= b;
            }
            v += 1;
        }
        if (sign) v = -v;
        block[g_zigzag[k]] = (int16_t)((uint32_t)v << al);
    }
}

static void jpeg_arith_decode_ac_refine(jpeg_arith_dec *e, int16_t *block, int tbl, int ss, int se, int al)
{
    int p1 = 1 << al;
    int k = ss;
    while (k <= se && !e->truncated && (e->marker == 0 || (e->marker >= 0xD0 && e->marker <= 0xD7))) {
        uint8_t *st = e->ac_stats[tbl] + 3 * (k - 1);
        if (jpeg_arith_decode_bit(e, &st[0], true)) {
            for (; k <= se; ++k) {
                int16_t *c = &block[g_zigzag[k]];
                if (*c != 0) {
                    if (jpeg_arith_decode_bit(e, &e->ac_stats[tbl][3 * (k - 1) + 2], true)) {
                        *c = (int16_t)(*c > 0 ? *c + p1 : *c - p1);
                    }
                }
            }
            break;
        }
        while (k <= se) {
            int16_t *c = &block[g_zigzag[k]];
            uint8_t *kst = e->ac_stats[tbl] + 3 * (k - 1);
            if (*c != 0) {
                if (jpeg_arith_decode_bit(e, &kst[2], true)) {
                    *c = (int16_t)(*c > 0 ? *c + p1 : *c - p1);
                }
            } else if (jpeg_arith_decode_bit(e, &kst[1], true)) {
                uint8_t fixed = 0;
                int sign = jpeg_arith_decode_bit(e, &fixed, false);
                *c = (int16_t)(sign ? -p1 : p1);
                k++;
                break;
            }
            k++;
        }
    }
}
