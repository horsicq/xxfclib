/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * VP8 key-frame decoder for lossy WebP, written from RFC 6386 ("VP8 Data
 * Format and Decoding Guide"): boolean entropy decoder, frame header,
 * segmentation, intra prediction (16x16, chroma 8x8 and 4x4 sub-blocks),
 * coefficient tokens over the DCT partitions, dequantisation, inverse WHT and
 * DCT, the simple and the normal loop filter.  The reconstruction is the
 * bit-exact one of the RFC; the YUV 4:2:0 to RGB step uses the same integer
 * conversion and 9-3-3-1 chroma interpolation as the WebP reference decoder,
 * so the RGB output matches it.
 */

#include "xx_webp_internal.h"

#include <stdlib.h>
#include <string.h>

#include "xx_webp_vp8_tables.inc"

enum { VP8_DC_PRED = 0, VP8_TM_PRED, VP8_V_PRED, VP8_H_PRED, VP8_B_PRED }; /* 16x16 and chroma modes (first four) */
enum { B_DC = 0, B_TM, B_VE, B_HE, B_RD, B_VR, B_LD, B_VL, B_HD, B_HU };

static const uint8_t vp8_zigzag[16] = {0, 1, 4, 8, 5, 2, 3, 6, 9, 12, 13, 10, 7, 11, 14, 15};
static const uint8_t vp8_bands[17] = {0, 1, 2, 3, 6, 4, 5, 6, 6, 6, 6, 6, 6, 6, 6, 7, 0};
static const uint8_t vp8_cat3[] = {173, 148, 140, 0};
static const uint8_t vp8_cat4[] = {176, 155, 140, 135, 0};
static const uint8_t vp8_cat5[] = {180, 157, 141, 134, 130, 0};
static const uint8_t vp8_cat6[] = {254, 254, 243, 230, 196, 177, 153, 140, 133, 130, 129, 0};
static const uint8_t *const vp8_cat[4] = {vp8_cat3, vp8_cat4, vp8_cat5, vp8_cat6};

/* ---- boolean decoder ---------------------------------------------------------- */

typedef struct vp8_bool {
    const uint8_t *p, *end;
    uint32_t value, range;
    int bit_count;
} vp8_bool;

static void vp8_bool_init(vp8_bool *b, const uint8_t *d, size_t n)
{
    b->p = d;
    b->end = d + n;
    b->value = 0;
    for (int i = 0; i < 2; ++i) b->value = (b->value << 8) | (b->p < b->end ? *b->p++ : 0);
    b->range = 255;
    b->bit_count = 0;
}

static inline int vp8_bit(vp8_bool *b, int prob)
{
    uint32_t split = 1 + (((b->range - 1) * (uint32_t)prob) >> 8), big = split << 8;
    int ret;
    if (b->value >= big) {
        ret = 1;
        b->range -= split;
        b->value -= big;
    } else {
        ret = 0;
        b->range = split;
    }
    while (b->range < 128) {
        b->value <<= 1;
        b->range <<= 1;
        if (++b->bit_count == 8) {
            b->bit_count = 0;
            if (b->p < b->end) b->value |= *b->p++;
        }
    }
    return ret;
}

static uint32_t vp8_lit(vp8_bool *b, int n)
{
    uint32_t v = 0;
    while (n-- > 0) v = (v << 1) | (uint32_t)vp8_bit(b, 128);
    return v;
}

static int vp8_slit(vp8_bool *b, int n)
{
    int v = (int)vp8_lit(b, n);
    return vp8_bit(b, 128) ? -v : v;
}

/* ---- decoder state ---------------------------------------------------------------- */

typedef struct vp8_quant {
    int y1[2], y2[2], uv[2]; /* [0] DC, [1] AC */
} vp8_quant;

typedef struct vp8_filter {
    uint8_t limit, ilevel, hev;
} vp8_filter;

typedef struct vp8_dec {
    uint32_t w, h, mbw, mbh;
    uint8_t *y, *u, *v;
    uint32_t ys, uvs; /* strides */
    /* header */
    bool seg_enabled, seg_update_map, seg_abs;
    int seg_quant[4], seg_lf[4];
    uint8_t seg_probs[3];
    bool simple_filter;
    int lf_level, sharpness;
    bool lf_delta;
    int ref_delta[4], mode_delta[4];
    int nparts;
    vp8_bool part[8];
    vp8_quant quant[4];
    vp8_filter filter[4][2];
    bool use_skip;
    int prob_skip;
    uint8_t probs[4][8][3][11];
    /* contexts */
    uint8_t *above_modes;                       /* 4 per macroblock column */
    uint8_t *above_nz;                          /* 9 per column: y 0..3, u 4..5, v 6..7, y2 8 */
    uint8_t left_modes[4], left_nz[9];
    uint8_t *mb_info; /* per macroblock: segment << 2 | i4x4 << 1 | inner filtering */
    int16_t coeffs[25][16];
} vp8_dec;

static inline int vp8_clip(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }
static inline uint8_t vp8_clip8(int v) { return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v); }

/* ---- header --------------------------------------------------------------------- */

