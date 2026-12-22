/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * UHARC 0.4: the parts shared by the codecs (output sink, range decoder,
 * frequency contexts), the stream cipher, and the RLE, LZW and LZP decoders.
 * Included by xx_uharc.c only.
 *
 * Every decoder keeps its whole state in one object and advances in steps:
 * uha_*_run(state, sink, until) appends to the sink until at least `until`
 * bytes are out. One step never appends more than UHA_STEP_MAX bytes, and no
 * step may pass sink->limit (the unpacked size of the stream); the caller
 * provides room for min(limit, until + UHA_STEP_MAX) bytes.
 */

#define UHA_STEP_MAX 0x10100U
#define UHA_NONE 0xFFFFFFFFU
/* Zero bytes that may be read after the end of the packed data: the range
 * decoder looks a few bytes ahead; more means a truncated stream. */
#define UHA_INPUT_SLACK 8U
/* Loop passes of one uha_*_run call for the codecs whose steps can be silent (zero-length runs, reset codes):
 * the call then returns so that the caller can poll for cancellation. The input bounds such passes. */
#define UHA_CALL_PASSES 0x100000U
/* Block type values in a row inside one step (ALZ token 0, PPM flag value 0): a packer writes one. */
#define UHA_TYPE_REPEAT_MAX 16U

typedef struct uha_sink {
    uint8_t *buf;
    size_t pos;
    size_t limit;
    const char *error; /* first failure, static text */
} uha_sink;

static bool uha_fail(uha_sink *o, const char *text)
{
    if (!o->error) o->error = text;
    return false;
}

#ifdef UHA_TEST_HOOKS
/* Test seam, never compiled into the library (tools\craft_streams.c defines UHA_TEST_HOOKS): a callback chooses
 * the value a decoding step sees and is told the interval it led to, which turns the decoder into the model of
 * an encoder. uha_test_want names the symbol the next context decode (or 256-way uniform read) shall give. */
static uint32_t (*uha_test_pick)(uint32_t total);
static void (*uha_test_note)(uint32_t lo, uint32_t hi);
static int uha_test_want = -1;     /* for literals */
static int uha_test_want_len = -1; /* for match lengths */
static bool uha_test_shift_runs;
#define UHA_TEST_LENGTH(statement) \
    do { \
        const int uha_test_keep = uha_test_want; \
        uha_test_want = uha_test_want_len; \
        statement; \
        uha_test_want = uha_test_keep; \
    } while (0)
#else
#define UHA_TEST_LENGTH(statement) statement
#endif

/* ------------------------------------------------------ range decoder -- */

typedef struct uha_rc {
    const uint8_t *in;
    size_t size;
    size_t at;
    uint32_t over;
    uint32_t code;
    uint32_t range;
    bool bad; /* sticky: the stream or a model state is not valid */
} uha_rc;

static uint32_t uha_rc_byte(uha_rc *rc)
{
    if (rc->at < rc->size) return rc->in[rc->at++];
    if (++rc->over > UHA_INPUT_SLACK) rc->bad = true;
    return 0U;
}

static void uha_rc_init(uha_rc *rc, const uint8_t *in, size_t size)
{
    int i;
    rc->in = in;
    rc->size = size;
    rc->at = 0U;
    rc->over = 0U;
    rc->code = 0U;
    rc->range = 0xFFFFFFFFU;
    rc->bad = false;
    for (i = 0; i < 5; ++i) rc->code = (rc->code << 8) | uha_rc_byte(rc);
}

/* A value below total; 0 once the decoder is in the failed state, so that
 * callers never index with an out-of-range value. */
static uint32_t uha_freq(uha_rc *rc, uint32_t total)
{
    uint32_t v;
    if (rc->bad) return 0U;
    if (total == 0U || total > 0xFFFFU) {
        rc->bad = true;
        return 0U;
    }
#ifdef UHA_TEST_HOOKS
    if (uha_test_pick) {
        v = uha_test_pick(total);
        if (v >= total) rc->bad = true;
        return rc->bad ? 0U : v;
    }
#endif
    rc->range /= total;
    if (rc->range == 0U) {
        rc->bad = true;
        return 0U;
    }
    v = rc->code / rc->range;
    if (v >= total) {
        rc->bad = true;
        return 0U;
    }
    return v;
}

static void uha_narrow(uha_rc *rc, uint32_t lo, uint32_t hi)
{
    if (rc->bad) return;
    if (lo >= hi) {
        rc->bad = true;
        return;
    }
#ifdef UHA_TEST_HOOKS
    if (uha_test_note) {
        uha_test_note(lo, hi);
        return;
    }
#endif
    rc->code -= lo * rc->range;
    rc->range *= hi - lo;
    if (rc->range == 0U) {
        rc->bad = true;
        return;
    }
    while (rc->range < 0x1000000U) {
        rc->code = (rc->code << 8) | uha_rc_byte(rc);
        rc->range <<= 8;
    }
}

