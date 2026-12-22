/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * QUAD 1.12 decoder, written from a prose description of the format.
 *
 * File: LE32 plain size, then one range-coded stream to the end of the file
 * (5 priming bytes first). The plain data is cut into blocks of 2^24 bytes.
 * Every coding step yields a literal or a match of 3..256 bytes whose source
 * is picked by a 6-bit index into the ring of the last 64 block positions
 * that followed the same two bytes (reduced-offset LZ). Symbols come from an
 * adaptive frequency model: 1024 context tables (previous byte + top two bits
 * of the byte before) with an escape to an order-0 table under exclusion.
 * After a block is complete an x86 CALL/JMP address filter is undone on it.
 * There is no magic, no checksum and no end marker: the only integrity
 * evidence is that the coder stays consistent and consumes the file exactly.
 */

#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/algo/quad_codec/xx_quad_codec.h"

#include "xxfclib/memory/xx_memory.h"

#define XX_QUAD_BLOCK ((uint32_t)1U << 24)
#define XX_QUAD_SYMBOLS 511U /* 0..255 literals, 256..509 match lengths 3..256, 510 escape */
#define XX_QUAD_ESCAPE 510U
#define XX_QUAD_CONTEXTS 1024U
#define XX_QUAD_RING 64U
#define XX_QUAD_TOP ((uint32_t)1U << 24)

#define XX_QUAD_GROUP_SHIFT 4U
#define XX_QUAD_GROUPS 32U

typedef struct xx_quad_counter_s {
    uint16_t total; /* maintained incrementally, wraps; never the "repaired" sum */
    /* Exact sums of 16 neighbouring frequencies (each at most 259, so 16 bits hold them):
     * only a shortcut for the cumulative walk, they never replace `total`. */
    uint16_t group[XX_QUAD_GROUPS];
    uint16_t freq[XX_QUAD_GROUPS << XX_QUAD_GROUP_SHIFT]; /* entry 511 is padding and stays 0 */
} xx_quad_counter;

typedef struct xx_quad_state_s {
    const uint8_t *in;
    size_t in_size, in_pos;
    uint32_t range, code;
    bool failed;
    xx_quad_counter *context; /* XX_QUAD_CONTEXTS tables */
    xx_quad_counter order0, exclusion, index;
    uint32_t *ring;  /* 65536 rings of XX_QUAD_RING block positions */
    uint8_t *head;   /* newest slot of each ring */
    uint8_t *filled; /* slots written in the current block, saturating at 64 */
} xx_quad_state;

static void xx_quad_halve(xx_quad_counter *c)
{
    uint32_t sum = 0U;
    unsigned g, i;
    for (g = 0U; g < XX_QUAD_GROUPS; ++g) {
        uint16_t *f = &c->freq[g << XX_QUAD_GROUP_SHIFT];
        uint32_t part = 0U;
        for (i = 0U; i < (1U << XX_QUAD_GROUP_SHIFT); ++i) {
            f[i] = (uint16_t)(f[i] - (f[i] >> 1U));
            part += f[i];
        }
        c->group[g] = (uint16_t)part;
        sum += part;
    }
    c->total = (uint16_t)sum;
}

/* Main-model update: +4, halve when the single frequency reaches 256. */
static void xx_quad_update_symbol(xx_quad_counter *c, unsigned s)
{
    c->total = (uint16_t)(c->total + 4U);
    c->freq[s] = (uint16_t)(c->freq[s] + 4U);
    c->group[s >> XX_QUAD_GROUP_SHIFT] = (uint16_t)(c->group[s >> XX_QUAD_GROUP_SHIFT] + 4U);
    if (c->freq[s] >= 256U) xx_quad_halve(c);
}

/* Match-index update: +8, halve when the total reaches 32768. */
static void xx_quad_update_index(xx_quad_counter *c, unsigned s)
{
    c->freq[s] = (uint16_t)(c->freq[s] + 8U);
    c->group[s >> XX_QUAD_GROUP_SHIFT] = (uint16_t)(c->group[s >> XX_QUAD_GROUP_SHIFT] + 8U);
    c->total = (uint16_t)(c->total + 8U);
    if (c->total >= 32768U) xx_quad_halve(c);
}