static xx_image_status vp8_parse_header(vp8_dec *D, vp8_bool *b, const uint8_t *d, size_t n, size_t part0_end)
{
    int base_q, dq[5];
    (void)vp8_lit(b, 1); /* colour space */
    (void)vp8_lit(b, 1); /* clamping type: the reconstruction always clamps */
    D->seg_enabled = vp8_lit(b, 1) != 0;
    memset(D->seg_probs, 255, 3);
    if (D->seg_enabled) {
        bool update_data;
        D->seg_update_map = vp8_lit(b, 1) != 0;
        update_data = vp8_lit(b, 1) != 0;
        if (update_data) {
            D->seg_abs = vp8_lit(b, 1) != 0;
            for (int i = 0; i < 4; ++i) D->seg_quant[i] = vp8_lit(b, 1) ? vp8_slit(b, 7) : 0;
            for (int i = 0; i < 4; ++i) D->seg_lf[i] = vp8_lit(b, 1) ? vp8_slit(b, 6) : 0;
        }
        if (D->seg_update_map)
            for (int i = 0; i < 3; ++i) D->seg_probs[i] = vp8_lit(b, 1) ? (uint8_t)vp8_lit(b, 8) : 255;
    }
    D->simple_filter = vp8_lit(b, 1) != 0;
    D->lf_level = (int)vp8_lit(b, 6);
    D->sharpness = (int)vp8_lit(b, 3);
    D->lf_delta = vp8_lit(b, 1) != 0;
    if (D->lf_delta && vp8_lit(b, 1)) {
        for (int i = 0; i < 4; ++i)
            if (vp8_lit(b, 1)) D->ref_delta[i] = vp8_slit(b, 6);
        for (int i = 0; i < 4; ++i)
            if (vp8_lit(b, 1)) D->mode_delta[i] = vp8_slit(b, 6);
    }
    D->nparts = 1 << vp8_lit(b, 2);
    {
        /* token partitions */
        size_t sizes = part0_end, pos = part0_end + 3 * (size_t)(D->nparts - 1);
        if (pos > n) return XX_IMAGE_ERR_CORRUPT;
        for (int i = 0; i < D->nparts; ++i) {
            size_t len;
            if (i < D->nparts - 1) {
                len = (size_t)d[sizes + i * 3] | ((size_t)d[sizes + i * 3 + 1] << 8) | ((size_t)d[sizes + i * 3 + 2] << 16);
                if (len > n - pos) len = n - pos;
            } else len = n - pos;
            vp8_bool_init(&D->part[i], d + pos, len);
            pos += len;
        }
    }
    base_q = (int)vp8_lit(b, 7);
    for (int i = 0; i < 5; ++i) dq[i] = vp8_lit(b, 1) ? vp8_slit(b, 4) : 0;
    for (int s = 0; s < 4; ++s) {
        int q = base_q;
        vp8_quant *m = &D->quant[s];
        if (D->seg_enabled) q = D->seg_abs ? D->seg_quant[s] : base_q + D->seg_quant[s];
        m->y1[0] = vp8_dc_table[vp8_clip(q + dq[0], 0, 127)];
        m->y1[1] = vp8_ac_table[vp8_clip(q, 0, 127)];
        m->y2[0] = vp8_dc_table[vp8_clip(q + dq[1], 0, 127)] * 2;
        m->y2[1] = vp8_ac_table[vp8_clip(q + dq[2], 0, 127)] * 155 / 100;
        if (m->y2[1] < 8) m->y2[1] = 8;
        m->uv[0] = vp8_dc_table[vp8_clip(q + dq[3], 0, 117)];
        m->uv[1] = vp8_ac_table[vp8_clip(q + dq[4], 0, 127)];
    }
    /* filter strengths per segment and per "is 4x4" */
    for (int s = 0; s < 4; ++s) {
        int base = D->lf_level;
        if (D->seg_enabled) base = D->seg_abs ? D->seg_lf[s] : base + D->seg_lf[s];
        for (int i4 = 0; i4 < 2; ++i4) {
            vp8_filter *f = &D->filter[s][i4];
            int level = base;
            if (D->lf_delta) {
                level += D->ref_delta[0];
                if (i4) level += D->mode_delta[0];
            }
            level = vp8_clip(level, 0, 63);
            if (level > 0) {
                int il = level;
                if (D->sharpness > 0) {
                    il >>= D->sharpness > 4 ? 2 : 1;
                    if (il > 9 - D->sharpness) il = 9 - D->sharpness;
                }
                if (il < 1) il = 1;
                f->ilevel = (uint8_t)il;
                f->limit = (uint8_t)(2 * level + il);
                f->hev = (uint8_t)(level >= 40 ? 2 : level >= 15 ? 1 : 0);
            } else f->limit = 0;
        }
    }
    (void)vp8_lit(b, 1); /* refresh entropy probabilities: irrelevant for a single frame */
    memcpy(D->probs, vp8_coeff_probs0, sizeof(D->probs));
    {
        const uint8_t *up = vp8_coeff_update_probs;
        uint8_t *pr = &D->probs[0][0][0][0];
        for (int i = 0; i < 4 * 8 * 3 * 11; ++i)
            if (vp8_bit(b, up[i])) pr[i] = (uint8_t)vp8_lit(b, 8);
    }
    D->use_skip = vp8_lit(b, 1) != 0;
    D->prob_skip = D->use_skip ? (int)vp8_lit(b, 8) : 0;
    return XX_IMAGE_OK;
}

/* ---- coefficients --------------------------------------------------------------------- */

/* Reads the tokens of one block starting at coefficient `first`; returns the
 * index after the last decoded position (0 or `first` when empty). */
static int vp8_read_coeffs(vp8_bool *b, uint8_t probs[8][3][11], int ctx, const int *dq, int first, int16_t *out)
{
    int n = first;
    const uint8_t *p = probs[vp8_bands[n]][ctx];
    if (!vp8_bit(b, p[0])) return n;
    for (;;) {
        int v;
        while (!vp8_bit(b, p[1])) {
            if (++n == 16) return 16;
            p = probs[vp8_bands[n]][0];
        }
        if (!vp8_bit(b, p[2])) {
            v = 1;
            ctx = 1;
        } else {
            if (!vp8_bit(b, p[3])) {
                if (!vp8_bit(b, p[4])) v = 2;
                else v = 3 + vp8_bit(b, p[5]);
            } else if (!vp8_bit(b, p[6])) {
                if (!vp8_bit(b, p[7])) v = 5 + vp8_bit(b, 159);
                else {
                    v = 7 + 2 * vp8_bit(b, 165);
                    v += vp8_bit(b, 145);
                }
            } else {
                int bit1 = vp8_bit(b, p[8]);
                int bit0 = vp8_bit(b, p[9 + bit1]);
                int cat = 2 * bit1 + bit0;
                const uint8_t *tab = vp8_cat[cat];
                v = 0;
                for (; *tab; ++tab) v += v + vp8_bit(b, *tab);
                v += 3 + (8 << cat);
            }
            ctx = 2;
        }
        if (vp8_bit(b, 128)) v = -v;
        out[vp8_zigzag[n]] = (int16_t)(v * dq[n > 0]);
        if (++n == 16) return 16;
        p = probs[vp8_bands[n]][ctx];
        if (!vp8_bit(b, p[0])) return n;
    }
}

