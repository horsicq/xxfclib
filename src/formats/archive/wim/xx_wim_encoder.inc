/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * WIM chunk encoders: XPRESS, LZX and LZMS.  Included at the end of
 * xx_wim_codec.c, because an encoder is defined by the decoder it has to
 * satisfy and the LZMS one must build its adaptive codes with the very same
 * routine the decoder uses.
 *
 * The encoders were written against the decoders in xx_wim_codec.c and the
 * published format descriptions ([MS-XCA] for XPRESS, the LZX DELTA / CAB
 * description for LZX).  No other compressor's source was consulted; the
 * output only has to be a stream the decoders accept, and is not meant to
 * match any other program's bytes.
 *
 * Common parts
 *   - a hash-chain match finder over one chunk (at most 32768 bytes);
 *   - a greedy / lazy parser that knows about repeat offsets;
 *   - for XPRESS and LZX at higher levels, a shortest-path parser that prices
 *     every literal and match with the code lengths of the previous pass;
 *   - a length-limited canonical Huffman code builder that always returns a
 *     complete code (strict decoders refuse incomplete ones).
 *
 * A chunk is one independent stream.  Every writer checks its output space;
 * when the stream does not fit the encoder returns 0 and the caller stores
 * the chunk raw.
 */

#define WE_CHUNK 32768U
#define WE_HASH_BITS 15U
#define WE_HASH_SIZE (1U << WE_HASH_BITS)
#define WE_CANDS 8U
#define WE_INF 0x7FFFFFFFU
#define WE_SYMS 512U
#define WE_BIT_BUF (2U * WE_CHUNK)
#define WE_LZX_SLOTS 30U
#define WE_LZX_MAIN (256U + 8U * WE_LZX_SLOTS)
#define WE_LZX_MAX_LEN 257U
#define WE_LZX_MAX_OFF 32765U

/* One parsed item.  off == 0 is a literal (len == 1), otherwise a match. */
typedef struct we_match_s {
    uint16_t len;
    uint16_t off;
} we_match;

/* Scratch of the Huffman code builder. */
typedef struct we_huff_s {
    uint32_t key[WE_SYMS];
    uint32_t node_freq[WE_SYMS];
    uint16_t node_parent[WE_SYMS];
    uint16_t leaf_parent[WE_SYMS];
    uint16_t depth[WE_SYMS];
    uint8_t len[WE_SYMS];
} we_huff;

/* Most-significant-bit-first writer of 16-bit little-endian words. */
typedef struct we_bits_s {
    uint8_t *out;
    size_t cap;
    size_t pos;
    uint64_t acc;
    unsigned count;
    bool overflow;
} we_bits;

/* LZMS encoder state: the decoder's model plus the code words. */
typedef struct lzms_enc_s {
    lzms_state st;
    uint16_t codes[3][WH_MAX_SYMS];
    uint8_t *rc_out;
    size_t rc_cap;
    size_t rc_pos;
    uint32_t low;
    uint32_t range;
    bool overflow;
    we_bits bits;
} lzms_enc;

struct xx_wim_encoder {
    unsigned method;
    unsigned depth;  /* hash chain steps per search */
    unsigned depth_final; /* the level's depth; depth is lowered for a statistics-only parse */
    unsigned nice;   /* a match this long is taken without looking further */
    unsigned passes; /* shortest-path passes (0 = lazy parse only) */
    bool lazy;
    uint32_t size;    /* bytes in the current chunk */
    uint32_t max_len; /* longest match the format codes */
    uint32_t max_off; /* farthest offset the format codes */
    uint32_t far3;    /* a 3-byte match farther than this is not worth coding */
    const uint8_t *data; /* the chunk as the entropy coder sees it */
    uint8_t *copy;       /* filtered copy of the chunk (LZX, LZMS) */
    uint16_t *head;      /* hash -> position + 1 */
    uint16_t *prev;      /* position -> earlier position + 1 with the same hash */
    we_match *tokens;    /* WE_CHUNK items */
    we_match *tok;       /* first item of the current parse */
    size_t ntok;
    uint16_t *off_slot; /* offset -> slot (XPRESS: bit count) */
    uint8_t *len_slot;  /* LZMS: length -> slot */
    /* shortest-path parser */
    we_match *cands;
    uint8_t *cand_count;
    uint32_t *cost;
    we_match *path;
    uint16_t *path_reps;
    /* LZMS */
    lzms_enc *lzms;
    uint8_t *bit_buf;
    /* entropy coding of one chunk */
    we_huff huff;
    uint32_t freq_main[WE_SYMS], freq_len[256], freq_aux[20];
    uint8_t len_main[WE_SYMS], len_len[256], len_aux[20];
    uint16_t code_main[WE_SYMS], code_len[256], code_aux[20];
    uint8_t cost_main[WE_SYMS], cost_len[256];
    uint16_t pre_items[256];
    /* LZMS price model, in sixteenths of a bit */
    uint32_t freq_slot[64];
    uint8_t len_slot_code[64];
    uint16_t code_slot[64];
    uint16_t price_lit[256], price_off[256], price_len[64];
    uint32_t price_literal, price_explicit, price_rep[3];
    uint32_t lzx_base[WE_LZX_SLOTS];
    uint8_t lzx_extra[WE_LZX_SLOTS];
};

static uint32_t we_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8U) | ((uint32_t)p[2] << 16U) | ((uint32_t)p[3] << 24U);
}

static void we_put_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8U);
    p[2] = (uint8_t)(v >> 16U);
    p[3] = (uint8_t)(v >> 24U);
}

/* ---------------------------------------------------------------------- */
/* Huffman code construction                                               */

/* Canonical code words for a set of lengths: shorter codes first, equal
 * lengths in symbol order, as wh_build() numbers them. */
static void we_canonical(const uint8_t *lens, unsigned n, uint16_t *codes)
{
    uint32_t count[WH_MAX_LEN + 1U], next[WH_MAX_LEN + 1U], code = 0U;
    unsigned i, len;
    xx_rt_memset(count, 0, sizeof(count));
    for (i = 0U; i < n; ++i) ++count[lens[i]];
    count[0] = 0U;
    next[0] = 0U;
    for (len = 1U; len <= WH_MAX_LEN; ++len) {
        next[len] = code;
        code = (code + count[len]) << 1U;
    }
    for (i = 0U; i < n; ++i) codes[i] = lens[i] != 0U ? (uint16_t)next[lens[i]]++ : (uint16_t)0U;
}

/* Lengths (at most max_len) and code words for the symbols with a non-zero
 * frequency; n is 2..WE_SYMS.  The code is always complete: a lone symbol gets
 * a one-bit code and an unused neighbour gets the other one-bit code. */
static void we_make_code(we_huff *h, const uint32_t *freq, unsigned n, unsigned max_len, uint8_t *lens, uint16_t *codes)
{
    unsigned m = 0U, i;
    xx_rt_memset(lens, 0, n);
    for (i = 0U; i < n; ++i)
        if (freq[i] != 0U) h->key[m++] = ((freq[i] > 0x3FFFFFU ? 0x3FFFFFU : freq[i]) << 10U) | i;
    if (m == 1U) {
        unsigned sym = h->key[0] & 1023U;
        lens[sym] = 1U;
        lens[sym != 0U ? 0U : 1U] = 1U;
    } else if (m >= 2U) {
        unsigned leaf = 0U, b = 0U, e = 0U;
        uint32_t full = (uint32_t)1U << max_len, kraft = 0U;
        lzms_sort(h->key, m);
        /* Two-queue Huffman: the sorted leaves and the internal nodes, which
         * are created in non-decreasing weight order. */
        while (e < m - 1U) {
            uint32_t sum = 0U;
            unsigned k;
            for (k = 0U; k < 2U; ++k) {
                if (leaf < m && (b == e || (h->key[leaf] >> 10U) <= h->node_freq[b])) {
                    sum += h->key[leaf] >> 10U;
                    h->leaf_parent[leaf] = (uint16_t)e;
                    ++leaf;
                } else {
                    sum += h->node_freq[b];
                    h->node_parent[b] = (uint16_t)e;
                    ++b;
                }
            }
            h->node_freq[e++] = sum;
        }
        h->depth[m - 2U] = 0U;
        for (e = m - 2U; e-- > 0U;) h->depth[e] = (uint16_t)(h->depth[h->node_parent[e]] + 1U);
        for (i = 0U; i < m; ++i) {
            unsigned d = (unsigned)h->depth[h->leaf_parent[i]] + 1U;
            if (d > max_len) d = max_len;
            h->len[i] = (uint8_t)d;
            kraft += full >> d;
        }
        /* Cutting depths at max_len over-subscribes the code: lengthen the
         * rarest symbols that still can grow until it fits ... */
        while (kraft > full) {
            for (i = 0U; i < m && kraft > full; ++i) {
                if (h->len[i] < max_len) {
                    kraft -= full >> (h->len[i] + 1U);
                    ++h->len[i];
                }
            }
        }
        /* ... then hand any space left over to the most frequent symbols.
         * A longest code can always be shortened by one, so this ends with a
         * complete code. */
        while (kraft < full) {
            for (i = m; i-- > 0U && kraft < full;) {
                if (h->len[i] > 1U && kraft + (full >> h->len[i]) <= full) {
                    kraft += full >> h->len[i];
                    --h->len[i];
                }
            }
        }
        for (i = 0U; i < m; ++i) lens[h->key[i] & 1023U] = h->len[i];
    }
    we_canonical(lens, n, codes);
}