static uint32_t uha_uni(uha_rc *rc, uint32_t n)
{
    uint32_t v = uha_freq(rc, n);
#ifdef UHA_TEST_HOOKS
    if (uha_test_pick && uha_test_want >= 0 && n == 256U && !rc->bad) v = (uint32_t)uha_test_want;
#endif
    uha_narrow(rc, v, v + 1U);
    return v;
}

/* ------------------------------------------------- frequency contexts -- */

/* One context over the 256 symbols. g[] holds the sums of the counts in
 * groups of 16 symbols; it only speeds up the search. */
typedef struct uha_ctx {
    uint16_t f[256];
    uint16_t g[16];
    uint32_t total;
    uint32_t esc;
} uha_ctx;

#define UHA_X_MAX 64U
/* Ordered list of excluded symbols. */
typedef struct uha_xset {
    uint32_t n;
    uint8_t s[UHA_X_MAX];
} uha_xset;

#define UHA_CTX_MAX 0x411U
typedef struct uha_model {
    uha_ctx *c;
    uha_rc *rc;
    uint32_t count;
    uint32_t first_fb; /* contexts from here on are fallbacks */
    uint32_t pseudo;   /* context that never holds counts, or UHA_NONE */
    uint8_t inc[UHA_CTX_MAX];
    uint8_t inc2[UHA_CTX_MAX];
} uha_model;

static void uha_ctx_clear(uha_ctx *c)
{
    xx_mem_zero(c, sizeof(*c));
    c->esc = 1U;
}

static void uha_ctx_fallback(uha_ctx *c)
{
    int i;
    for (i = 0; i < 256; ++i) c->f[i] = 8U;
    for (i = 0; i < 16; ++i) c->g[i] = 128U;
    c->total = 2048U;
    c->esc = 1U;
}

static void uha_model_reset(uha_model *m)
{
    uint32_t i;
    for (i = 0U; i < m->count; ++i) {
        if (i >= m->first_fb) uha_ctx_fallback(&m->c[i]);
        else uha_ctx_clear(&m->c[i]);
    }
}

static bool uha_model_init(uha_model *m, uha_rc *rc, uint32_t count, uint32_t first_fb, uint32_t pseudo)
{
    m->c = (uha_ctx *)xx_mem_alloc((size_t)count * sizeof(uha_ctx));
    if (!m->c) return false;
    m->rc = rc;
    m->count = count;
    m->first_fb = first_fb;
    m->pseudo = pseudo;
    uha_model_reset(m);
    return true;
}

static void uha_rescale(uha_model *m, uint32_t ci)
{
    uha_ctx *c = &m->c[ci];
    if (c->total != 0U) {
        uint32_t total = 0U;
        int gi, i;
        for (gi = 0; gi < 16; ++gi) {
            uint32_t sum = 0U;
            for (i = gi * 16; i < gi * 16 + 16; ++i) {
                c->f[i] = (uint16_t)((c->f[i] + 1U) >> 1);
                sum += c->f[i];
            }
            c->g[gi] = (uint16_t)sum;
            total += sum;
        }
        c->total = total;
    }
    if (ci < m->first_fb) c->esc = (c->esc >> 2) + 1U;
}

static void uha_xbits(const uha_xset *x, uint32_t bits[8])
{
    uint32_t i;
    for (i = 0U; i < 8U; ++i) bits[i] = 0U;
    for (i = 0U; i < x->n; ++i) bits[x->s[i] >> 5] |= 1U << (x->s[i] & 31U);
}

static bool uha_xadd(uha_xset *x, uint32_t s)
{
    if (x->n >= UHA_X_MAX) return false;
    x->s[x->n++] = (uint8_t)s;
    return true;
}

static bool uha_xhas(const uha_xset *x, uint32_t s)
{
    uint32_t i;
    for (i = 0U; i < x->n; ++i)
        if (x->s[i] == s) return true;
    return false;
}

/* total minus the counts of the excluded symbols (list semantics). */
static bool uha_xsub(const uha_ctx *c, const uha_xset *x, uint32_t *total)
{
    uint32_t i;
    for (i = 0U; x && i < x->n; ++i) {
        uint32_t f = c->f[x->s[i]];
        if (f > *total) return false;
        *total -= f;
    }
    return true;
}

/* Layout rule: among the symbols with a count that are not excluded, larger
 * values lie lower. Finds the symbol that owns v. */