static void vp8_iwht(const int16_t *in, int16_t (*blocks)[16])
{
    int tmp[16];
    for (int i = 0; i < 4; ++i) {
        int a0 = in[i] + in[12 + i], a1 = in[4 + i] + in[8 + i], a2 = in[4 + i] - in[8 + i], a3 = in[i] - in[12 + i];
        tmp[i] = a0 + a1;
        tmp[8 + i] = a0 - a1;
        tmp[4 + i] = a3 + a2;
        tmp[12 + i] = a3 - a2;
    }
    for (int i = 0; i < 4; ++i) {
        int dc = tmp[i * 4] + 3;
        int a0 = dc + tmp[3 + i * 4], a1 = tmp[1 + i * 4] + tmp[2 + i * 4], a2 = tmp[1 + i * 4] - tmp[2 + i * 4], a3 = dc - tmp[3 + i * 4];
        blocks[i * 4 + 0][0] = (int16_t)((a0 + a1) >> 3);
        blocks[i * 4 + 1][0] = (int16_t)((a3 + a2) >> 3);
        blocks[i * 4 + 2][0] = (int16_t)((a0 - a1) >> 3);
        blocks[i * 4 + 3][0] = (int16_t)((a3 - a2) >> 3);
    }
}

#define VP8_MUL1(a) ((((a) * 20091) >> 16) + (a))
#define VP8_MUL2(a) (((a) * 35468) >> 16)

/* Inverse DCT of one block, added to the prediction in dst. */
static void vp8_idct_add(const int16_t *in, uint8_t *dst, uint32_t stride)
{
    int tmp[16];
    for (int i = 0; i < 4; ++i) {
        int a = in[i] + in[8 + i], b = in[i] - in[8 + i];
        int c = VP8_MUL2(in[4 + i]) - VP8_MUL1(in[12 + i]), d = VP8_MUL1(in[4 + i]) + VP8_MUL2(in[12 + i]);
        tmp[i * 4 + 0] = a + d;
        tmp[i * 4 + 1] = b + c;
        tmp[i * 4 + 2] = b - c;
        tmp[i * 4 + 3] = a - d;
    }
    for (int i = 0; i < 4; ++i) {
        int dc = tmp[i] + 4;
        int a = dc + tmp[8 + i], b = dc - tmp[8 + i];
        int c = VP8_MUL2(tmp[4 + i]) - VP8_MUL1(tmp[12 + i]), d = VP8_MUL1(tmp[4 + i]) + VP8_MUL2(tmp[12 + i]);
        uint8_t *row = dst + (size_t)i * stride;
        row[0] = vp8_clip8(row[0] + ((a + d) >> 3));
        row[1] = vp8_clip8(row[1] + ((b + c) >> 3));
        row[2] = vp8_clip8(row[2] + ((b - c) >> 3));
        row[3] = vp8_clip8(row[3] + ((a - d) >> 3));
    }
}

static bool vp8_block_nonzero(const int16_t *c)
{
    for (int i = 0; i < 16; ++i)
        if (c[i]) return true;
    return false;
}

/* ---- intra prediction ---------------------------------------------------------------- */

/* Predicts a size x size block (16 luma, 8 chroma) at dst.  top: size pixels
 * above, left: size pixels to the left, tl: the corner. */
static void vp8_predict_mb(uint8_t *dst, uint32_t stride, int size, int mode, const uint8_t *top, const uint8_t *left, int tl, bool have_top, bool have_left)
{
    if (mode == VP8_DC_PRED) {
        int sum = 0, shift = size == 16 ? 4 : 3, dc;
        if (have_top)
            for (int i = 0; i < size; ++i) sum += top[i];
        if (have_left)
            for (int i = 0; i < size; ++i) sum += left[i];
        if (have_top && have_left) dc = (sum + size) >> (shift + 1);
        else if (have_top || have_left) dc = (sum + (size >> 1)) >> shift;
        else dc = 128;
        for (int y = 0; y < size; ++y) memset(dst + (size_t)y * stride, dc, (size_t)size);
    } else if (mode == VP8_V_PRED) {
        for (int y = 0; y < size; ++y) memcpy(dst + (size_t)y * stride, top, (size_t)size);
    } else if (mode == VP8_H_PRED) {
        for (int y = 0; y < size; ++y) memset(dst + (size_t)y * stride, left[y], (size_t)size);
    } else {
        for (int y = 0; y < size; ++y) {
            uint8_t *row = dst + (size_t)y * stride;
            int base = left[y] - tl;
            for (int x = 0; x < size; ++x) row[x] = vp8_clip8(base + top[x]);
        }
    }
}

#define AVG2(a, b) (uint8_t)(((a) + (b) + 1) >> 1)
#define AVG3(a, b, c) (uint8_t)(((a) + 2 * (b) + (c) + 2) >> 2)
#define DST(x, y) dst[(x) + (size_t)(y) * stride]

/* 4x4 sub-block prediction.  t: 8 pixels above (4 above + 4 above-right),
 * l: 4 pixels to the left, X: the corner. */
