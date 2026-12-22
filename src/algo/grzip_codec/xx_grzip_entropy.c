/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * GRZipII entropy stage, written from a prose description of the format.
 *
 * The stage output (the sort-transform column) is coded as runs: for each run
 * the rank of its byte in an adaptive list, then the run length. Ranks 0..2
 * and "escape" form a 4-way class coded with three mixed frequency models;
 * escaped ranks are a group number (unary, binary models) and a position in
 * the group (binary tree). Group 6, position 127 ends the stream. Run lengths
 * are a unary magnitude and that many low bits. The list is either the
 * weighted-frequency list (every use awards a weight that decays at fixed
 * distances; penalised bytes sink behind heavier ones) or a move-to-front
 * list; everything else is common to both variants.
 */

#include "xxfclib/rt/xx_rt.h"
#include "xx_grzip_codec_internal.h"

#include "xxfclib/memory/xx_memory.h"

#define XX_GRZ_TOP ((uint32_t)1U << 24)
#define XX_GRZ_PROB_BITS 11U
#define XX_GRZ_PROB_ONE 2048U
#define XX_GRZ_HISTORY 4096U /* ring; the farthest penalty looks 2048 runs back */
#define XX_GRZ_AWARD 131072
#define XX_GRZ_MAX_MAGNITUDE 23U /* slot 23 exists in the tables but has no run-length base */

typedef struct xx_grz_class_s {
    uint32_t f[4];
    uint32_t total;
} xx_grz_class;

typedef struct xx_grz_entropy_s {
    const uint8_t *in;
    uint32_t in_size, in_pos;
    uint32_t range, code;
    bool failed;
    xx_grz_class global, by_byte[256], by_history[1024];
    uint32_t group[8], group_ctx[7][8], tree[7][128];
    uint32_t run_ctx[64][24], run_byte[256][24], run_low[24][24];
    /* Ranking list: 256 bytes plus a sentinel (weight -1) that stays last. */
    uint16_t list[257];
    uint16_t where[257];
    int32_t weight[257];
    uint8_t history[XX_GRZ_HISTORY];
} xx_grz_entropy;

/* Penalties at distances 1, 2, 4, ..., 2048 runs back; they sum to the award. */
static const int32_t xx_grz_penalty[12] = {114688, 7272, 4240, 2364, 1263, 649, 320, 153, 70, 31, 14, 8};

static void xx_grz_commit(xx_grz_entropy *e, uint32_t low, uint32_t f)
{
    e->code -= low * e->range;
    e->range *= f;
    if (!e->range || e->code >= e->range) {
        e->failed = true;
        e->range = UINT32_MAX; /* keep later divisions defined; the caller stops on failed */
        return;
    }
    while (e->range < XX_GRZ_TOP) {
        if (e->in_pos >= e->in_size) {
            e->failed = true;
            e->range = UINT32_MAX;
            return;
        }
        e->code = (e->code << 8U) | e->in[e->in_pos++];
        e->range <<= 8U;
    }
}

/* One binary decision with p = chance of a 0 bit in 1/2048 units (1..2047). */
static unsigned xx_grz_bit(xx_grz_entropy *e, uint32_t p)
{
    /* code / range < p  <=>  code < p * range; range < 2^21 here, so the product fits. */
    e->range >>= XX_GRZ_PROB_BITS;
    if (e->code < p * e->range) {
        xx_grz_commit(e, 0U, p);
        return 0U;
    }
    xx_grz_commit(e, p, XX_GRZ_PROB_ONE - p);
    return 1U;
}

static void xx_grz_adapt(uint32_t *q, unsigned bit, unsigned shift)
{
    if (bit) *q -= *q >> shift;
    else *q += (XX_GRZ_PROB_ONE - *q) >> shift;
}

static void xx_grz_fill(uint32_t *p, size_t count)
{
    size_t i;
    for (i = 0U; i < count; ++i) p[i] = XX_GRZ_PROB_ONE / 2U;
}