static bool uha_find(const uha_ctx *c, const uint32_t *bits, uint32_t v, uint32_t *symbol, uint32_t *low_out, uint32_t *count_out)
{
    uint32_t low = 0U;
    int gi;
    for (gi = 15; gi >= 0; --gi) {
        uint32_t sum = c->g[gi];
        uint32_t ex = bits ? (bits[gi >> 1] >> ((gi & 1) * 16)) & 0xFFFFU : 0U;
        int s;
        if (ex) {
            for (s = 0; s < 16; ++s)
                if (ex & (1U << s)) sum -= c->f[gi * 16 + s];
        }
        if (v >= low + sum) {
            low += sum;
            continue;
        }
        for (s = 15; s >= 0; --s) {
            uint32_t f;
            if (ex & (1U << s)) continue;
            f = c->f[gi * 16 + s];
            if (v < low + f) {
                *symbol = (uint32_t)(gi * 16 + s);
                *low_out = low;
                *count_out = f;
                return true;
            }
            low += f;
        }
        return false;
    }
    return false;
}

static uint32_t uha_cost_of(uha_rc *rc, uint32_t g, uint32_t t)
{
    uint32_t index;
    if (t == 0U) {
        rc->bad = true;
        return 0U;
    }
    index = (g << 14) / t;
    if (index > 16384U) {
        rc->bad = true;
        return 0U;
    }
    return uha_cost[index];
}

#ifdef UHA_TEST_HOOKS
/* The value that selects symbol s among the symbols that pass `usable`; false if s cannot be coded there. */
static bool uha_test_low(const uha_ctx *weights, const uha_ctx *holes, const uint32_t *xb, uint32_t s, uint32_t *v)
{
    uint32_t low = 0U, u;
    for (u = 255U; u > s; --u) {
        if (xb && ((xb[u >> 5] >> (u & 31U)) & 1U)) continue;
        if (holes && holes->f[u] != 0U) continue;
        low += weights->f[u];
    }
    if ((xb && ((xb[s >> 5] >> (s & 31U)) & 1U)) || (holes && holes->f[s] != 0U) || weights->f[s] == 0U) return false;
    *v = low;
    return true;
}
#endif

/* DECODE of the format description. cost may be NULL. */
static uint32_t uha_decode(uha_model *m, uint32_t ci, uint32_t fbi, const uha_xset *x, uint32_t *cost)
{
    uha_rc *rc = m->rc;
    const uha_ctx *c = &m->c[ci];
    const uha_ctx *fb = &m->c[fbi];
    uint32_t bits[8];
    const uint32_t *xb = NULL;
    uint32_t n = c->total, t, v, symbol = 0U, low = 0U, f = 0U, price;
    if (cost) *cost = 0U;
    if (rc->bad) return 0U;
    if (x && x->n) {
        uha_xbits(x, bits);
        xb = bits;
    }
    if (!uha_xsub(c, x, &n)) goto bad;
    if (n == 0U) {
        t = fb->total;
        if (!uha_xsub(fb, x, &t) || t == 0U) goto bad;
        v = uha_freq(rc, t);
#ifdef UHA_TEST_HOOKS
        if (uha_test_pick && uha_test_want >= 0 && !uha_test_low(fb, NULL, xb, (uint32_t)uha_test_want, &v)) goto bad;
#endif
        if (!uha_find(fb, xb, v, &symbol, &low, &f)) goto bad;
        uha_narrow(rc, low, low + f);
        if (cost) *cost = uha_cost_of(rc, f, t);
        return symbol;
    }
    t = n + c->esc;
    v = uha_freq(rc, t);
    if (rc->bad) return 0U;
#ifdef UHA_TEST_HOOKS
    if (uha_test_pick && uha_test_want >= 0 && !uha_test_low(c, NULL, xb, (uint32_t)uha_test_want, &v)) v = n; /* escape */
#endif
    if (v < n) {
        if (!uha_find(c, xb, v, &symbol, &low, &f)) goto bad;
        uha_narrow(rc, low, low + f);
        if (cost) *cost = uha_cost_of(rc, f, t);
        return symbol;
    }
    uha_narrow(rc, n, t);
    price = uha_cost_of(rc, c->esc, t);
    {
        /* escape: the symbols without a count here, weighted by the fallback */
        uint32_t t2 = 0U;
        int s;
        for (s = 0; s < 256; ++s)
            if (c->f[s] == 0U && !(xb && (xb[s >> 5] >> (s & 31)) & 1U)) t2 += fb->f[s];
        if (t2 == 0U) goto bad;
        v = uha_freq(rc, t2);
        if (rc->bad) return 0U;
#ifdef UHA_TEST_HOOKS
        if (uha_test_pick && uha_test_want >= 0 && !uha_test_low(fb, c, xb, (uint32_t)uha_test_want, &v)) goto bad;
#endif
        low = 0U;
        for (s = 255; s >= 0; --s) {
            if (c->f[s] != 0U || (xb && (xb[s >> 5] >> (s & 31)) & 1U)) continue;
            f = fb->f[s];
            if (v < low + f) break;
            low += f;
        }
        if (s < 0) goto bad;
        uha_narrow(rc, low, low + f);
        if (cost) *cost = price + uha_cost_of(rc, f, t2);
        return (uint32_t)s;
    }
bad:
    rc->bad = true;
    return 0U;
}