/* ---------------------------------------------------------------------- */
/* Bit output                                                              */

static void we_bits_init(we_bits *b, uint8_t *out, size_t cap)
{
    b->out = out;
    b->cap = cap;
    b->pos = 0U;
    b->acc = 0U;
    b->count = 0U;
    b->overflow = false;
}

/* Append the low n bits of v (n <= 32, v < 2^n). */
static void we_put(we_bits *b, unsigned n, uint32_t v)
{
    if (n == 0U) return;
    b->acc = (b->acc << n) | v;
    b->count += n;
    while (b->count >= 16U) {
        uint32_t word = (uint32_t)(b->acc >> (b->count - 16U)) & 0xFFFFU;
        b->count -= 16U;
        if (b->cap - b->pos < 2U) {
            b->overflow = true;
            continue;
        }
        b->out[b->pos] = (uint8_t)word;
        b->out[b->pos + 1U] = (uint8_t)(word >> 8U);
        b->pos += 2U;
    }
}

static void we_bits_flush(we_bits *b)
{
    if (b->count != 0U) we_put(b, 16U - b->count, 0U);
}

/* ---------------------------------------------------------------------- */
/* Match finder                                                            */

static uint32_t we_hash(const uint8_t *p)
{
    return ((((uint32_t)p[0] | ((uint32_t)p[1] << 8U) | ((uint32_t)p[2] << 16U)) * 0x9E3779B1U) >> (32U - WE_HASH_BITS));
}

static uint32_t we_match_len(const uint8_t *a, const uint8_t *b, uint32_t max)
{
    uint32_t n = 0U;
    while (n + 4U <= max && a[n] == b[n] && a[n + 1U] == b[n + 1U] && a[n + 2U] == b[n + 2U] && a[n + 3U] == b[n + 3U]) n += 4U;
    while (n < max && a[n] == b[n]) ++n;
    return n;
}

static void we_finder_reset(xx_wim_encoder *e)
{
    xx_rt_memset(e->head, 0, WE_HASH_SIZE * sizeof(uint16_t));
}

static void we_insert(xx_wim_encoder *e, uint32_t pos)
{
    if (e->size - pos >= 3U) {
        uint32_t h = we_hash(e->data + pos);
        e->prev[pos] = e->head[h];
        e->head[h] = (uint16_t)(pos + 1U);
    }
}

/* Matches of three bytes and more at pos, each longer and farther than the
 * one before; then pos joins the hash chains.  Returns how many were found
 * (at most WE_CANDS; the shortest are dropped when there are more). */
static unsigned we_find(xx_wim_encoder *e, uint32_t pos, we_match *out)
{
    const uint8_t *data = e->data;
    uint32_t max = e->size - pos, best = 2U, h, cur;
    unsigned depth = e->depth, count = 0U;
    if (max < 3U) return 0U;
    if (max > e->max_len) max = e->max_len;
    h = we_hash(data + pos);
    cur = e->head[h];
    e->prev[pos] = (uint16_t)cur;
    e->head[h] = (uint16_t)(pos + 1U);
    while (cur != 0U && depth-- != 0U) {
        uint32_t at = cur - 1U, off = pos - at;
        if (off > e->max_off) break;
        if (data[at + best] == data[pos + best]) {
            uint32_t len = we_match_len(data + at, data + pos, max);
            if (len > best) {
                best = len;
                if (count == WE_CANDS) {
                    unsigned k;
                    for (k = 1U; k < WE_CANDS; ++k) out[k - 1U] = out[k];
                    --count;
                }
                out[count].len = (uint16_t)len;
                out[count].off = (uint16_t)off;
                ++count;
                if (len == max || len >= e->nice) break;
            }
        }
        cur = e->prev[at];
    }
    return count;
}

/* ---------------------------------------------------------------------- */
/* Repeat offsets                                                          */

/* LZX: slot 0..2 when off is one of the three recent offsets, 3 when it has
 * to be coded in full.  Updates the queue the way the decoder does. */
static unsigned lzx_rep_use(uint32_t *r, uint32_t off)
{
    if (off == r[0]) return 0U;
    if (off == r[1]) {
        r[1] = r[0];
        r[0] = off;
        return 1U;
    }
    if (off == r[2]) {
        r[2] = r[0];
        r[0] = off;
        return 2U;
    }
    r[2] = r[1];
    r[1] = r[0];
    r[0] = off;
    return 3U;
}

/* LZMS: coded repeat index 0..2, or -1 when off has to be coded in full.
 * Right after a match the newest offset cannot be named, so the three
 * indexes then stand for the queue's entries 1..3. */
static int lzms_rep_use(uint32_t *r, unsigned prev, uint32_t off)
{
    unsigned first = prev == 1U ? 1U : 0U, k, j;
    for (k = 0U; k < 3U; ++k) {
        if (r[first + k] == off) {
            for (j = first + k; j > 0U; --j) r[j] = r[j - 1U];
            r[0] = off;
            return (int)k;
        }
    }
    r[3] = r[2];
    r[2] = r[1];
    r[1] = r[0];
    r[0] = off;
    return -1;
}

/* ---------------------------------------------------------------------- */
/* Greedy / lazy parser                                                    */

/* The match to code at pos: the longest one found, unless a repeat offset
 * gives nearly the same length for far fewer bits.  len 0 means "literal".
 * reps points at the nreps offsets that can be named at this position. */
static void we_best(xx_wim_encoder *e, uint32_t pos, const uint32_t *reps, unsigned nreps, uint32_t *len_out, uint32_t *off_out)
{
    we_match found[WE_CANDS];
    unsigned n = we_find(e, pos, found), k;
    uint32_t len = 0U, off = 0U, rep_len = 0U, rep_off = 0U, max = e->size - pos;
    if (max > e->max_len) max = e->max_len;
    if (n != 0U) {
        len = found[n - 1U].len;
        off = found[n - 1U].off;
        if (len == 3U && off > e->far3) len = 0U;
    }
    if (max >= 2U) {
        for (k = 0U; k < nreps; ++k) {
            uint32_t r = reps[k], l;
            if (r == 0U || r > pos || r > e->max_off) continue;
            if (e->data[pos] != e->data[pos - r] || e->data[pos + 1U] != e->data[pos + 1U - r]) continue;
            l = we_match_len(e->data + pos - r, e->data + pos, max);
            if (l > rep_len) {
                rep_len = l;
                rep_off = r;
            }
        }
    }
    if (rep_len >= 2U && rep_len + 2U >= len && !(rep_len == 2U && len >= 4U)) {
        len = rep_len;
        off = rep_off;
    }
    *len_out = len;
    *off_out = off;
}