static void vp8_predict_4x4(uint8_t *dst, uint32_t stride, int mode, const uint8_t *t, const uint8_t *l, int X)
{
    int A = t[0], B = t[1], C = t[2], Dd = t[3], E = t[4], F = t[5], G = t[6], H = t[7];
    int I = l[0], J = l[1], K = l[2], L = l[3];
    switch (mode) {
    case B_DC: {
        int dc = (A + B + C + Dd + I + J + K + L + 4) >> 3;
        for (int y = 0; y < 4; ++y) memset(dst + (size_t)y * stride, dc, 4);
        break;
    }
    case B_TM:
        for (int y = 0; y < 4; ++y)
            for (int x = 0; x < 4; ++x) DST(x, y) = vp8_clip8(l[y] + t[x] - X);
        break;
    case B_VE: {
        uint8_t v[4];
        v[0] = AVG3(X, A, B);
        v[1] = AVG3(A, B, C);
        v[2] = AVG3(B, C, Dd);
        v[3] = AVG3(C, Dd, E);
        for (int y = 0; y < 4; ++y) memcpy(dst + (size_t)y * stride, v, 4);
        break;
    }
    case B_HE:
        memset(dst, AVG3(X, I, J), 4);
        memset(dst + stride, AVG3(I, J, K), 4);
        memset(dst + 2 * (size_t)stride, AVG3(J, K, L), 4);
        memset(dst + 3 * (size_t)stride, AVG3(K, L, L), 4);
        break;
    case B_RD:
        DST(0, 3) = AVG3(J, K, L);
        DST(1, 3) = DST(0, 2) = AVG3(I, J, K);
        DST(2, 3) = DST(1, 2) = DST(0, 1) = AVG3(X, I, J);
        DST(3, 3) = DST(2, 2) = DST(1, 1) = DST(0, 0) = AVG3(A, X, I);
        DST(3, 2) = DST(2, 1) = DST(1, 0) = AVG3(B, A, X);
        DST(3, 1) = DST(2, 0) = AVG3(C, B, A);
        DST(3, 0) = AVG3(Dd, C, B);
        break;
    case B_VR:
        DST(0, 0) = DST(1, 2) = AVG2(X, A);
        DST(1, 0) = DST(2, 2) = AVG2(A, B);
        DST(2, 0) = DST(3, 2) = AVG2(B, C);
        DST(3, 0) = AVG2(C, Dd);
        DST(0, 3) = AVG3(K, J, I);
        DST(0, 2) = AVG3(J, I, X);
        DST(0, 1) = DST(1, 3) = AVG3(I, X, A);
        DST(1, 1) = DST(2, 3) = AVG3(X, A, B);
        DST(2, 1) = DST(3, 3) = AVG3(A, B, C);
        DST(3, 1) = AVG3(B, C, Dd);
        break;
    case B_LD:
        DST(0, 0) = AVG3(A, B, C);
        DST(1, 0) = DST(0, 1) = AVG3(B, C, Dd);
        DST(2, 0) = DST(1, 1) = DST(0, 2) = AVG3(C, Dd, E);
        DST(3, 0) = DST(2, 1) = DST(1, 2) = DST(0, 3) = AVG3(Dd, E, F);
        DST(3, 1) = DST(2, 2) = DST(1, 3) = AVG3(E, F, G);
        DST(3, 2) = DST(2, 3) = AVG3(F, G, H);
        DST(3, 3) = AVG3(G, H, H);
        break;
    case B_VL:
        DST(0, 0) = AVG2(A, B);
        DST(1, 0) = DST(0, 2) = AVG2(B, C);
        DST(2, 0) = DST(1, 2) = AVG2(C, Dd);
        DST(3, 0) = DST(2, 2) = AVG2(Dd, E);
        DST(0, 1) = AVG3(A, B, C);
        DST(1, 1) = DST(0, 3) = AVG3(B, C, Dd);
        DST(2, 1) = DST(1, 3) = AVG3(C, Dd, E);
        DST(3, 1) = DST(2, 3) = AVG3(Dd, E, F);
        DST(3, 2) = AVG3(E, F, G);
        DST(3, 3) = AVG3(F, G, H);
        break;
    case B_HD:
        DST(0, 0) = DST(2, 1) = AVG2(I, X);
        DST(0, 1) = DST(2, 2) = AVG2(J, I);
        DST(0, 2) = DST(2, 3) = AVG2(K, J);
        DST(0, 3) = AVG2(L, K);
        DST(3, 0) = AVG3(A, B, C);
        DST(2, 0) = AVG3(X, A, B);
        DST(1, 0) = DST(3, 1) = AVG3(I, X, A);
        DST(1, 1) = DST(3, 2) = AVG3(J, I, X);
        DST(1, 2) = DST(3, 3) = AVG3(K, J, I);
        DST(1, 3) = AVG3(L, K, J);
        break;
    default: /* B_HU */
        DST(0, 0) = AVG2(I, J);
        DST(2, 0) = DST(0, 1) = AVG2(J, K);
        DST(2, 1) = DST(0, 2) = AVG2(K, L);
        DST(1, 0) = AVG3(I, J, K);
        DST(3, 0) = DST(1, 1) = AVG3(J, K, L);
        DST(3, 1) = DST(1, 2) = AVG3(K, L, L);
        DST(3, 2) = DST(2, 2) = DST(0, 3) = DST(1, 3) = DST(2, 3) = DST(3, 3) = (uint8_t)L;
        break;
    }
}