static void uha_bump(uha_ctx *c, uint32_t s, uint32_t by)
{
    c->f[s] = (uint16_t)(c->f[s] + by);
    c->g[s >> 4] = (uint16_t)(c->g[s >> 4] + by);
    c->total += by;
}

static void uha_update(uha_model *m, uint32_t ci, uint32_t s, uint32_t fbi)
{
    uha_ctx *c = &m->c[ci];
    uint32_t inc = m->inc[ci];
    if (c->f[s] == 0U) {
        uha_ctx *fb = &m->c[fbi];
        if (ci != m->pseudo) c->esc += inc;
        uha_bump(fb, s, m->inc2[ci]);
        if (fb->total >= 0x4000U) uha_rescale(m, fbi);
    }
    if (ci == m->pseudo) return;
    uha_bump(c, s, inc);
    if (c->total + c->esc >= 0x4000U) uha_rescale(m, ci);
}

/* PRICE: what coding s in the context would cost, without decoding. */
static uint32_t uha_price(uha_model *m, uint32_t ci, uint32_t s, uint32_t fbi, const uha_xset *x)
{
    uha_rc *rc = m->rc;
    const uha_ctx *c = &m->c[ci];
    const uha_ctx *from = NULL;
    const uha_ctx *d = c;
    uint32_t di = ci, cost = 0U, t;
    if (rc->bad) return 0U;
    if (c->f[s] == 0U) {
        uint32_t n = c->total;
        if (!uha_xsub(c, x, &n)) goto bad;
        if (n != 0U) {
            from = c;
            cost += uha_cost_of(rc, c->esc, c->esc + n);
        }
        di = fbi;
        d = &m->c[fbi];
    }
    if (di < m->first_fb) {
        t = d->total + d->esc;
        if (!uha_xsub(d, x, &t)) goto bad;
    } else if (from) {
        uint32_t bits[8];
        uint32_t gone = 0U;
        int u;
        for (u = 0; u < 8; ++u) bits[u] = 0U;
        if (x && x->n) uha_xbits(x, bits);
        for (u = 0; u < 256; ++u)
            if (from->f[u] != 0U || ((bits[u >> 5] >> (u & 31)) & 1U)) gone += d->f[u];
        if (gone > d->total) goto bad;
        t = d->total - gone;
    } else {
        t = d->total;
        if (!uha_xsub(d, x, &t)) goto bad;
    }
    if (t == 0U) goto bad;
    cost += uha_cost_of(rc, d->f[s], t);
    return cost;
bad:
    rc->bad = true;
    return 0U;
}

/* -------------------------------------------------------------- cipher -- */

/* 32 rounds over the 256-byte key block: c = the CRC-32 register over the
 * block without the final inversion; the words at 8r and 8r+4 take c and
 * NOT c. */
static bool uha_key_block(const uint8_t *text, size_t size, uint8_t block[256])
{
    size_t i;
    int round;
    if (!text || size == 0U || size > 255U) return false;
    block[0] = (uint8_t)size;
    for (i = 0U; i < 255U; ++i) block[1U + i] = text[i % size];
    for (round = 0; round < 32; ++round) {
        uint32_t c = ~xx_crc32_calc(0U, block, 256U);
        uint32_t d = ~c;
        uint8_t *p = block + 8 * round;
        p[0] ^= (uint8_t)c;
        p[1] ^= (uint8_t)(c >> 8);
        p[2] ^= (uint8_t)(c >> 16);
        p[3] ^= (uint8_t)(c >> 24);
        p[4] ^= (uint8_t)d;
        p[5] ^= (uint8_t)(d >> 8);
        p[6] ^= (uint8_t)(d >> 16);
        p[7] ^= (uint8_t)(d >> 24);
    }
    return true;
}

/* One piece (the data stream or one table stream), in place. */
static void uha_cipher(const uint8_t key[256], uint8_t *data, size_t size)
{
    uint8_t s[256];
    uint32_t i = 0U;
    size_t k;
    xx_mem_copy(s, key, 256U);
    for (k = 0U; k < size; ++k) {
        uint8_t a = s[i], b, t;
        i = (i + 1U) & 255U;
        b = s[i];
        t = (uint8_t)(a + b);
        s[i] = t;
        data[k] ^= t;
        s[(i - 2U) & 255U] = (uint8_t)(s[(i - 2U) & 255U] - b);
    }
    xx_mem_zero(s, sizeof(s));
}

/* ----------------------------------------------------------------- RLE -- */

typedef struct uha_rle {
    const uint8_t *in;
    size_t size;
    size_t at;
    uint32_t esc;
} uha_rle;