/* Decode one symbol with the stored 16-bit total. Returns XX_QUAD_SYMBOLS on error. */
static unsigned xx_quad_decode(xx_quad_state *st, const xx_quad_counter *c)
{
    uint32_t total = c->total, target, sum = 0U, f;
    unsigned s, g;
    if (!total || st->failed) {
        st->failed = true;
        return XX_QUAD_SYMBOLS;
    }
    st->range /= total; /* range >= 2^24 and total < 2^16: never 0 */
    target = st->code / st->range;
    if (target >= total) {
        st->failed = true;
        return XX_QUAD_SYMBOLS;
    }
    /* First symbol whose cumulative frequency exceeds the target: skip whole groups, then walk one. */
    for (g = 0U; g < XX_QUAD_GROUPS; ++g) {
        if (sum + c->group[g] > target) break;
        sum += c->group[g];
    }
    if (g == XX_QUAD_GROUPS) { /* the stored total was larger than the real sum */
        st->failed = true;
        return XX_QUAD_SYMBOLS;
    }
    for (s = g << XX_QUAD_GROUP_SHIFT;; ++s) { /* ends inside the group: its sum exceeds the target */
        sum += c->freq[s];
        if (sum > target) break;
    }
    f = c->freq[s];
    st->code -= (sum - f) * st->range;
    st->range *= f;
    while (st->range < XX_QUAD_TOP) {
        if (st->in_pos >= st->in_size) {
            st->failed = true;
            return XX_QUAD_SYMBOLS;
        }
        st->range <<= 8U;
        st->code = (st->code << 8U) + st->in[st->in_pos++];
    }
    return s;
}

/* One literal/match symbol (0..509) in context k; XX_QUAD_SYMBOLS on error. */
static unsigned xx_quad_decode_main(xx_quad_state *st, unsigned k)
{
    xx_quad_counter *c = &st->context[k];
    unsigned s;
    if (c->total) {
        s = xx_quad_decode(st, c);
        if (s >= XX_QUAD_SYMBOLS) return XX_QUAD_SYMBOLS;
        if (s == XX_QUAD_ESCAPE) {
            /* Order-0 table without the symbols the context already knows,
             * taken before any update of the context table. */
            uint32_t sum = 0U;
            unsigned g, i;
            for (g = 0U; g < XX_QUAD_GROUPS; ++g) {
                const uint16_t *known = &c->freq[g << XX_QUAD_GROUP_SHIFT], *base = &st->order0.freq[g << XX_QUAD_GROUP_SHIFT];
                uint16_t *f = &st->exclusion.freq[g << XX_QUAD_GROUP_SHIFT];
                uint32_t part = 0U;
                /* order0.freq[510] and the padding entry are 0, so the last group needs no special case */
                for (i = 0U; i < (1U << XX_QUAD_GROUP_SHIFT); ++i) {
                    f[i] = (uint16_t)(base[i] & (uint16_t)(0U - (unsigned)(known[i] == 0U))); /* 0 for known symbols */
                    part += f[i];
                }
                st->exclusion.group[g] = (uint16_t)part;
                sum += part;
            }
            st->exclusion.total = (uint16_t)sum;
            s = xx_quad_decode(st, &st->exclusion);
            if (s >= XX_QUAD_ESCAPE) {
                st->failed = true;
                return XX_QUAD_SYMBOLS;
            }
            xx_quad_update_symbol(&st->order0, s);
            xx_quad_update_symbol(c, XX_QUAD_ESCAPE);
        }
        xx_quad_update_symbol(c, s);
    } else {
        s = xx_quad_decode(st, &st->order0);
        if (s >= XX_QUAD_ESCAPE) {
            st->failed = true;
            return XX_QUAD_SYMBOLS;
        }
        xx_quad_update_symbol(&st->order0, s);
        xx_quad_update_symbol(c, XX_QUAD_ESCAPE);
        xx_quad_update_symbol(c, s);
    }
    return s;
}

/* Undo the E8/E9 relative-to-absolute address transform of one block. */
static void xx_quad_unfilter(uint8_t *b, uint32_t n)
{
    uint32_t p = 0U;
    if (n < 5U) return;
    while (p < n - 4U) {
        uint8_t op = b[p++];
        int32_t a;
        uint32_t u;
        if (op != 0xE8U && op != 0xE9U) continue;
        u = (uint32_t)b[p] | ((uint32_t)b[p + 1U] << 8U) | ((uint32_t)b[p + 2U] << 16U) | ((uint32_t)b[p + 3U] << 24U);
        a = (int32_t)u;
        if (a < 0) {
            if ((int64_t)a + (int64_t)p >= 0) u += n;
        } else if ((uint32_t)a < n) {
            u -= p;
        }
        b[p] = (uint8_t)u;
        b[p + 1U] = (uint8_t)(u >> 8U);
        b[p + 2U] = (uint8_t)(u >> 16U);
        b[p + 3U] = (uint8_t)(u >> 24U);
        p += 4U;
    }
}