static int vp8_read_bmode(vp8_bool *b, const uint8_t *p)
{
    if (!vp8_bit(b, p[0])) return B_DC;
    if (!vp8_bit(b, p[1])) return B_TM;
    if (!vp8_bit(b, p[2])) return B_VE;
    if (!vp8_bit(b, p[3])) {
        if (!vp8_bit(b, p[4])) return B_HE;
        return vp8_bit(b, p[5]) ? B_VR : B_RD;
    }
    if (!vp8_bit(b, p[6])) return B_LD;
    if (!vp8_bit(b, p[7])) return B_VL;
    return vp8_bit(b, p[8]) ? B_HU : B_HD;
}

/* ---- one macroblock ------------------------------------------------------------------- */

static void vp8_decode_mb(vp8_dec *D, vp8_bool *b, vp8_bool *tb, uint32_t mx, uint32_t my)
{
    int segment = 0, ymode, uvmode, bmodes[16];
    bool skip, has_coeffs = false;
    uint8_t *anz = D->above_nz + (size_t)mx * 9, *lnz = D->left_nz;
    uint8_t *amodes = D->above_modes + (size_t)mx * 4;
    const vp8_quant *q;
    uint8_t *ydst = D->y + (size_t)my * 16 * D->ys + (size_t)mx * 16;
    uint8_t *udst = D->u + (size_t)my * 8 * D->uvs + (size_t)mx * 8;
    uint8_t *vdst = D->v + (size_t)my * 8 * D->uvs + (size_t)mx * 8;
    uint8_t top[21], left[16];
    int tl;

    if (D->seg_update_map) segment = !vp8_bit(b, D->seg_probs[0]) ? vp8_bit(b, D->seg_probs[1]) : 2 + vp8_bit(b, D->seg_probs[2]);
    skip = D->use_skip ? vp8_bit(b, D->prob_skip) != 0 : false;
    if (!vp8_bit(b, 145)) {
        ymode = VP8_B_PRED;
        for (int by = 0; by < 4; ++by) {
            for (int bx = 0; bx < 4; ++bx) {
                int above = by ? bmodes[(by - 1) * 4 + bx] : amodes[bx];
                int lft = bx ? bmodes[by * 4 + bx - 1] : D->left_modes[by];
                bmodes[by * 4 + bx] = vp8_read_bmode(b, vp8_bmode_probs + (above * 10 + lft) * 9);
            }
        }
        for (int i = 0; i < 4; ++i) {
            amodes[i] = (uint8_t)bmodes[12 + i];
            D->left_modes[i] = (uint8_t)bmodes[i * 4 + 3];
        }
    } else {
        int implied;
        if (!vp8_bit(b, 156)) ymode = vp8_bit(b, 163) ? VP8_V_PRED : VP8_DC_PRED;
        else ymode = vp8_bit(b, 128) ? VP8_TM_PRED : VP8_H_PRED;
        implied = ymode == VP8_DC_PRED ? B_DC : ymode == VP8_V_PRED ? B_VE : ymode == VP8_H_PRED ? B_HE : B_TM;
        memset(amodes, implied, 4);
        memset(D->left_modes, implied, 4);
    }
    if (!vp8_bit(b, 142)) uvmode = VP8_DC_PRED;
    else if (!vp8_bit(b, 114)) uvmode = VP8_V_PRED;
    else uvmode = vp8_bit(b, 183) ? VP8_TM_PRED : VP8_H_PRED;

    /* residual tokens */
    q = &D->quant[segment];
    memset(D->coeffs, 0, sizeof(D->coeffs));
    if (!skip) {
        int first = 0, type = 3;
        if (ymode != VP8_B_PRED) {
            int n = vp8_read_coeffs(tb, D->probs[1], anz[8] + lnz[8], q->y2, 0, D->coeffs[24]);
            anz[8] = lnz[8] = (uint8_t)(n > 0);
            vp8_iwht(D->coeffs[24], D->coeffs);
            first = 1;
            type = 0;
        }
        for (int by = 0; by < 4; ++by) {
            for (int bx = 0; bx < 4; ++bx) {
                int n = vp8_read_coeffs(tb, D->probs[type], anz[bx] + lnz[by], q->y1, first, D->coeffs[by * 4 + bx]);
                anz[bx] = lnz[by] = (uint8_t)(n > first);
                if (n > 1 || D->coeffs[by * 4 + bx][0]) has_coeffs = true;
            }
        }
        for (int c = 0; c < 2; ++c) {
            for (int by = 0; by < 2; ++by) {
                for (int bx = 0; bx < 2; ++bx) {
                    int16_t *blk = D->coeffs[16 + c * 4 + by * 2 + bx];
                    int n = vp8_read_coeffs(tb, D->probs[2], anz[4 + c * 2 + bx] + lnz[4 + c * 2 + by], q->uv, 0, blk);
                    anz[4 + c * 2 + bx] = lnz[4 + c * 2 + by] = (uint8_t)(n > 0);
                    if (n > 1 || blk[0]) has_coeffs = true;
                }
            }
        }
    } else {
        memset(anz, 0, 8);
        memset(lnz, 0, 8);
        if (ymode != VP8_B_PRED) anz[8] = lnz[8] = 0;
    }
    D->mb_info[(size_t)my * D->mbw + mx] = (uint8_t)((segment << 2) | ((ymode == VP8_B_PRED) << 1) | ((ymode == VP8_B_PRED) || has_coeffs));

    /* luma edges: 127 above the frame, 129 left of it */
    for (int i = 0; i < 16; ++i) {
        top[1 + i] = my ? ydst[i - (ptrdiff_t)D->ys] : 127;
        left[i] = mx ? ydst[(size_t)i * D->ys - 1] : 129;
    }
    for (int i = 0; i < 4; ++i) top[17 + i] = !my ? 127 : mx == D->mbw - 1 ? top[16] : ydst[16 + i - (ptrdiff_t)D->ys];
    tl = (my && mx) ? ydst[-(ptrdiff_t)D->ys - 1] : my ? 129 : 127;
    top[0] = (uint8_t)tl;

    if (ymode == VP8_B_PRED) {
        for (int by = 0; by < 4; ++by) {
            for (int bx = 0; bx < 4; ++bx) {
                uint8_t *dst = ydst + (size_t)by * 4 * D->ys + bx * 4;
                uint8_t t[8], l[4];
                int X;
                if (by == 0) memcpy(t, top + 1 + bx * 4, 8);
                else {
                    memcpy(t, dst - D->ys, 4);
                    if (bx < 3) memcpy(t + 4, dst - D->ys + 4, 4);
                    else memcpy(t + 4, top + 17, 4);
                }
                for (int j = 0; j < 4; ++j) l[j] = bx ? dst[(size_t)j * D->ys - 1] : left[by * 4 + j];
                if (by == 0) X = top[bx * 4];
                else if (bx == 0) X = left[by * 4 - 1];
                else X = dst[-(ptrdiff_t)D->ys - 1];
                vp8_predict_4x4(dst, D->ys, bmodes[by * 4 + bx], t, l, X);
                if (vp8_block_nonzero(D->coeffs[by * 4 + bx])) vp8_idct_add(D->coeffs[by * 4 + bx], dst, D->ys);
            }
        }
    } else {
        vp8_predict_mb(ydst, D->ys, 16, ymode, top + 1, left, tl, my != 0, mx != 0);
        for (int k = 0; k < 16; ++k)
            if (vp8_block_nonzero(D->coeffs[k])) vp8_idct_add(D->coeffs[k], ydst + (size_t)(k >> 2) * 4 * D->ys + (k & 3) * 4, D->ys);
    }
    for (int c = 0; c < 2; ++c) {
        uint8_t *dst = c ? vdst : udst;
        uint8_t ctop[8], cleft[8];
        int ctl;
        for (int i = 0; i < 8; ++i) {
            ctop[i] = my ? dst[i - (ptrdiff_t)D->uvs] : 127;
            cleft[i] = mx ? dst[(size_t)i * D->uvs - 1] : 129;
        }
        ctl = (my && mx) ? dst[-(ptrdiff_t)D->uvs - 1] : my ? 129 : 127;
        vp8_predict_mb(dst, D->uvs, 8, uvmode, ctop, cleft, ctl, my != 0, mx != 0);
        for (int k = 0; k < 4; ++k)
            if (vp8_block_nonzero(D->coeffs[16 + c * 4 + k])) vp8_idct_add(D->coeffs[16 + c * 4 + k], dst + (size_t)(k >> 1) * 4 * D->uvs + (k & 1) * 4, D->uvs);
    }
}