static void uha_rle_init(uha_rle *z, const uint8_t *in, size_t size)
{
    z->in = in;
    z->size = size;
    z->at = 0U;
    z->esc = 0xEDU;
}

static void uha_fill(uha_sink *o, uint32_t value, size_t count)
{
    if (count > o->limit - o->pos) count = o->limit - o->pos; /* runs are clipped at the end of the stream */
    xx_mem_set(o->buf + o->pos, (int)value, count);
    o->pos += count;
}

static bool uha_rle_run(uha_rle *z, uha_sink *o, size_t until)
{
    uint32_t passes = 0U;
    while (o->pos < until) {
        uint32_t c, n;
        if (++passes > UHA_CALL_PASSES) return true;
        if (z->at >= z->size) return uha_fail(o, "UHARC RLE data is truncated");
        c = z->in[z->at++];
        if (c != z->esc && c != ((z->esc + 1U) & 255U)) {
            o->buf[o->pos++] = (uint8_t)c;
            continue;
        }
        if (z->at >= z->size) return uha_fail(o, "UHARC RLE data is truncated");
        n = z->in[z->at++];
        if (c == z->esc) {
            uha_fill(o, n, 3U);
        } else if (n <= 1U) {
            uha_fill(o, (z->esc + n) & 255U, 1U);
            z->esc = (z->esc - 0x40U) & 255U;
        } else if (n <= 3U) {
            uha_fill(o, (z->esc + n - 2U) & 255U, 2U);
            z->esc = (z->esc - 0x40U) & 255U;
        } else if (n == 0xFFU) {
            if (z->size - z->at < 3U) return uha_fail(o, "UHARC RLE data is truncated");
            uha_fill(o, z->in[z->at + 2U], (size_t)z->in[z->at] + 256U * (size_t)z->in[z->at + 1U]);
            z->at += 3U;
        } else {
            if (z->at >= z->size) return uha_fail(o, "UHARC RLE data is truncated");
            uha_fill(o, z->in[z->at++], n);
        }
    }
    return true;
}

/* ----------------------------------------------------------------- LZW -- */

#define UHA_LZW_CODES 0x8000U

typedef struct uha_lzw {
    const uint8_t *in;
    size_t size;
    size_t at;
    uint32_t over;
    uint64_t acc;
    uint32_t nbits;
    uint32_t maxbits, maxcode;
    uint32_t width, limit, next, known;
    uint32_t prev, first;
    bool start;   /* the next code opens a table (stream start or after a reset code) */
    bool overlap; /* the first byte of the next string was already sent by a run */
    bool bad;
    uint16_t prefix[UHA_LZW_CODES];
    uint16_t length[UHA_LZW_CODES];
    uint8_t suffix[UHA_LZW_CODES];
    uint8_t head[UHA_LZW_CODES];
} uha_lzw;

static void uha_lzw_init(uha_lzw *z, const uint8_t *in, size_t size, uint32_t maxbits)
{
    z->in = in;
    z->size = size;
    z->at = 0U;
    z->over = 0U;
    z->acc = 0U;
    z->nbits = 0U;
    z->maxbits = maxbits;
    z->maxcode = (1U << maxbits) - 1U;
    z->start = true;
    z->overlap = false;
    z->bad = false;
    z->prev = 0U;
    z->first = 0U;
    z->width = 8U;
    z->limit = 0x200U;
    z->next = 0x102U;
    z->known = 0x102U;
}

/* Bits are taken from each byte starting at its least significant bit. */
static uint32_t uha_lzw_bits(uha_lzw *z, uint32_t count)
{
    uint32_t v;
    while (z->nbits < count) {
        uint32_t b = 0U;
        if (z->at < z->size) b = z->in[z->at++];
        else if (++z->over > UHA_INPUT_SLACK) z->bad = true;
        z->acc |= (uint64_t)b << z->nbits;
        z->nbits += 8U;
    }
    v = (uint32_t)(z->acc & ((1U << count) - 1U));
    z->acc >>= count;
    z->nbits -= count;
    return v;
}

/* Phased-in binary code. */
static uint32_t uha_lzw_code(uha_lzw *z)
{
    uint32_t c = uha_lzw_bits(z, z->width);
    if ((int32_t)c + 1 >= (int32_t)z->limit - (int32_t)z->known) {
        if (uha_lzw_bits(z, 1U)) c = z->limit - 1U - c;
    }
    return c;
}