static void we_parse_lazy(xx_wim_encoder *e)
{
    uint32_t reps[4] = {1U, 1U, 1U, 1U};
    unsigned prev = 0U, nreps = 0U;
    uint32_t pos = 0U, len = 0U, off = 0U, size = e->size;
    size_t nt = 0U;
    bool have = false;
    if (e->method == XX_WIM_CODEC_LZX) {
        nreps = 3U;
    } else if (e->method == XX_WIM_CODEC_LZMS) {
        nreps = 3U;
        reps[1] = 2U;
        reps[2] = 3U;
        reps[3] = 4U;
    }
    we_finder_reset(e);
    while (pos < size) {
        uint32_t from, k;
        const uint32_t *named = (e->method == XX_WIM_CODEC_LZMS && prev == 1U) ? reps + 1 : reps;
        if (!have) we_best(e, pos, named, nreps, &len, &off);
        have = false;
        if (len == 0U) {
            e->tokens[nt].len = 1U;
            e->tokens[nt].off = 0U;
            ++nt;
            ++pos;
            prev = 0U;
            continue;
        }
        from = pos + 1U;
        if (e->lazy && len < e->nice && pos + 1U < size) {
            /* Would starting one byte later give a longer match? */
            uint32_t len2, off2;
            we_best(e, pos + 1U, reps, nreps, &len2, &off2);
            if (len2 > len) {
                e->tokens[nt].len = 1U;
                e->tokens[nt].off = 0U;
                ++nt;
                ++pos;
                len = len2;
                off = off2;
                have = true;
                prev = 0U;
                continue;
            }
            from = pos + 2U;
        }
        e->tokens[nt].len = (uint16_t)len;
        e->tokens[nt].off = (uint16_t)off;
        ++nt;
        for (k = from; k < pos + len; ++k) we_insert(e, k);
        if (e->method == XX_WIM_CODEC_LZX) (void)lzx_rep_use(reps, off);
        else if (e->method == XX_WIM_CODEC_LZMS) (void)lzms_rep_use(reps, prev, off);
        pos += len;
        prev = 1U;
    }
    e->tok = e->tokens;
    e->ntok = nt;
}

/* The parse that everything starts from.  When shortest-path passes follow,
 * it only has to supply believable symbol statistics, so it runs with a short
 * hash chain. */
static void we_first_parse(xx_wim_encoder *e)
{
    e->depth = e->passes != 0U && e->depth_final > 4U ? 4U : e->depth_final;
    we_parse_lazy(e);
    e->depth = e->depth_final;
}

/* ---------------------------------------------------------------------- */
/* Shortest-path parser: shared parts                                      */

/* Find the matches of every position once; the pricing passes reuse them.
 * Positions covered by a match of "nice" length are only indexed. */
static void we_cache_matches(xx_wim_encoder *e)
{
    uint32_t pos, skip = 0U;
    we_finder_reset(e);
    for (pos = 0U; pos < e->size; ++pos) {
        unsigned n = 0U;
        if (pos >= skip) {
            we_match *c = e->cands + (size_t)pos * WE_CANDS;
            n = we_find(e, pos, c);
            if (n != 0U && c[n - 1U].len >= e->nice) skip = pos + c[n - 1U].len;
        } else {
            we_insert(e, pos);
        }
        e->cand_count[pos] = (uint8_t)n;
    }
}

/* Turn the chosen path into items, last one first, at the end of tokens[]. */
static void we_trace_path(xx_wim_encoder *e)
{
    size_t k = WE_CHUNK;
    uint32_t pos = e->size;
    while (pos != 0U) {
        we_match t = e->path[pos];
        e->tokens[--k] = t;
        pos -= t.len;
    }
    e->tok = e->tokens + k;
    e->ntok = WE_CHUNK - k;
}

/* ---------------------------------------------------------------------- */
/* XPRESS                                                                  */

static void xpress_tally(xx_wim_encoder *e)
{
    size_t i;
    uint32_t pos = 0U;
    xx_rt_memset(e->freq_main, 0, sizeof(e->freq_main));
    for (i = 0U; i < e->ntok; ++i) {
        we_match t = e->tok[i];
        if (t.off == 0U) {
            ++e->freq_main[e->data[pos]];
        } else {
            uint32_t l3 = (uint32_t)t.len - 3U;
            ++e->freq_main[256U + ((uint32_t)e->off_slot[t.off] << 4U) + (l3 < 15U ? l3 : 15U)];
        }
        pos += t.len;
    }
    /* [MS-XCA] ends a block with symbol 256 ("end of data").  The decoder
     * above stops at the output size and never reads it, but 7-Zip reports
     * a data error for a chunk that does not end with it (checked with 7-Zip
     * 24.09), so it is always counted here and written by xpress_emit(). */
    ++e->freq_main[256];
    we_make_code(&e->huff, e->freq_main, 512U, 15U, e->len_main, e->code_main);
}

static void xpress_optimal(xx_wim_encoder *e)
{
    const uint8_t *data = e->data;
    uint32_t *cost = e->cost;
    we_match *path = e->path;
    uint32_t n = e->size, i;
    unsigned s;
    for (s = 0U; s < 512U; ++s) e->cost_main[s] = e->len_main[s] != 0U ? e->len_main[s] : (uint8_t)12U;
    cost[0] = 0U;
    for (i = 1U; i <= n; ++i) cost[i] = WE_INF;
    for (i = 0U; i < n; ++i) {
        uint32_t c = cost[i], v = c + e->cost_main[data[i]], lo = 3U;
        const we_match *cands = e->cands + (size_t)i * WE_CANDS;
        unsigned cnt = e->cand_count[i], k;
        if (v < cost[i + 1U]) {
            cost[i + 1U] = v;
            path[i + 1U].len = 1U;
            path[i + 1U].off = 0U;
        }
        for (k = 0U; k < cnt; ++k) {
            uint32_t top = cands[k].len, off = cands[k].off, bits = e->off_slot[off];
            const uint8_t *row = e->cost_main + 256U + (bits << 4U);
            uint32_t base = c + bits, l = top >= e->nice ? top : lo;
            for (; l <= top; ++l) {
                uint32_t l3 = l - 3U;
                v = base + row[l3 < 15U ? l3 : 15U] + (l3 >= 15U ? (l3 - 15U < 255U ? 8U : 24U) : 0U);
                if (v < cost[i + l]) {
                    cost[i + l] = v;
                    path[i + l].len = (uint16_t)l;
                    path[i + l].off = (uint16_t)off;
                }
            }
            lo = top + 1U;
        }
    }
    we_trace_path(e);
}

/* The XPRESS stream interleaves three things: 16-bit words of Huffman bits,
 * whole bytes of long match lengths, and nothing else.  The decoder loads a
 * word as soon as fewer than 16 unread bits remain, so a word's place in the
 * output is fixed long before its bits are known.  The writer mirrors the
 * decoder's counter, reserves each word's two bytes at that moment and fills
 * them in when the word is complete. */
typedef struct xpress_out_s {
    uint8_t *out;
    size_t cap;
    size_t cur;
    size_t slot[4];
    unsigned slot_head, slot_count;
    uint32_t acc;
    unsigned count;
    int extra;
    bool overflow;
} xpress_out;

static void xpress_reserve(xpress_out *w)
{
    size_t at = 0U;
    if (w->cap - w->cur < 2U) {
        w->overflow = true; /* the stream is thrown away; keep the queue sane */
    } else {
        at = w->cur;
        w->cur += 2U;
    }
    w->slot[(w->slot_head + w->slot_count) & 3U] = at;
    ++w->slot_count;
}

static void xpress_store(xpress_out *w, uint32_t word)
{
    size_t at = w->slot[w->slot_head];
    w->slot_head = (w->slot_head + 1U) & 3U;
    --w->slot_count;
    w->out[at] = (uint8_t)word;
    w->out[at + 1U] = (uint8_t)(word >> 8U);
}

static void xpress_put(xpress_out *w, unsigned n, uint32_t v)
{
    if (n == 0U) return;
    w->acc = (w->acc << n) | v;
    w->count += n;
    if (w->count >= 16U) {
        w->count -= 16U;
        xpress_store(w, (w->acc >> w->count) & 0xFFFFU);
        w->acc &= ((uint32_t)1U << w->count) - 1U;
    }
    w->extra -= (int)n;
    if (w->extra < 0) {
        xpress_reserve(w);
        w->extra += 16;
    }
}