static bool xx_quad_block(xx_quad_state *st, uint8_t *b, uint32_t n, xx_pd_struct *pd)
{
    uint32_t i = 0U, poll = 0U;
    xx_rt_memset(st->filled, 0, 65536U);
    /* The first two bytes of every block: context 0, literals only, no ring entry. */
    while (i < 2U && i < n) {
        unsigned s = xx_quad_decode_main(st, 0U);
        if (s >= 256U) return false;
        b[i++] = (uint8_t)s;
    }
    while (i < n) {
        uint32_t x = (uint32_t)b[i - 2U] | ((uint32_t)b[i - 1U] << 8U); /* older byte is the low byte */
        uint32_t start = i;
        unsigned s = xx_quad_decode_main(st, x >> 6U);
        if (s >= XX_QUAD_ESCAPE) return false;
        if (s < 256U) {
            b[i++] = (uint8_t)s;
        } else {
            uint32_t len = s - 253U, src;
            unsigned m = xx_quad_decode(st, &st->index);
            if (m >= XX_QUAD_RING) return false;
            xx_quad_update_index(&st->index, m);
            /* Only slots written in this block are valid; the encoder starts each block with empty history. */
            if (m >= st->filled[x] || len > n - i) return false;
            src = st->ring[(size_t)x * XX_QUAD_RING + ((st->head[x] - m) & (XX_QUAD_RING - 1U))];
            if (src >= i) return false;
            while (len--) b[i++] = b[src++]; /* ascending, may overlap its own output */
        }
        st->head[x] = (uint8_t)((st->head[x] + 1U) & (XX_QUAD_RING - 1U));
        st->ring[(size_t)x * XX_QUAD_RING + st->head[x]] = start;
        if (st->filled[x] < XX_QUAD_RING) ++st->filled[x];
        if (++poll >= 16384U) {
            poll = 0U;
            if (pd && xx_pd_is_stopped(pd)) return false;
        }
    }
    xx_quad_unfilter(b, n);
    return true;
}

bool xx_quad_codec_plain_size(const uint8_t *input, size_t input_size, uint32_t *plain_size)
{
    uint32_t z;
    if (!input || !plain_size || input_size < 9U) return false;
    z = (uint32_t)input[0] | ((uint32_t)input[1] << 8U) | ((uint32_t)input[2] << 16U) | ((uint32_t)input[3] << 24U);
    if (z & UINT32_C(0x80000000)) return false;
    *plain_size = z;
    return true;
}

bool xx_quad_codec_decode(const uint8_t *input, size_t input_size, uint8_t *output, size_t output_size, xx_pd_struct *pd)
{
    xx_quad_state *st;
    uint32_t z;
    size_t done = 0U;
    unsigned i;
    bool ok = false;
    if (!xx_quad_codec_plain_size(input, input_size, &z) || (size_t)z != output_size || (output_size && !output)) return false;
    /* The coder reads at least one byte per 2^16-fold narrowing; a symbol costs
     * nothing only at probability 1, which the escape/order-0 tables never reach
     * for long. Still, nothing here depends on that: every loop is bounded by
     * the declared size and input reads are checked. */
    st = (xx_quad_state *)xx_mem_calloc(1U, sizeof(*st));
    if (!st) return false;
    st->context = (xx_quad_counter *)xx_mem_calloc(XX_QUAD_CONTEXTS, sizeof(xx_quad_counter));
    st->ring = (uint32_t *)xx_mem_alloc((size_t)65536U * XX_QUAD_RING * sizeof(uint32_t));
    st->head = (uint8_t *)xx_mem_calloc(65536U, 1U);
    st->filled = (uint8_t *)xx_mem_calloc(65536U, 1U);
    if (!st->context || !st->ring || !st->head || !st->filled) goto done;
    for (i = 0U; i < XX_QUAD_ESCAPE; ++i) {
        st->order0.freq[i] = 1U;
        ++st->order0.group[i >> XX_QUAD_GROUP_SHIFT];
    }
    st->order0.total = (uint16_t)XX_QUAD_ESCAPE;
    for (i = 0U; i < XX_QUAD_RING; ++i) {
        st->index.freq[i] = 1U;
        ++st->index.group[i >> XX_QUAD_GROUP_SHIFT];
    }
    st->index.total = (uint16_t)XX_QUAD_RING;
    st->in = input;
    st->in_size = input_size;
    st->in_pos = 4U;
    st->range = UINT32_MAX;
    for (i = 0U; i < 5U; ++i) st->code = (st->code << 8U) + input[st->in_pos++]; /* the first priming byte falls out */
    while (done < output_size) {
        size_t left = output_size - done;
        uint32_t n = left > XX_QUAD_BLOCK ? XX_QUAD_BLOCK : (uint32_t)left;
        if (!xx_quad_block(st, output + done, n, pd) || st->failed) goto done;
        done += n;
    }
    /* No end marker: a valid file is consumed to its last byte. */
    ok = !st->failed && st->in_pos == st->in_size && !(pd && xx_pd_is_stopped(pd));
done:
    xx_mem_free(st->context);
    xx_mem_free(st->ring);
    xx_mem_free(st->head);
    xx_mem_free(st->filled);
    xx_mem_free(st);
    return ok;
}