static bool uha_lzw_run(uha_lzw *z, uha_sink *o, size_t until)
{
    uint32_t passes = 0U;
    while (o->pos < until) {
        uint32_t c, length, skip, at, code;
        if (++passes > UHA_CALL_PASSES) return true;
        if (z->start) {
            z->width = 8U;
            z->limit = 0x200U;
            z->next = 0x102U;
            z->known = 0x102U;
            c = uha_lzw_code(z);
            if (z->bad || c >= 0x100U) return uha_fail(o, "UHARC LZW data is damaged");
            z->known += 1U;
            o->buf[o->pos++] = (uint8_t)c;
            z->prev = c;
            z->first = c;
            z->start = false;
            continue;
        }
        c = uha_lzw_code(z);
        if (z->bad) return uha_fail(o, "UHARC LZW data is truncated");
        if (c == 0x100U) {
            z->start = true;
            continue;
        }
        if (c == 0x101U) {
            uint32_t hi = uha_lzw_bits(z, 8U), lo = uha_lzw_bits(z, 8U), v = uha_lzw_bits(z, 8U);
            if (!z->overlap) {
                uint32_t b = uha_lzw_bits(z, 8U);
                if (z->bad) return uha_fail(o, "UHARC LZW data is truncated");
                o->buf[o->pos++] = (uint8_t)b; /* pos < until <= limit */
                z->overlap = true;
            }
            if (z->bad) return uha_fail(o, "UHARC LZW data is truncated");
            uha_fill(o, v, (size_t)hi * 256U + lo);
            continue;
        }
        if (c > z->next || c >= UHA_LZW_CODES || z->next > z->maxcode) return uha_fail(o, "UHARC LZW data is damaged");
        /* the string of c; for c = next it is string(prev) + first */
        if (c == z->next) {
            z->prefix[c] = (uint16_t)z->prev;
            z->suffix[c] = (uint8_t)z->first;
            z->length[c] = (uint16_t)((z->prev < 0x100U ? 1U : z->length[z->prev]) + 1U);
            z->head[c] = (uint8_t)(z->prev < 0x100U ? z->prev : z->head[z->prev]);
        }
        length = c < 0x100U ? 1U : z->length[c];
        z->first = c < 0x100U ? c : z->head[c];
        skip = z->overlap ? 1U : 0U;
        z->overlap = false;
        if (length - skip > o->limit - o->pos) return uha_fail(o, "UHARC LZW data runs past the unpacked size");
        at = length - skip;
        code = c;
        while (at > 0U) {
            /* written back to front; with skip the first byte of the string is left out */
            if (code < 0x100U) {
                o->buf[o->pos + --at] = (uint8_t)code;
                break;
            }
            o->buf[o->pos + --at] = z->suffix[code];
            code = z->prefix[code];
        }
        o->pos += length - skip;
        if (c != z->next) {
            uint32_t n = z->next;
            z->prefix[n] = (uint16_t)z->prev;
            z->suffix[n] = (uint8_t)z->first;
            z->length[n] = (uint16_t)((z->prev < 0x100U ? 1U : z->length[z->prev]) + 1U);
            z->head[n] = (uint8_t)(z->prev < 0x100U ? z->prev : z->head[z->prev]);
        }
        z->next += 1U;
        z->prev = c;
        if (z->next == z->limit && z->width + 1U < z->maxbits) {
            z->limit *= 2U;
            z->width += 1U;
        }
        if (z->known <= z->maxcode) z->known += 1U;
    }
    return true;
}

/* ----------------------------------------------------------------- LZP -- */

#define UHA_LZP_CONTEXTS 0x14AU
#define UHA_LZP_HASH 0x40000U

typedef struct uha_lzp {
    uha_rc rc;
    uha_model m;
    uint8_t *win;
    uint32_t mask, pos;
    uint32_t ctx;
    uint32_t *hp_pos; /* UHA_LZP_HASH entries; UHA_NONE = empty */
    uint32_t *hp_ctx;
    uint8_t *last_len; /* table A */
    uint32_t *by2;     /* table B, 0x10000 entries */
    uint32_t lastdist, cont, excl, state;
    uint16_t fa[50], fb[50];
    const uint32_t *bounds; /* cumulative file ends, or NULL for a stream without files */
    size_t nfiles, bj, min;
} uha_lzp;

static const uint8_t uha_lzp_next[8][2] = {{6, 0}, {6, 0}, {6, 1}, {6, 2}, {6, 3}, {6, 3}, {7, 4}, {7, 5}};

static void uha_lzp_flags(uha_lzp *z)
{
    static const uint8_t a0[8] = {11, 12, 13, 14, 14, 14, 14, 14};
    static const uint8_t a1[8] = {6, 7, 8, 9, 9, 9, 9, 9};
    int i;
    for (i = 0; i < 24; ++i) {
        z->fa[i] = a0[i % 8];
        z->fa[24 + i] = a1[i % 8];
    }
    z->fa[48] = 49U;
    z->fa[49] = 79U;
    for (i = 0; i < 50; ++i) z->fb[i] = 99U;
}