bool xx_grzip_entropy_decode(const uint8_t *in, uint32_t in_size, uint8_t *out, uint32_t n, bool mtf, xx_pd_struct *pd)
{
    static const uint16_t group_base[7] = {3U, 5U, 9U, 17U, 33U, 65U, 129U};
    xx_grz_entropy *e;
    uint32_t produced = 0U, t = 0U;
    unsigned prev = 0U, hctx = 0U, rctx = 0U, gprev = 0U, i;
    bool ok = false;
    if (!in || in_size < 5U || (n && !out)) return false;
    e = (xx_grz_entropy *)xx_mem_calloc(1U, sizeof(*e));
    if (!e) return false;
    e->in = in;
    e->in_size = in_size;
    e->in_pos = 5U; /* byte 0 is read and discarded, bytes 1..4 prime the code */
    e->range = UINT32_MAX;
    e->code = ((uint32_t)in[1] << 24U) | ((uint32_t)in[2] << 16U) | ((uint32_t)in[3] << 8U) | (uint32_t)in[4];
    for (i = 0U; i < 4U; ++i) e->global.f[i] = 1U;
    e->global.total = 4U;
    xx_grz_fill(e->group, 8U);
    xx_grz_fill(&e->group_ctx[0][0], 7U * 8U);
    xx_grz_fill(&e->tree[0][0], 7U * 128U);
    xx_grz_fill(&e->run_ctx[0][0], 64U * 24U);
    xx_grz_fill(&e->run_byte[0][0], 256U * 24U);
    xx_grz_fill(&e->run_low[0][0], 24U * 24U);
    for (i = 0U; i <= 256U; ++i) {
        e->list[i] = (uint16_t)i;
        e->where[i] = (uint16_t)i;
    }
    e->weight[256] = -1;

    for (;;) {
        xx_grz_class *b = &e->by_byte[prev], *h = &e->by_history[4U * hctx + (rctx & 3U)];
        uint32_t freq[4], total, v, low = 0U, run, m;
        unsigned r, rc, idx, ch, cls, magnitude;
        uint32_t *u, *w;

        if ((t & 4095U) == 0U && pd && xx_pd_is_stopped(pd)) break;

        /* Rank class: the three models are summed, then each is bumped and
         * rescaled on its own threshold and rounding. */
        for (i = 0U; i < 4U; ++i) freq[i] = e->global.f[i] + h->f[i] + b->f[i];
        total = e->global.total + h->total + b->total;
        e->range /= total; /* total >= 4 (the global model never reaches 0) and < 2^24 */
        v = e->code / e->range;
        if (v >= total) break;
        for (r = 0U; r < 4U; ++r) {
            if (low + freq[r] > v) break;
            low += freq[r];
        }
        if (r == 4U) break;
        xx_grz_commit(e, low, freq[r]);
        if (e->failed) break;
        e->global.f[r] += 2U;
        e->global.total += 2U;
        h->f[r] += 2U;
        h->total += 2U;
        b->f[r] += 2U;
        b->total += 2U;
        if (e->global.total > 58U) {
            e->global.total = 0U;
            for (i = 0U; i < 4U; ++i) {
                e->global.f[i] = (e->global.f[i] + 1U) >> 1U;
                e->global.total += e->global.f[i];
            }
        }
        if (b->total > 62U) {
            b->total = 0U;
            for (i = 0U; i < 4U; ++i) {
                b->f[i] >>= 1U;
                b->total += b->f[i];
            }
        }
        if (h->total > 204U) {
            h->total = 0U;
            for (i = 0U; i < 4U; ++i) {
                h->f[i] >>= 1U;
                h->total += h->f[i];
            }
        }

        rc = r;
        if (r == 3U) {
            /* Escaped rank: group number in unary (no terminating bit after group 5),
             * then g + 1 position bits through the group's binary tree. */
            unsigned g = 0U, node = 1U, q = 0U, bit;
            while (g != 6U) {
                uint32_t *a = &e->group[g], *c = &e->group_ctx[gprev][g];
                bit = xx_grz_bit(e, (*a + *c) >> 1U);
                xx_grz_adapt(a, bit, 4U);
                xx_grz_adapt(c, bit, 6U);
                if (!bit) break;
                ++g;
            }
            gprev = g;
            for (i = 0U; i <= g; ++i) {
                uint32_t *p = &e->tree[g][node];
                bit = xx_grz_bit(e, *p);
                xx_grz_adapt(p, bit, 7U);
                node = 2U * node + bit;
                q = 2U * q + bit;
            }
            if (e->failed) break;
            if (g == 6U && q == 127U) { /* end code */
                ok = produced == n;
                break;
            }
            rc = group_base[g] + q;
        }

        /* Rank code -> list index is shifted by one: code 255 is the front. */
        idx = (rc + 1U) & 255U;
        ch = e->list[idx];
        if (t >= n) break; /* more runs than output bytes */
        if (mtf) {
            for (i = idx; i > 0U; --i) e->list[i] = e->list[i - 1U];
            e->list[0] = (uint16_t)ch;
        } else {
            unsigned d;
            e->history[t & (XX_GRZ_HISTORY - 1U)] = (uint8_t)ch;
            /* Award and unconditional move to the front. */
            e->weight[ch] += XX_GRZ_AWARD;
            for (i = idx; i > 0U; --i) {
                e->list[i] = e->list[i - 1U];
                e->where[e->list[i]] = (uint16_t)i;
            }
            e->list[0] = (uint16_t)ch;
            e->where[ch] = 0U;
            /* Penalties in ascending distance; a penalised byte other than the
             * current one sinks behind strictly heavier successors. */
            for (d = 0U; d < 12U; ++d) {
                uint32_t distance = (uint32_t)1U << d;
                unsigned c, j;
                int32_t wc;
                if (t < distance) break;
                c = e->history[(t - distance) & (XX_GRZ_HISTORY - 1U)];
                wc = (e->weight[c] -= xx_grz_penalty[d]);
                if (c == ch) continue;
                j = e->where[c];
                while (j < 255U && e->weight[e->list[j + 1U]] > wc) {
                    e->list[j] = e->list[j + 1U];
                    e->where[e->list[j]] = (uint16_t)j;
                    ++j;
                }
                e->list[j] = (uint16_t)c;
                e->where[c] = (uint16_t)j;
            }
        }
        ++t;

        cls = rc < 3U ? rc : 3U;
        hctx = ((hctx << 2U) | cls) & 0xFFU;

        /* Run length: unary magnitude mixed from two models, then the low bits. */
        u = e->run_ctx[rctx + 16U * cls];
        w = e->run_byte[ch];
        magnitude = 0U;
        for (;;) {
            unsigned bit = xx_grz_bit(e, (u[magnitude] + w[magnitude]) >> 1U);
            xx_grz_adapt(&u[magnitude], bit, 6U);
            xx_grz_adapt(&w[magnitude], bit, 3U);
            if (!bit) break;
            if (++magnitude >= XX_GRZ_MAX_MAGNITUDE) {
                e->failed = true;
                break;
            }
        }
        if (e->failed) break;
        rctx = ((rctx << 1U) | (magnitude >= 2U ? 1U : 0U)) & 0xFU;
        m = 0U;
        for (i = 0U; i < magnitude; ++i) {
            uint32_t *p = &e->run_low[magnitude][i];
            unsigned bit = xx_grz_bit(e, *p);
            xx_grz_adapt(p, bit, 6U);
            m = 2U * m + bit;
        }
        if (e->failed) break;
        run = ((uint32_t)1U << magnitude) + m;
        if (run > n - produced) break;
        xx_rt_memset(out + produced, (int)ch, run);
        produced += run;
        prev = ch;
    }
    xx_mem_free(e);
    return ok;
}