static void xpress_byte(xpress_out *w, uint32_t v)
{
    if (w->cur >= w->cap) {
        w->overflow = true;
        return;
    }
    w->out[w->cur++] = (uint8_t)v;
}

static size_t xpress_emit(xx_wim_encoder *e, uint8_t *out, size_t cap)
{
    xpress_out w;
    size_t i;
    uint32_t pos = 0U;
    if (cap < 260U) return 0U;
    for (i = 0U; i < 256U; ++i) out[i] = (uint8_t)(e->len_main[2U * i] | (e->len_main[2U * i + 1U] << 4U));
    w.out = out;
    w.cap = cap;
    w.cur = 256U;
    w.slot_head = 0U;
    w.slot_count = 0U;
    w.acc = 0U;
    w.count = 0U;
    w.extra = 16;
    w.overflow = false;
    xpress_reserve(&w);
    xpress_reserve(&w);
    for (i = 0U; i < e->ntok && !w.overflow; ++i) {
        we_match t = e->tok[i];
        if (t.off == 0U) {
            unsigned sym = e->data[pos];
            xpress_put(&w, e->len_main[sym], e->code_main[sym]);
        } else {
            uint32_t l3 = (uint32_t)t.len - 3U, bits = e->off_slot[t.off];
            unsigned sym = 256U + (bits << 4U) + (l3 < 15U ? l3 : 15U);
            xpress_put(&w, e->len_main[sym], e->code_main[sym]);
            if (l3 >= 15U) {
                if (l3 - 15U < 255U) {
                    xpress_byte(&w, l3 - 15U);
                } else {
                    xpress_byte(&w, 255U);
                    xpress_byte(&w, l3 & 0xFFU);
                    xpress_byte(&w, l3 >> 8U);
                }
            }
            xpress_put(&w, bits, (uint32_t)t.off - ((uint32_t)1U << bits));
        }
        pos += t.len;
    }
    xpress_put(&w, e->len_main[256], e->code_main[256]); /* end of data */
    if (w.count != 0U) xpress_store(&w, (w.acc << (16U - w.count)) & 0xFFFFU);
    while (w.slot_count != 0U) xpress_store(&w, 0U);
    return w.overflow ? 0U : w.cur;
}

static size_t xpress_encode(xx_wim_encoder *e, uint8_t *out, size_t cap)
{
    unsigned pass;
    we_first_parse(e);
    xpress_tally(e);
    for (pass = 0U; pass < e->passes; ++pass) {
        if (pass == 0U) we_cache_matches(e);
        xpress_optimal(e);
        xpress_tally(e);
    }
    return xpress_emit(e, out, cap);
}

/* ---------------------------------------------------------------------- */
/* LZX                                                                     */

/* The decoder turns absolute call targets back into relative ones after
 * decoding; this is the forward half, applied to the encoder's copy. */
static void lzx_do_e8(uint8_t *data, size_t size)
{
    size_t i = 0U;
    if (size <= 10U) return;
    while (i < size - 10U) {
        int32_t rel, pos;
        if (data[i] != 0xE8U) {
            ++i;
            continue;
        }
        rel = (int32_t)we_le32(data + i + 1U);
        pos = (int32_t)i;
        if (rel >= -pos && rel < LZX_E8_SIZE) we_put_le32(data + i + 1U, (uint32_t)(rel < LZX_E8_SIZE - pos ? rel + pos : rel - LZX_E8_SIZE));
        i += 5U;
    }
}

/* Count (emit == NULL) or write the items of one chunk. */
static void lzx_items(xx_wim_encoder *e, we_bits *emit, bool aligned)
{
    uint32_t r[3] = {1U, 1U, 1U};
    uint32_t pos = 0U;
    size_t i;
    for (i = 0U; i < e->ntok; ++i) {
        we_match t = e->tok[i];
        if (t.off == 0U) {
            unsigned sym = e->data[pos];
            if (emit) we_put(emit, e->len_main[sym], e->code_main[sym]);
            else ++e->freq_main[sym];
        } else {
            unsigned slot = lzx_rep_use(r, t.off), header = (unsigned)t.len - 2U, sym, extra = 0U;
            uint32_t value = 0U;
            if (slot == 3U) {
                uint32_t formatted = (uint32_t)t.off + 2U;
                slot = e->off_slot[formatted];
                extra = e->lzx_extra[slot];
                value = formatted - e->lzx_base[slot];
            }
            sym = 256U + (slot << 3U) + (header < 7U ? header : 7U);
            if (emit) {
                we_put(emit, e->len_main[sym], e->code_main[sym]);
                if (header >= 7U) we_put(emit, e->len_len[header - 7U], e->code_len[header - 7U]);
                if (aligned && extra >= 3U) {
                    we_put(emit, extra - 3U, value >> 3U);
                    we_put(emit, e->len_aux[value & 7U], e->code_aux[value & 7U]);
                } else {
                    we_put(emit, extra, value);
                }
            } else {
                ++e->freq_main[sym];
                if (header >= 7U) ++e->freq_len[header - 7U];
                if (extra >= 3U) ++e->freq_aux[value & 7U];
            }
        }
        pos += t.len;
    }
}

static void lzx_tally(xx_wim_encoder *e)
{
    xx_rt_memset(e->freq_main, 0, sizeof(e->freq_main));
    xx_rt_memset(e->freq_len, 0, sizeof(e->freq_len));
    xx_rt_memset(e->freq_aux, 0, sizeof(e->freq_aux));
    lzx_items(e, NULL, false);
    we_make_code(&e->huff, e->freq_main, WE_LZX_MAIN, 16U, e->len_main, e->code_main);
    we_make_code(&e->huff, e->freq_len, LZX_LEN_SYMS, 16U, e->len_len, e->code_len);
}

static void lzx_relax(xx_wim_encoder *e, uint32_t to, uint32_t value, uint32_t len, uint32_t off, const uint32_t *reps)
{
    if (value < e->cost[to]) {
        uint16_t *r = e->path_reps + (size_t)to * 3U;
        e->cost[to] = value;
        e->path[to].len = (uint16_t)len;
        e->path[to].off = (uint16_t)off;
        r[0] = (uint16_t)reps[0];
        r[1] = (uint16_t)reps[1];
        r[2] = (uint16_t)reps[2];
    }
}

static void lzx_optimal(xx_wim_encoder *e)
{
    const uint8_t *data = e->data;
    uint32_t *cost = e->cost;
    uint32_t n = e->size, i, skip = 0U;
    unsigned s;
    for (s = 0U; s < WE_LZX_MAIN; ++s) e->cost_main[s] = e->len_main[s] != 0U ? e->len_main[s] : (uint8_t)13U;
    for (s = 0U; s < LZX_LEN_SYMS; ++s) e->cost_len[s] = e->len_len[s] != 0U ? e->len_len[s] : (uint8_t)10U;
    cost[0] = 0U;
    for (i = 1U; i <= n; ++i) cost[i] = WE_INF;
    e->path_reps[0] = 1U;
    e->path_reps[1] = 1U;
    e->path_reps[2] = 1U;
    for (i = 0U; i < n; ++i) {
        const uint16_t *stored = e->path_reps + (size_t)i * 3U;
        uint32_t r[3], c = cost[i], max = n - i, lo = 3U;
        const we_match *cands = e->cands + (size_t)i * WE_CANDS;
        unsigned cnt = e->cand_count[i], k;
        r[0] = stored[0];
        r[1] = stored[1];
        r[2] = stored[2];
        lzx_relax(e, i + 1U, c + e->cost_main[data[i]], 1U, 0U, r);
        if (i < skip || max < 2U) continue;
        if (max > WE_LZX_MAX_LEN) max = WE_LZX_MAX_LEN;
        for (k = 0U; k < 3U; ++k) {
            uint32_t off = r[k], top, l, nr[3];
            const uint8_t *row;
            if (off > i || (k > 0U && off == r[0]) || (k == 2U && off == r[1])) continue;
            if (data[i] != data[i - off] || data[i + 1U] != data[i + 1U - off]) continue;
            top = we_match_len(data + i - off, data + i, max);
            nr[0] = r[0];
            nr[1] = r[1];
            nr[2] = r[2];
            (void)lzx_rep_use(nr, off);
            row = e->cost_main + 256U + (k << 3U);
            for (l = top >= e->nice ? top : 2U; l <= top; ++l) {
                uint32_t header = l - 2U;
                lzx_relax(e, i + l, c + row[header < 7U ? header : 7U] + (header >= 7U ? e->cost_len[header - 7U] : 0U), l, off, nr);
            }
            if (top >= e->nice && i + top > skip) skip = i + top;
        }
        for (k = 0U; k < cnt; ++k) {
            uint32_t top = cands[k].len, off = cands[k].off, l, nr[3], base;
            unsigned slot;
            const uint8_t *row;
            if (off == r[0] || off == r[1] || off == r[2]) {
                lo = top + 1U;
                continue;
            }
            slot = e->off_slot[off + 2U];
            row = e->cost_main + 256U + (slot << 3U);
            base = c + e->lzx_extra[slot];
            nr[0] = off;
            nr[1] = r[0];
            nr[2] = r[1];
            for (l = top >= e->nice ? top : lo; l <= top; ++l) {
                uint32_t header = l - 2U;
                lzx_relax(e, i + l, base + row[header < 7U ? header : 7U] + (header >= 7U ? e->cost_len[header - 7U] : 0U), l, off, nr);
            }
            if (top >= e->nice && i + top > skip) skip = i + top;
            lo = top + 1U;
        }
    }
    we_trace_path(e);
}