static void uha_lzp_free(uha_lzp *z)
{
    if (!z) return;
    xx_mem_free(z->m.c);
    xx_mem_free(z->win);
    xx_mem_free(z->hp_pos);
    xx_mem_free(z->hp_ctx);
    xx_mem_free(z->last_len);
    xx_mem_free(z->by2);
    xx_mem_free(z);
}

static uint64_t uha_lzp_memory(uint32_t wbits)
{
    return ((uint64_t)1 << wbits) + (uint64_t)UHA_LZP_HASH * 9U + 0x10000U * 4U + (uint64_t)UHA_LZP_CONTEXTS * sizeof(uha_ctx) + sizeof(uha_lzp);
}

static uha_lzp *uha_lzp_create(const uint8_t *in, size_t size, uint32_t wbits, const uint32_t *bounds, size_t nfiles)
{
    uha_lzp *z = (uha_lzp *)xx_mem_calloc(1U, sizeof(*z));
    uint32_t i;
    if (!z) return NULL;
    uha_rc_init(&z->rc, in, size);
    z->win = (uint8_t *)xx_mem_calloc((size_t)1 << wbits, 1U);
    z->hp_pos = (uint32_t *)xx_mem_alloc(UHA_LZP_HASH * sizeof(uint32_t));
    z->hp_ctx = (uint32_t *)xx_mem_calloc(UHA_LZP_HASH, sizeof(uint32_t));
    z->last_len = (uint8_t *)xx_mem_calloc(UHA_LZP_HASH, 1U);
    z->by2 = (uint32_t *)xx_mem_alloc(0x10000U * sizeof(uint32_t));
    if (!z->win || !z->hp_pos || !z->hp_ctx || !z->last_len || !z->by2 || !uha_model_init(&z->m, &z->rc, UHA_LZP_CONTEXTS, 0x148U, UHA_NONE)) {
        uha_lzp_free(z);
        return NULL;
    }
    xx_mem_set(z->hp_pos, 0xFF, UHA_LZP_HASH * sizeof(uint32_t));
    xx_mem_set(z->by2, 0xFF, 0x10000U * sizeof(uint32_t));
    for (i = 0U; i < UHA_LZP_CONTEXTS; ++i) {
        z->m.inc[i] = 0x20U;
        z->m.inc2[i] = 0x10U;
    }
    z->mask = ((uint32_t)1 << wbits) - 1U;
    z->lastdist = UHA_NONE;
    z->excl = UHA_NONE;
    z->bounds = bounds;
    z->nfiles = bounds ? nfiles : 0U;
    z->min = 0x10000U;
    uha_lzp_flags(z);
    return z;
}

static void uha_lzp_flag_update(uha_lzp *z, uint32_t model, bool match)
{
    uint32_t a = z->fa[model] + (match ? 0x40U : 0U);
    uint32_t b = z->fb[model] + 0x40U;
    if (b >= 0x4000U) {
        uint32_t a2 = (a + 1U) >> 1;
        b = a2 + ((b - a + 1U) >> 1);
        a = a2;
    }
    z->fa[model] = (uint16_t)a;
    z->fb[model] = (uint16_t)b;
}

static bool uha_is_letter(uint32_t symbol)
{
    uint32_t b = symbol ^ 0xFFU;
    return (b >= 0x41U && b <= 0x5AU) || (b >= 0x61U && b <= 0x7AU);
}

static void uha_lzp_put(uha_lzp *z, uha_sink *o, uint32_t symbol)
{
    z->win[z->pos] = (uint8_t)symbol;
    z->pos = (z->pos + 1U) & z->mask;
    z->ctx = (z->ctx << 8) | symbol;
    o->buf[o->pos++] = (uint8_t)(symbol ^ 0xFFU);
}