/* ---- loop filter ---------------------------------------------------------------------- */

static inline int vp8_abs(int v) { return v < 0 ? -v : v; }
static inline int vp8_sclip1(int v) { return v < -128 ? -128 : v > 127 ? 127 : v; } /* signed 8-bit */
static inline int vp8_sclip2(int v) { return v < -16 ? -16 : v > 15 ? 15 : v; }

static inline void vp8_filter2(uint8_t *p, ptrdiff_t step)
{
    int p1 = p[-2 * step], p0 = p[-step], q0 = p[0], q1 = p[step];
    int a = 3 * (q0 - p0) + vp8_sclip1(p1 - q1);
    int a1 = vp8_sclip2((a + 4) >> 3), a2 = vp8_sclip2((a + 3) >> 3);
    p[-step] = vp8_clip8(p0 + a2);
    p[0] = vp8_clip8(q0 - a1);
}

static inline void vp8_filter4(uint8_t *p, ptrdiff_t step)
{
    int p1 = p[-2 * step], p0 = p[-step], q0 = p[0], q1 = p[step];
    int a = 3 * (q0 - p0);
    int a1 = vp8_sclip2((a + 4) >> 3), a2 = vp8_sclip2((a + 3) >> 3), a3 = (a1 + 1) >> 1;
    p[-2 * step] = vp8_clip8(p1 + a3);
    p[-step] = vp8_clip8(p0 + a2);
    p[0] = vp8_clip8(q0 - a1);
    p[step] = vp8_clip8(q1 - a3);
}

static inline void vp8_filter6(uint8_t *p, ptrdiff_t step)
{
    int p2 = p[-3 * step], p1 = p[-2 * step], p0 = p[-step], q0 = p[0], q1 = p[step], q2 = p[2 * step];
    int a = vp8_sclip1(3 * (q0 - p0) + vp8_sclip1(p1 - q1));
    int a1 = (27 * a + 63) >> 7, a2 = (18 * a + 63) >> 7, a3 = (9 * a + 63) >> 7;
    p[-3 * step] = vp8_clip8(p2 + a3);
    p[-2 * step] = vp8_clip8(p1 + a2);
    p[-step] = vp8_clip8(p0 + a1);
    p[0] = vp8_clip8(q0 - a1);
    p[step] = vp8_clip8(q1 - a2);
    p[2 * step] = vp8_clip8(q2 - a3);
}

static inline bool vp8_hev(const uint8_t *p, ptrdiff_t step, int thresh)
{
    return vp8_abs(p[-2 * step] - p[-step]) > thresh || vp8_abs(p[step] - p[0]) > thresh;
}

static inline bool vp8_needs_filter(const uint8_t *p, ptrdiff_t step, int t)
{
    return 4 * vp8_abs(p[-step] - p[0]) + vp8_abs(p[-2 * step] - p[step]) <= t;
}

static inline bool vp8_needs_filter2(const uint8_t *p, ptrdiff_t step, int t, int it)
{
    int p3 = p[-4 * step], p2 = p[-3 * step], p1 = p[-2 * step], p0 = p[-step], q0 = p[0], q1 = p[step], q2 = p[2 * step], q3 = p[3 * step];
    if (4 * vp8_abs(p0 - q0) + vp8_abs(p1 - q1) > t) return false;
    return vp8_abs(p3 - p2) <= it && vp8_abs(p2 - p1) <= it && vp8_abs(p1 - p0) <= it && vp8_abs(q3 - q2) <= it && vp8_abs(q2 - q1) <= it && vp8_abs(q1 - q0) <= it;
}