/* Code one run of tree lengths the way lzx_read_lengths() reads it.  A WIM
 * chunk is a single block, so the "previous" lengths are all zero and a
 * length L is sent as (17 - L) mod 17.  Each item packs the pre-tree symbol
 * (5 bits), its extra bits (6 bits) and, for symbol 19, the length symbol
 * that follows (5 bits). */
static unsigned lzx_pre_items(xx_wim_encoder *e, const uint8_t *lens, unsigned first, unsigned last)
{
    unsigned i = first, n = 0U;
    while (i < last) {
        unsigned v = lens[i], run = 1U, z = (17U - v) % 17U;
        while (i + run < last && lens[i + run] == v) ++run;
        if (run >= 4U) {
            while (run >= 4U) {
                unsigned take;
                if (v == 0U) {
                    if (run >= 20U) {
                        take = run > 51U ? 51U : run;
                        e->pre_items[n++] = (uint16_t)(18U | ((take - 20U) << 5U));
                        ++e->freq_aux[18];
                    } else {
                        take = run;
                        e->pre_items[n++] = (uint16_t)(17U | ((take - 4U) << 5U));
                        ++e->freq_aux[17];
                    }
                } else {
                    take = run >= 5U ? 5U : 4U;
                    e->pre_items[n++] = (uint16_t)(19U | ((take - 4U) << 5U) | (z << 11U));
                    ++e->freq_aux[19];
                    ++e->freq_aux[z];
                }
                i += take;
                run -= take;
            }
            continue; /* a rest shorter than four is picked up as single lengths */
        }
        e->pre_items[n++] = (uint16_t)z;
        ++e->freq_aux[z];
        ++i;
    }
    return n;
}

static void lzx_write_lengths(xx_wim_encoder *e, we_bits *b, const uint8_t *lens, unsigned first, unsigned last)
{
    unsigned n, i;
    xx_rt_memset(e->freq_aux, 0, sizeof(e->freq_aux));
    n = lzx_pre_items(e, lens, first, last);
    we_make_code(&e->huff, e->freq_aux, LZX_PRE_SYMS, 15U, e->len_aux, e->code_aux);
    for (i = 0U; i < LZX_PRE_SYMS; ++i) we_put(b, 4U, e->len_aux[i]);
    for (i = 0U; i < n; ++i) {
        unsigned item = e->pre_items[i], sym = item & 31U, extra = (item >> 5U) & 63U;
        we_put(b, e->len_aux[sym], e->code_aux[sym]);
        if (sym == 17U) {
            we_put(b, 4U, extra);
        } else if (sym == 18U) {
            we_put(b, 5U, extra);
        } else if (sym == 19U) {
            unsigned z = item >> 11U;
            we_put(b, 1U, extra);
            we_put(b, e->len_aux[z], e->code_aux[z]);
        }
    }
}

static size_t lzx_encode(xx_wim_encoder *e, uint8_t *out, size_t cap)
{
    we_bits b;
    unsigned pass, i;
    uint32_t plain = 0U, coded = 24U;
    uint8_t aligned_lens[LZX_ALIGNED_SYMS];
    uint16_t aligned_codes[LZX_ALIGNED_SYMS];
    bool aligned;
    we_first_parse(e);
    lzx_tally(e);
    for (pass = 0U; pass < e->passes; ++pass) {
        if (pass == 0U) we_cache_matches(e);
        lzx_optimal(e);
        lzx_tally(e);
    }
    /* An aligned-offset block pays when the low three offset bits are skewed
     * enough to win back its 24 header bits. */
    we_make_code(&e->huff, e->freq_aux, LZX_ALIGNED_SYMS, 7U, aligned_lens, aligned_codes);
    for (i = 0U; i < LZX_ALIGNED_SYMS; ++i) {
        plain += e->freq_aux[i] * 3U;
        coded += e->freq_aux[i] * aligned_lens[i];
    }
    aligned = coded < plain;
    we_bits_init(&b, out, cap);
    we_put(&b, 3U, aligned ? 2U : 1U);
    if (e->size == 32768U) {
        we_put(&b, 1U, 1U);
    } else {
        we_put(&b, 1U, 0U);
        we_put(&b, 16U, e->size);
    }
    if (aligned)
        for (i = 0U; i < LZX_ALIGNED_SYMS; ++i) we_put(&b, 3U, aligned_lens[i]);
    lzx_write_lengths(e, &b, e->len_main, 0U, 256U);
    lzx_write_lengths(e, &b, e->len_main, 256U, WE_LZX_MAIN);
    lzx_write_lengths(e, &b, e->len_len, 0U, LZX_LEN_SYMS);
    /* The tree writer used the auxiliary tables; put the aligned code back. */
    for (i = 0U; i < LZX_ALIGNED_SYMS; ++i) {
        e->len_aux[i] = aligned_lens[i];
        e->code_aux[i] = aligned_codes[i];
    }
    lzx_items(e, &b, aligned);
    we_bits_flush(&b);
    return b.overflow ? 0U : b.pos;
}

/* ---------------------------------------------------------------------- */
/* LZMS                                                                    */

/* Forward half of lzms_undo_x86(): the same scan over the same opcode
 * bytes (translation never touches a byte the scan looks at), turning a
 * relative displacement into an absolute one wherever the decoder will
 * turn it back. */
static void lzms_do_x86(int32_t *last_use, uint8_t *data, size_t size)
{
    int32_t last_x86 = -LZMS_X86_REACH - 1;
    int32_t i = 0, limit;
    size_t k;
    if (size <= 17U || size > 0x7FFFFFF0U) return;
    for (k = 0U; k < 65536U; ++k) last_use[k] = -LZMS_X86_WINDOW - 1;
    limit = (int32_t)size - 16;
    for (;;) {
        int32_t reach = LZMS_X86_REACH;
        unsigned span;
        uint8_t op;
        uint32_t value, target;
        do {
            ++i;
        } while (i < limit && data[i] != 0x48U && data[i] != 0x4CU && data[i] != 0xE8U && data[i] != 0xE9U && data[i] != 0xF0U && data[i] != 0xFFU);
        if (i >= limit) break;
        op = data[i];
        if (op == 0x48U || op == 0x4CU) {
            if ((data[i + 2] & 7U) != 5U) continue;
            if (data[i + 1] != 0x8DU && (data[i + 1] != 0x8BU || op != 0x48U || (data[i + 2] != 0x05U && data[i + 2] != 0x0DU))) continue;
            span = 3U;
        } else if (op == 0xE8U) {
            span = 1U;
            reach /= 2;
        } else if (op == 0xE9U) {
            i += 4;
            continue;
        } else if (op == 0xF0U) {
            if (data[i + 1] != 0x83U || data[i + 2] != 0x05U) continue;
            span = 3U;
        } else {
            if (data[i + 1] != 0x15U) continue;
            span = 2U;
        }
        value = we_le32(data + i + span);
        target = ((uint32_t)i + value) & 0xFFFFU;
        if (i - last_x86 <= reach) we_put_le32(data + i + span, value + (uint32_t)i);
        i += (int32_t)span + 3;
        if (i - last_use[target] <= LZMS_X86_WINDOW) last_x86 = i;
        last_use[target] = i;
    }
}