static bool uha_lzp_run(uha_lzp *z, uha_sink *o, size_t until)
{
    const uint32_t mask = z->mask;
    uint8_t *win = z->win;
    while (o->pos < until) {
        uint32_t ctx = z->ctx, pos = z->pos;
        uint32_t h = ((ctx >> 13) ^ ctx) & (UHA_LZP_HASH - 1U);
        uint32_t cand = UHA_NONE, kind = 0U, mp = UHA_NONE;
        bool matched = false;
        if (z->cont > 0U) {
            cand = (pos - z->lastdist) & mask;
            kind = 0x30U + (z->cont > 2U ? 1U : 0U);
        } else if (z->hp_pos[h] != UHA_NONE && z->hp_ctx[h] == ctx) {
            cand = z->hp_pos[h];
            kind = 1U;
        } else {
            uint32_t c2 = (pos - z->lastdist) & mask;
            bool ok = false;
            if (((c2 - pos) & mask) >= 0x104U) {
                uint32_t x = ((uint32_t)win[(c2 - 4U) & mask] << 24) | ((uint32_t)win[(c2 - 3U) & mask] << 16) | ((uint32_t)win[(c2 - 2U) & mask] << 8) |
                             win[(c2 - 1U) & mask];
                uint32_t d = x ^ ctx;
                if ((d & 0xFFFFU) == 0U || (d & 0xFFFF00FFU) == 0U || (d & 0xFFFFFF00U) == 0U) {
                    cand = c2;
                    kind = 9U;
                    ok = true;
                }
            }
            if (!ok && z->by2[ctx & 0xFFFFU] != UHA_NONE) {
                cand = z->by2[ctx & 0xFFFFU];
                kind = 0x11U;
            }
        }
        z->by2[ctx & 0xFFFFU] = pos;
        z->hp_pos[h] = pos;
        z->hp_ctx[h] = ctx;
        if (cand != UHA_NONE && ((cand - pos) & mask) >= 0x100U) {
            if (z->cont == 0U) kind = kind + z->state + (z->last_len[h] != 0U ? 0U : 0x18U) - 1U;
            if (kind >= 50U) return uha_fail(o, "UHARC LZP data is damaged");
            if (z->excl != UHA_NONE && win[z->excl] == win[cand]) {
                /* the flag is known to be "no match" */
                uha_lzp_flag_update(z, kind, false);
                z->state = uha_lzp_next[z->state][1];
            } else {
                uint32_t a = z->fa[kind], b = z->fb[kind];
                uint32_t v = uha_freq(&z->rc, b);
                mp = cand;
                if (v < a) {
                    uha_narrow(&z->rc, 0U, a);
                    uha_lzp_flag_update(z, kind, true);
                    z->state = uha_lzp_next[z->state][0];
                    matched = true;
                } else {
                    uha_narrow(&z->rc, a, b);
                    uha_lzp_flag_update(z, kind, false);
                    z->state = uha_lzp_next[z->state][1];
                    z->last_len[h] = 0U;
                }
            }
        }
        if (z->rc.bad) return uha_fail(o, "UHARC LZP data is damaged");
        if (matched) {
            uint32_t lc, length, n, src;
            if (z->cont > 0U) lc = 0x146U + (z->cont > 2U ? 1U : 0U);
            else {
                uint32_t a = z->last_len[h];
                lc = a < 2U ? 0x13EU : a <= 5U ? 0x13DU + a : a <= 7U ? 0x143U : a <= 11U ? 0x144U : 0x145U;
            }
            z->excl = UHA_NONE;
            UHA_TEST_LENGTH(length = uha_decode(&z->m, lc, 0x149U, NULL, NULL));
            if (z->rc.bad) return uha_fail(o, "UHARC LZP data is damaged");
            uha_update(&z->m, lc, length, 0x149U);
            z->last_len[h] = (uint8_t)length;
            z->lastdist = (pos - cand) & mask;
            if (length == 0xFFU) z->cont += 1U;
            else {
                z->excl = (cand + length) & mask;
                z->cont = 0U;
            }
            n = length ? length : 256U;
            if (n > o->limit - o->pos) return uha_fail(o, "UHARC LZP data runs past the unpacked size");
            src = cand;
            while (n--) {
                uha_lzp_put(z, o, win[src]);
                src = (src + 1U) & mask;
            }
        } else {
            uint32_t lo = ctx & 0xFFU, hi = (ctx >> 8) & 0xFFU, c16 = ctx & 0xFFFFU, cx, s;
            uha_xset x;
            z->cont = 0U;
            if (c16 == 0xFFFFU) cx = 0x13AU;
            else if (c16 == 0xD1DFU) cx = 0x13BU;
            else if (c16 == 0xD3DFU) cx = 0x13CU;
            else if (lo == 0xDFU) cx = uha_is_letter(hi) ? 0xDFU : 0x13DU;
            else if (uha_is_letter(lo) && !uha_is_letter(hi)) cx = lo + 0x7BU;
            else cx = lo;
            x.n = 0U;
            if (z->excl != UHA_NONE) {
                x.n = 1U;
                x.s[0] = win[z->excl];
            }
            s = uha_decode(&z->m, cx, 0x148U, &x, NULL);
            if (z->rc.bad) return uha_fail(o, "UHARC LZP data is damaged");
            uha_update(&z->m, cx, s, 0x148U);
            z->excl = UHA_NONE;
            if (mp != UHA_NONE && win[mp] == s) z->excl = (mp + 1U) & mask;
            uha_lzp_put(z, o, s);
        }
        if (z->nfiles) {
            bool first = true;
            while (z->bj < z->nfiles && o->pos > z->bounds[z->bj]) {
                if (first && z->bounds[z->bj] > z->min) {
                    uha_model_reset(&z->m);
                    uha_lzp_flags(z);
                    z->min = o->pos + 0x10000U;
                }
                first = false;
                ++z->bj;
            }
        }
    }
    return true;
}