/* across: step between the two sides of the edge; along: step to the next pixel of the edge */
static void vp8_simple_edge(uint8_t *p, ptrdiff_t across, ptrdiff_t along, int size, int thresh)
{
    int t2 = 2 * thresh + 1;
    for (int i = 0; i < size; ++i, p += along)
        if (vp8_needs_filter(p, across, t2)) vp8_filter2(p, across);
}

static void vp8_mb_edge(uint8_t *p, ptrdiff_t across, ptrdiff_t along, int size, int thresh, int ithresh, int hev)
{
    int t2 = 2 * thresh + 1;
    for (int i = 0; i < size; ++i, p += along) {
        if (vp8_needs_filter2(p, across, t2, ithresh)) {
            if (vp8_hev(p, across, hev)) vp8_filter2(p, across);
            else vp8_filter6(p, across);
        }
    }
}

static void vp8_inner_edge(uint8_t *p, ptrdiff_t across, ptrdiff_t along, int size, int thresh, int ithresh, int hev)
{
    int t2 = 2 * thresh + 1;
    for (int i = 0; i < size; ++i, p += along) {
        if (vp8_needs_filter2(p, across, t2, ithresh)) {
            if (vp8_hev(p, across, hev)) vp8_filter2(p, across);
            else vp8_filter4(p, across);
        }
    }
}

static void vp8_loop_filter(vp8_dec *D)
{
    ptrdiff_t ys = (ptrdiff_t)D->ys, uvs = (ptrdiff_t)D->uvs;
    if (D->lf_level == 0) return;
    for (uint32_t my = 0; my < D->mbh; ++my) {
        for (uint32_t mx = 0; mx < D->mbw; ++mx) {
            uint8_t info = D->mb_info[(size_t)my * D->mbw + mx];
            const vp8_filter *f = &D->filter[info >> 2][(info >> 1) & 1];
            bool inner = (info & 1) != 0;
            int limit = f->limit, il = f->ilevel, hev = f->hev;
            uint8_t *y = D->y + (size_t)my * 16 * D->ys + (size_t)mx * 16;
            uint8_t *u = D->u + (size_t)my * 8 * D->uvs + (size_t)mx * 8;
            uint8_t *v = D->v + (size_t)my * 8 * D->uvs + (size_t)mx * 8;
            if (limit == 0) continue;
            if (D->simple_filter) {
                if (mx > 0) vp8_simple_edge(y, 1, ys, 16, limit + 4);
                if (inner)
                    for (int k = 4; k < 16; k += 4) vp8_simple_edge(y + k, 1, ys, 16, limit);
                if (my > 0) vp8_simple_edge(y, ys, 1, 16, limit + 4);
                if (inner)
                    for (int k = 4; k < 16; k += 4) vp8_simple_edge(y + k * ys, ys, 1, 16, limit);
            } else {
                if (mx > 0) {
                    vp8_mb_edge(y, 1, ys, 16, limit + 4, il, hev);
                    vp8_mb_edge(u, 1, uvs, 8, limit + 4, il, hev);
                    vp8_mb_edge(v, 1, uvs, 8, limit + 4, il, hev);
                }
                if (inner) {
                    for (int k = 4; k < 16; k += 4) vp8_inner_edge(y + k, 1, ys, 16, limit, il, hev);
                    vp8_inner_edge(u + 4, 1, uvs, 8, limit, il, hev);
                    vp8_inner_edge(v + 4, 1, uvs, 8, limit, il, hev);
                }
                if (my > 0) {
                    vp8_mb_edge(y, ys, 1, 16, limit + 4, il, hev);
                    vp8_mb_edge(u, uvs, 1, 8, limit + 4, il, hev);
                    vp8_mb_edge(v, uvs, 1, 8, limit + 4, il, hev);
                }
                if (inner) {
                    for (int k = 4; k < 16; k += 4) vp8_inner_edge(y + k * ys, ys, 1, 16, limit, il, hev);
                    vp8_inner_edge(u + 4 * uvs, uvs, 1, 8, limit, il, hev);
                    vp8_inner_edge(v + 4 * uvs, uvs, 1, 8, limit, il, hev);
                }
            }
        }
    }
}

/* ---- YUV 4:2:0 to RGB ------------------------------------------------------------------ */

static inline int vp8_mult_hi(int v, int coeff) { return (v * coeff) >> 8; }
static inline uint8_t vp8_clip_fix(int v) { return (v & ~16383) == 0 ? (uint8_t)(v >> 6) : v < 0 ? 0 : 255; }

static inline void vp8_yuv_to_rgba(int y, int u, int v, uint8_t *rgba)
{
    rgba[0] = vp8_clip_fix(vp8_mult_hi(y, 19077) + vp8_mult_hi(v, 26149) - 14234);
    rgba[1] = vp8_clip_fix(vp8_mult_hi(y, 19077) - vp8_mult_hi(u, 6419) - vp8_mult_hi(v, 13320) + 8708);
    rgba[2] = vp8_clip_fix(vp8_mult_hi(y, 19077) + vp8_mult_hi(u, 33050) - 17685);
    rgba[3] = 255;
}