static void lzms_enc_build(lzms_enc *z, lzms_code *c, uint16_t *codes)
{
    lzms_make_lengths(&z->st, c);
    we_canonical(c->lens, c->nsyms, codes);
}

static void lzms_enc_code_init(lzms_enc *z, lzms_code *c, uint16_t *codes, unsigned nsyms, unsigned period)
{
    unsigned i;
    c->nsyms = nsyms;
    c->period = period;
    c->remaining = period;
    for (i = 0U; i < nsyms; ++i) c->freq[i] = 1U;
    lzms_enc_build(z, c, codes);
}

/* Write a symbol and adapt the code exactly as lzms_symbol() does. */
static void lzms_enc_symbol(lzms_enc *z, lzms_code *c, uint16_t *codes, unsigned sym)
{
    we_put(&z->bits, c->lens[sym], codes[sym]);
    ++c->freq[sym];
    if (--c->remaining == 0U) {
        unsigned i;
        lzms_enc_build(z, c, codes);
        c->remaining = c->period;
        for (i = 0U; i < c->nsyms; ++i) c->freq[i] = (c->freq[i] >> 1U) + 1U;
    }
}

static void lzms_enc_word(lzms_enc *z, uint32_t word)
{
    if (z->rc_cap - z->rc_pos < 2U) {
        z->overflow = true;
        return;
    }
    z->rc_out[z->rc_pos] = (uint8_t)word;
    z->rc_out[z->rc_pos + 1U] = (uint8_t)(word >> 8U);
    z->rc_pos += 2U;
}

/* Range-code one bit; the mirror image of lzms_bit().  A carry out of the
 * 32-bit low end is added to the words already written. */
static void lzms_enc_bit(lzms_enc *z, lzms_prob *probs, uint32_t *state, uint32_t states, unsigned bit)
{
    lzms_prob *p = &probs[*state];
    uint32_t prob = p->zeros, bound;
    if (prob == 0U) prob = 1U;
    else if (prob >= 64U) prob = 63U;
    if (z->range <= 0xFFFFU) {
        z->range <<= 16U;
        lzms_enc_word(z, z->low >> 16U);
        z->low <<= 16U;
    }
    bound = (z->range >> 6U) * prob;
    if (bit == 0U) {
        z->range = bound;
    } else {
        uint32_t before = z->low;
        z->low += bound;
        z->range -= bound;
        if (z->low < before && !z->overflow) {
            size_t k = z->rc_pos;
            while (k >= 2U) {
                uint32_t word;
                k -= 2U;
                word = (wc_le16(z->rc_out + k) + 1U) & 0xFFFFU;
                z->rc_out[k] = (uint8_t)word;
                z->rc_out[k + 1U] = (uint8_t)(word >> 8U);
                if (word != 0U) break;
            }
        }
    }
    p->zeros = (uint32_t)((int32_t)p->zeros + (int32_t)(p->history >> 63U) - (int32_t)bit);
    p->history = (p->history << 1U) | bit;
    *state = ((*state << 1U) | bit) & (states - 1U);
}

/* 16 * log2(v) for v >= 1, to within a sixteenth of a bit or so. */
static uint32_t we_log2x16(uint32_t v)
{
    static const uint8_t part[16] = {0U, 1U, 3U, 4U, 5U, 6U, 7U, 8U, 9U, 10U, 11U, 12U, 13U, 14U, 15U, 15U};
    unsigned n = 0U;
    uint32_t t = v;
    while (t >= 2U) {
        t >>= 1U;
        ++n;
    }
    return 16U * n + part[(n >= 4U ? v >> (n - 4U) : v << (4U - n)) & 15U];
}

/* Price of an event seen `count` times out of `total`. */
static uint32_t we_price(uint32_t count, uint32_t total)
{
    return we_log2x16(total + 2U) - we_log2x16(count + 1U);
}

/* LZMS codes adapt while the chunk is decoded, so a parse cannot be priced
 * exactly before it exists.  The shortest-path pass prices with the static
 * code the whole previous parse would have deserved: close enough to choose
 * between a literal, a repeat offset and a full match. */
static void lzms_prices(xx_wim_encoder *e, unsigned off_syms)
{
    lzms_state *s = &e->lzms->st;
    uint32_t reps[4] = {1U, 2U, 3U, 4U}, literals = 0U, explicit_count = 0U, rep_count[3] = {0U, 0U, 0U}, matches;
    unsigned prev = 0U, i;
    uint32_t pos = 0U;
    size_t k;
    for (i = 0U; i < 256U; ++i) {
        e->freq_main[i] = 1U;
        e->freq_len[i] = 1U;
    }
    for (i = 0U; i < 64U; ++i) e->freq_slot[i] = 1U;
    for (k = 0U; k < e->ntok; ++k) {
        we_match t = e->tok[k];
        if (t.off == 0U) {
            ++e->freq_main[e->data[pos]];
            ++literals;
            prev = 0U;
        } else {
            int idx = lzms_rep_use(reps, prev, t.off);
            if (idx < 0) {
                ++e->freq_len[e->off_slot[t.off]];
                ++explicit_count;
            } else {
                ++rep_count[idx];
            }
            ++e->freq_slot[e->len_slot[t.len]];
            prev = 1U;
        }
        pos += t.len;
    }
    matches = explicit_count + rep_count[0] + rep_count[1] + rep_count[2];
    we_make_code(&e->huff, e->freq_main, 256U, 15U, e->len_main, e->code_main);
    for (i = 0U; i < 256U; ++i) e->price_lit[i] = (uint16_t)(16U * e->len_main[i]);
    we_make_code(&e->huff, e->freq_len, off_syms, 15U, e->len_len, e->code_len);
    for (i = 0U; i < off_syms; ++i) e->price_off[i] = (uint16_t)(16U * (e->len_len[i] + (unsigned)s->off_extra[i]));
    we_make_code(&e->huff, e->freq_slot, LZMS_LEN_SYMS, 15U, e->len_slot_code, e->code_slot);
    for (i = 0U; i < LZMS_LEN_SYMS; ++i) e->price_len[i] = (uint16_t)(16U * (e->len_slot_code[i] + (unsigned)s->len_extra[i]));
    e->price_literal = we_price(literals, literals + matches);
    e->price_explicit = we_price(matches, literals + matches) + we_price(explicit_count, matches);
    {
        uint32_t named = rep_count[0] + rep_count[1] + rep_count[2];
        uint32_t base = we_price(matches, literals + matches) + we_price(named, matches);
        e->price_rep[0] = base + we_price(rep_count[0], named);
        e->price_rep[1] = base + we_price(rep_count[1] + rep_count[2], named) + we_price(rep_count[1], rep_count[1] + rep_count[2]);
        e->price_rep[2] = base + we_price(rep_count[1] + rep_count[2], named) + we_price(rep_count[2], rep_count[1] + rep_count[2]);
    }
}

static void lzms_relax(xx_wim_encoder *e, uint32_t to, uint32_t value, uint32_t len, uint32_t off, const uint32_t *reps)
{
    if (value < e->cost[to]) {
        uint16_t *r = e->path_reps + (size_t)to * 4U;
        e->cost[to] = value;
        e->path[to].len = (uint16_t)len;
        e->path[to].off = (uint16_t)off;
        r[0] = (uint16_t)reps[0];
        r[1] = (uint16_t)reps[1];
        r[2] = (uint16_t)reps[2];
        r[3] = (uint16_t)reps[3];
    }
}

static void lzms_optimal(xx_wim_encoder *e)
{
    const uint8_t *data = e->data;
    uint32_t *cost = e->cost;
    uint32_t n = e->size, i, skip = 0U;
    cost[0] = 0U;
    for (i = 1U; i <= n; ++i) cost[i] = WE_INF;
    e->path_reps[0] = 1U;
    e->path_reps[1] = 2U;
    e->path_reps[2] = 3U;
    e->path_reps[3] = 4U;
    e->path[0].len = 0U;
    e->path[0].off = 0U;
    for (i = 0U; i < n; ++i) {
        const uint16_t *stored = e->path_reps + (size_t)i * 4U;
        uint32_t r[4], c = cost[i], max = n - i, lo = 3U;
        const we_match *cands = e->cands + (size_t)i * WE_CANDS;
        unsigned cnt = e->cand_count[i], k, prev = e->path[i].off != 0U ? 1U : 0U;
        r[0] = stored[0];
        r[1] = stored[1];
        r[2] = stored[2];
        r[3] = stored[3];
        lzms_relax(e, i + 1U, c + e->price_literal + e->price_lit[data[i]], 1U, 0U, r);
        if (i < skip || max < 2U) continue;
        for (k = 0U; k < 3U; ++k) {
            uint32_t off = r[prev + k], top, l, nr[4], base;
            if (off > i || (k > 0U && off == r[prev]) || (k == 2U && off == r[prev + 1U])) continue;
            if (data[i] != data[i - off] || data[i + 1U] != data[i + 1U - off]) continue;
            top = we_match_len(data + i - off, data + i, max);
            nr[0] = r[0];
            nr[1] = r[1];
            nr[2] = r[2];
            nr[3] = r[3];
            (void)lzms_rep_use(nr, prev, off);
            base = c + e->price_rep[k];
            for (l = top >= e->nice ? top : 2U; l <= top; ++l) lzms_relax(e, i + l, base + e->price_len[e->len_slot[l]], l, off, nr);
            if (top >= e->nice && i + top > skip) skip = i + top;
        }
        for (k = 0U; k < cnt; ++k) {
            uint32_t top = cands[k].len, off = cands[k].off, l, nr[4], base;
            if (off == r[prev] || off == r[prev + 1U] || off == r[prev + 2U]) {
                lo = top + 1U;
                continue;
            }
            nr[0] = off;
            nr[1] = r[0];
            nr[2] = r[1];
            nr[3] = r[2];
            base = c + e->price_explicit + e->price_off[e->off_slot[off]];
            for (l = top >= e->nice ? top : lo; l <= top; ++l) lzms_relax(e, i + l, base + e->price_len[e->len_slot[l]], l, off, nr);
            if (top >= e->nice && i + top > skip) skip = i + top;
            lo = top + 1U;
        }
    }
    we_trace_path(e);
}

static size_t lzms_encode(xx_wim_encoder *e, uint8_t *out, size_t cap)
{
    lzms_enc *z = e->lzms;
    lzms_state *s = &z->st;
    uint32_t reps[4] = {1U, 2U, 3U, 4U};
    uint32_t main_state = 0U, match_state = 0U, lz_state[3] = {0U, 0U, 0U};
    unsigned prev = 0U, off_syms = 0U;
    uint32_t pos = 0U;
    size_t i, words, total;
    unsigned pass;
    if (e->size >= 2U) {
        size_t last = (size_t)e->size - 1U;
        while (off_syms < LZMS_OFF_SYMS && s->off_base[off_syms] <= last) ++off_syms;
    }
    if (off_syms < 2U) off_syms = 2U;
    we_first_parse(e);
    for (pass = 0U; pass < e->passes; ++pass) {
        if (pass == 0U) we_cache_matches(e);
        lzms_prices(e, off_syms);
        lzms_optimal(e);
    }
    lzms_prob_init(s->main_probs, 16U);
    lzms_prob_init(s->match_probs, 32U);
    lzms_prob_init(&s->lz_probs[0][0], 3U * 64U);
    lzms_enc_code_init(z, &s->literal, z->codes[0], LZMS_LIT_SYMS, 1024U);
    lzms_enc_code_init(z, &s->lz_offset, z->codes[1], off_syms, 1024U);
    lzms_enc_code_init(z, &s->length, z->codes[2], LZMS_LEN_SYMS, 512U);
    z->rc_out = out;
    z->rc_cap = cap;
    z->rc_pos = 0U;
    z->low = 0U;
    z->range = 0xFFFFFFFFU;
    z->overflow = false;
    we_bits_init(&z->bits, e->bit_buf, WE_BIT_BUF);
    for (i = 0U; i < e->ntok && !z->overflow && !z->bits.overflow; ++i) {
        we_match t = e->tok[i];
        if (t.off == 0U) {
            lzms_enc_bit(z, s->main_probs, &main_state, 16U, 0U);
            lzms_enc_symbol(z, &s->literal, z->codes[0], e->data[pos]);
            prev = 0U;
        } else {
            int idx = lzms_rep_use(reps, prev, t.off);
            unsigned slot;
            lzms_enc_bit(z, s->main_probs, &main_state, 16U, 1U);
            lzms_enc_bit(z, s->match_probs, &match_state, 32U, 0U);
            if (idx < 0) {
                lzms_enc_bit(z, s->lz_probs[0], &lz_state[0], 64U, 0U);
                slot = e->off_slot[t.off];
                lzms_enc_symbol(z, &s->lz_offset, z->codes[1], slot);
                we_put(&z->bits, s->off_extra[slot], (uint32_t)t.off - s->off_base[slot]);
            } else {
                lzms_enc_bit(z, s->lz_probs[0], &lz_state[0], 64U, 1U);
                if (idx == 0) {
                    lzms_enc_bit(z, s->lz_probs[1], &lz_state[1], 64U, 0U);
                } else {
                    lzms_enc_bit(z, s->lz_probs[1], &lz_state[1], 64U, 1U);
                    lzms_enc_bit(z, s->lz_probs[2], &lz_state[2], 64U, idx == 1 ? 0U : 1U);
                }
            }
            slot = e->len_slot[t.len];
            lzms_enc_symbol(z, &s->length, z->codes[2], slot);
            we_put(&z->bits, s->len_extra[slot], (uint32_t)t.len - s->len_base[slot]);
            prev = 1U;
        }
        pos += t.len;
    }
    /* A decoder may renormalise right after a bit instead of right before
     * the next one (7-Zip does, and reports a data error when that read
     * crosses into the Huffman words), so a renormalisation still owed after
     * the last bit gets its word too.  The decoder then holds 32 bits of the
     * range coder's value; give it all of them.  The Huffman words follow in
     * reverse, because the decoder reads them from the end of the chunk
     * towards the start. */
    if (z->range <= 0xFFFFU) {
        lzms_enc_word(z, z->low >> 16U);
        z->low <<= 16U;
    }
    lzms_enc_word(z, z->low >> 16U);
    lzms_enc_word(z, z->low & 0xFFFFU);
    we_bits_flush(&z->bits);
    /* 7-Zip starts by loading two Huffman words and reports a data error
     * when the second one would come out of the range coder's part. */
    while (z->bits.pos < 4U) we_put(&z->bits, 16U, 0U);
    if (z->overflow || z->bits.overflow) return 0U;
    words = z->bits.pos / 2U;
    total = z->rc_pos + z->bits.pos;
    if (total > cap) return 0U;
    for (i = 0U; i < words; ++i) {
        const uint8_t *from = e->bit_buf + 2U * (words - 1U - i);
        out[z->rc_pos + 2U * i] = from[0];
        out[z->rc_pos + 2U * i + 1U] = from[1];
    }
    return total;
}

/* ---------------------------------------------------------------------- */
/* Encoder object                                                          */

typedef struct we_layout_s {
    size_t self, copy, head, prev, tokens, off_slot, len_slot, cands, cand_count, cost, path, path_reps, lzms, bit_buf, total;
} we_layout;

/* Levels 1..9 parse greedily and 10..39 lazily, with hash chains that grow
 * with the level; from 40 up the shortest-path parser runs one, two (70) or
 * three (90) pricing passes over a match list whose depth starts low again. */