/* One output row: luma row, the nearer chroma row (weight 3) and the farther one (weight 1). */
static void vp8_upsample_row(const uint8_t *y, const uint8_t *nu, const uint8_t *nv, const uint8_t *fu, const uint8_t *fv, uint8_t *dst, uint32_t len)
{
    uint32_t last = (len - 1) >> 1;
    vp8_yuv_to_rgba(y[0], (3 * nu[0] + fu[0] + 2) >> 2, (3 * nv[0] + fv[0] + 2) >> 2, dst);
    for (uint32_t x = 1; x <= last; ++x) {
        int su = nu[x - 1] + nu[x] + fu[x - 1] + fu[x] + 8, sv = nv[x - 1] + nv[x] + fv[x - 1] + fv[x] + 8;
        int u12 = (su + 2 * (nu[x] + fu[x - 1])) >> 3, v12 = (sv + 2 * (nv[x] + fv[x - 1])) >> 3;
        int u03 = (su + 2 * (nu[x - 1] + fu[x])) >> 3, v03 = (sv + 2 * (nv[x - 1] + fv[x])) >> 3;
        vp8_yuv_to_rgba(y[2 * x - 1], (u12 + nu[x - 1]) >> 1, (v12 + nv[x - 1]) >> 1, dst + (size_t)(2 * x - 1) * 4);
        vp8_yuv_to_rgba(y[2 * x], (u03 + nu[x]) >> 1, (v03 + nv[x]) >> 1, dst + (size_t)(2 * x) * 4);
    }
    if (!(len & 1)) vp8_yuv_to_rgba(y[len - 1], (3 * nu[last] + fu[last] + 2) >> 2, (3 * nv[last] + fv[last] + 2) >> 2, dst + (size_t)(len - 1) * 4);
}

/* ---- entry points ---------------------------------------------------------------------- */

bool xx_webp_vp8_info(const uint8_t *d, size_t n, uint32_t *w, uint32_t *h)
{
    if (n < 10) return false;
    if (d[0] & 1) return false; /* not a key frame */
    if (d[3] != 0x9d || d[4] != 0x01 || d[5] != 0x2a) return false;
    *w = xx_image_rd_u16le(d + 6) & 0x3fff;
    *h = xx_image_rd_u16le(d + 8) & 0x3fff;
    return *w && *h;
}

xx_image_status xx_webp_vp8_decode(const uint8_t *d, size_t n, uint32_t *width, uint32_t *height, uint64_t max_pixels, uint8_t **rgba)
{
    vp8_dec *D;
    vp8_bool hb;
    uint32_t w, h, tag, part0, cw, ch;
    xx_image_status st;
    uint8_t *out = NULL;

    *rgba = NULL;
    if (!xx_webp_vp8_info(d, n, &w, &h)) return XX_IMAGE_ERR_FORMAT;
    *width = w;
    *height = h;
    if ((uint64_t)w * h > max_pixels) return XX_IMAGE_ERR_LIMIT;
    tag = (uint32_t)d[0] | ((uint32_t)d[1] << 8) | ((uint32_t)d[2] << 16);
    if (((tag >> 1) & 7) > 3) return XX_IMAGE_ERR_UNSUPPORTED;
    part0 = tag >> 5;
    if (part0 > n - 10) part0 = (uint32_t)(n - 10); /* truncated: decode what is there */
    D = (vp8_dec *)calloc(1, sizeof(vp8_dec));
    if (!D) return XX_IMAGE_ERR_MEMORY;
    D->w = w;
    D->h = h;
    D->mbw = (w + 15) / 16;
    D->mbh = (h + 15) / 16;
    D->ys = D->mbw * 16;
    D->uvs = D->mbw * 8;
    D->y = (uint8_t *)calloc((size_t)D->ys * D->mbh * 16, 1);
    D->u = (uint8_t *)calloc((size_t)D->uvs * D->mbh * 8, 1);
    D->v = (uint8_t *)calloc((size_t)D->uvs * D->mbh * 8, 1);
    D->above_modes = (uint8_t *)calloc((size_t)D->mbw * 4, 1);
    D->above_nz = (uint8_t *)calloc((size_t)D->mbw * 9, 1);
    D->mb_info = (uint8_t *)calloc((size_t)D->mbw * D->mbh, 1);
    out = (uint8_t *)malloc((size_t)w * h * 4);
    if (!D->y || !D->u || !D->v || !D->above_modes || !D->above_nz || !D->mb_info || !out) {
        st = XX_IMAGE_ERR_MEMORY;
        goto done;
    }
    vp8_bool_init(&hb, d + 10, part0);
    st = vp8_parse_header(D, &hb, d, n, 10 + (size_t)part0);
    if (st != XX_IMAGE_OK) goto done;
    for (uint32_t my = 0; my < D->mbh; ++my) {
        vp8_bool *tb = &D->part[my & (uint32_t)(D->nparts - 1)];
        memset(D->left_modes, B_DC, 4);
        memset(D->left_nz, 0, 9);
        for (uint32_t mx = 0; mx < D->mbw; ++mx) vp8_decode_mb(D, &hb, tb, mx, my);
    }
    vp8_loop_filter(D);
    cw = (w + 1) / 2;
    ch = (h + 1) / 2;
    (void)cw;
    for (uint32_t yy = 0; yy < h; ++yy) {
        uint32_t nr, fr;
        if (yy == 0) nr = fr = 0;
        else if (yy & 1) {
            nr = (yy - 1) / 2;
            fr = nr + 1 < ch ? nr + 1 : ch - 1;
        } else {
            nr = yy / 2;
            fr = nr - 1;
        }
        vp8_upsample_row(D->y + (size_t)yy * D->ys, D->u + (size_t)nr * D->uvs, D->v + (size_t)nr * D->uvs, D->u + (size_t)fr * D->uvs, D->v + (size_t)fr * D->uvs,
                         out + (size_t)yy * w * 4, w);
    }
    *rgba = out;
    out = NULL;
    st = XX_IMAGE_OK;
done:
    free(D->y);
    free(D->u);
    free(D->v);
    free(D->above_modes);
    free(D->above_nz);
    free(D->mb_info);
    free(D);
    free(out);
    return st;
}