static unsigned we_level_passes(unsigned level)
{
    return level < 40U ? 0U : (level < 70U ? 1U : (level < 90U ? 2U : 3U));
}

static unsigned we_level_depth(unsigned level)
{
    if (level < 40U) return 1U + level * level / 32U;
    return 16U + (level - 40U) * (level - 40U) / 16U;
}

static size_t we_round(size_t n)
{
    return (n + 15U) & ~(size_t)15U;
}

/* Every piece of working memory, so that it can be counted before it is
 * allocated; create() carves them all out of one block. */
static void we_plan(unsigned method, unsigned level, we_layout *l)
{
    size_t at = 0U;
    bool paths;
    if (level == 0U) level = 50U;
    paths = we_level_passes(level) != 0U;
    xx_rt_memset(l, 0, sizeof(*l));
#define WE_PART(field, bytes)       \
    do {                            \
        l->field = at;              \
        at += we_round(bytes);      \
    } while (0)
    WE_PART(self, sizeof(xx_wim_encoder));
    WE_PART(copy, WE_CHUNK + 16U);
    WE_PART(head, WE_HASH_SIZE * sizeof(uint16_t));
    WE_PART(prev, WE_CHUNK * sizeof(uint16_t));
    WE_PART(tokens, WE_CHUNK * sizeof(we_match));
    WE_PART(off_slot, (WE_CHUNK + 2U) * sizeof(uint16_t));
    WE_PART(len_slot, method == XX_WIM_CODEC_LZMS ? WE_CHUNK + 1U : 0U);
    WE_PART(cands, paths ? (size_t)WE_CHUNK * WE_CANDS * sizeof(we_match) : 0U);
    WE_PART(cand_count, paths ? WE_CHUNK : 0U);
    WE_PART(cost, paths ? (WE_CHUNK + 1U) * sizeof(uint32_t) : 0U);
    WE_PART(path, paths ? (WE_CHUNK + 1U) * sizeof(we_match) : 0U);
    WE_PART(path_reps, paths && method != XX_WIM_CODEC_XPRESS ? (WE_CHUNK + 1U) * 4U * sizeof(uint16_t) : 0U);
    WE_PART(lzms, method == XX_WIM_CODEC_LZMS ? sizeof(lzms_enc) : 0U);
    WE_PART(bit_buf, method == XX_WIM_CODEC_LZMS ? WE_BIT_BUF : 0U);
#undef WE_PART
    l->total = at;
}

static bool we_method_ok(unsigned method)
{
    return method == XX_WIM_CODEC_XPRESS || method == XX_WIM_CODEC_LZX || method == XX_WIM_CODEC_LZMS;
}

size_t xx_wim_encoder_memory(unsigned method, unsigned level)
{
    we_layout l;
    if (!we_method_ok(method) || level > 100U) return 0U;
    we_plan(method, level, &l);
    return l.total;
}

size_t xx_wim_codec_memory(unsigned method)
{
    switch (method) {
        case XX_WIM_CODEC_XPRESS: return sizeof(xx_wim_codec) + sizeof(wim_huff);
        case XX_WIM_CODEC_LZX: return sizeof(xx_wim_codec) + sizeof(lzx_state);
        case XX_WIM_CODEC_LZMS: return sizeof(xx_wim_codec) + sizeof(lzms_state);
        default: return 0U;
    }
}

xx_wim_encoder *xx_wim_encoder_create(unsigned method, unsigned level)
{
    we_layout l;
    uint8_t *block;
    xx_wim_encoder *e;
    uint32_t i;
    if (!we_method_ok(method) || level > 100U) return NULL;
    we_plan(method, level, &l);
    block = (uint8_t *)xx_mem_calloc(1U, l.total);
    if (!block) return NULL;
    e = (xx_wim_encoder *)(void *)block;
    if (level == 0U) level = 50U;
    e->method = method;
    e->depth_final = we_level_depth(level);
    e->depth = e->depth_final;
    e->nice = level < 40U ? 8U + 2U * level : 32U + 3U * (level - 40U);
    e->lazy = level >= 10U;
    e->passes = we_level_passes(level);
    e->copy = block + l.copy;
    e->head = (uint16_t *)(void *)(block + l.head);
    e->prev = (uint16_t *)(void *)(block + l.prev);
    e->tokens = (we_match *)(void *)(block + l.tokens);
    e->off_slot = (uint16_t *)(void *)(block + l.off_slot);
    e->len_slot = block + l.len_slot;
    e->cands = (we_match *)(void *)(block + l.cands);
    e->cand_count = block + l.cand_count;
    e->cost = (uint32_t *)(void *)(block + l.cost);
    e->path = (we_match *)(void *)(block + l.path);
    e->path_reps = (uint16_t *)(void *)(block + l.path_reps);
    e->lzms = (lzms_enc *)(void *)(block + l.lzms);
    e->bit_buf = block + l.bit_buf;
    if (method == XX_WIM_CODEC_XPRESS) {
        unsigned bits = 0U;
        e->max_len = WE_CHUNK;
        e->max_off = WE_CHUNK;
        e->far3 = 4096U;
        for (i = 1U; i < WE_CHUNK; ++i) {
            if (i >= ((uint32_t)2U << bits)) ++bits;
            e->off_slot[i] = (uint16_t)bits;
        }
    } else if (method == XX_WIM_CODEC_LZX) {
        uint32_t base = 0U;
        unsigned slot;
        e->max_len = WE_LZX_MAX_LEN;
        e->max_off = WE_LZX_MAX_OFF;
        e->far3 = 2048U;
        if (e->nice > WE_LZX_MAX_LEN) e->nice = WE_LZX_MAX_LEN;
        for (slot = 0U; slot < WE_LZX_SLOTS; ++slot) {
            unsigned extra = slot < 4U ? 0U : (slot - 2U) >> 1U;
            e->lzx_extra[slot] = (uint8_t)extra;
            e->lzx_base[slot] = base;
            for (i = base; i < base + ((uint32_t)1U << extra) && i < WE_CHUNK + 2U; ++i) e->off_slot[i] = (uint16_t)slot;
            base += (uint32_t)1U << extra;
        }
    } else {
        lzms_state *s = &e->lzms->st;
        unsigned slot;
        e->max_len = WE_CHUNK;
        e->max_off = WE_CHUNK;
        e->far3 = 2048U;
        lzms_init_tables(s);
        for (slot = 0U; slot < LZMS_OFF_SYMS && s->off_base[slot] < WE_CHUNK; ++slot) {
            uint32_t end = s->off_base[slot] + ((uint32_t)1U << s->off_extra[slot]);
            for (i = s->off_base[slot]; i < end && i < WE_CHUNK; ++i) e->off_slot[i] = (uint16_t)slot;
        }
        for (slot = 0U; slot < LZMS_LEN_SYMS && s->len_base[slot] <= WE_CHUNK; ++slot) {
            uint32_t end = s->len_base[slot] + ((uint32_t)1U << s->len_extra[slot]);
            for (i = s->len_base[slot]; i < end && i <= WE_CHUNK; ++i) e->len_slot[i] = (uint8_t)slot;
        }
    }
    return e;
}

void xx_wim_encoder_free(xx_wim_encoder *encoder)
{
    if (encoder) xx_mem_free(encoder);
}

size_t xx_wim_encoder_encode(xx_wim_encoder *encoder, const uint8_t *in, size_t in_size, uint8_t *out, size_t out_capacity)
{
    xx_wim_encoder *e = encoder;
    if (!e || !in || !out || in_size == 0U || in_size > WE_CHUNK) return 0U;
    e->size = (uint32_t)in_size;
    if (e->method == XX_WIM_CODEC_XPRESS) {
        e->data = in;
        return xpress_encode(e, out, out_capacity);
    }
    xx_rt_memcpy(e->copy, in, in_size);
    e->data = e->copy;
    if (e->method == XX_WIM_CODEC_LZX) {
        lzx_do_e8(e->copy, in_size);
        return lzx_encode(e, out, out_capacity);
    }
    lzms_do_x86(e->lzms->st.x86_last, e->copy, in_size);
    return lzms_encode(e, out, out_capacity);
}
