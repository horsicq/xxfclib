/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * UHARC 0.4: the PPM decoder (methods 24..39). A cascade of predictors: a
 * long-match predictor, a hashed order-4 record, a sparse-context predictor,
 * an order-2 record and frequency contexts, with a word-dictionary transform
 * for text. The model works on complemented bytes ("symbols").
 * Included by xx_uharc.c after xx_uharc_alz.inc.
 */

#define UHA_PPM_CONTEXTS 0x30DU
#define UHA_PPM_HASH 0x40000U
#define UHA_PPM_SPARSE 0x100000U /* records of the eight sparse tables together */
#define UHA_PPM_SPECIAL_SIZE 1029744U
#define UHA_PPM_BLOCKS_FREE 1024U /* block starts allowed before any output, see uha_ppm_block_start */
#define UHA_PPM_DIRTY_MAX 0x20000U /* sparse records remembered for a cheap clear at the next block start */
#define UHA_PPM_CALL_WORK 0x10000U /* loop passes of one uha_ppm_run call; a block start counts as 0x4000 */
#ifndef UHA_PPM_IDLE_MAX
#define UHA_PPM_IDLE_MAX 8U /* loop passes in a row without output before the stream counts as damaged */
#endif

/* Order-4 record, 32 bytes: escape count (0 = empty slot), 13 counts, 13
 * symbols, confidence (low 6 bits) with a 2-bit state above, the context. */
typedef struct uha_t32 {
    uint8_t esc;
    uint8_t cnt[13];
    uint8_t sym[13];
    uint8_t cs;
    uint32_t ctx;
} uha_t32;

/* Order-2 record. */
typedef struct uha_t20 {
    uint8_t esc;
    uint8_t cnt[8];
    uint8_t sym[8];
    uint8_t miss;
    uint8_t total;
    uint8_t unused;
} uha_t20;

typedef struct uha_pair {
    uint8_t first, second;
} uha_pair;

typedef struct uha_sparse_pick {
    int table; /* -1: no prediction */
    uint32_t hit, miss, sym, conf;
    uha_pair *pair;
} uha_sparse_pick;

typedef struct uha_ppm {
    uha_rc rc;
    uha_model m;
    uint8_t *win;
    uint32_t mask, pos;
    uint32_t h1, h2, h3;
    uint32_t count;
    bool started;
    uint32_t mode; /* 0 = text part, 1 = general */
    size_t text_end, plain_from, special;
    uint32_t tab_per;
    uha_t32 *t32;
    uha_t20 *t20;
    uint32_t *ta_pos, *ta_ctx, *tb_new, *tb_old;
    uint8_t *plen;
    uint32_t dist, cont, pm, fs;
    uint32_t n_upd, n_hit, n_det;
    uint32_t boost;
    uint32_t za[2], zf[2], wide;
    uint32_t ts, lead;
    bool res_bias;
    uint32_t type;
    size_t block_end, bj;
    const uint32_t *bounds;
    size_t nfiles;
    uint64_t blocks; /* block starts so far: each clears megabytes of tables, so they are bounded by the output */
    uint32_t idle;   /* loop passes in a row that produced no output */
    /* set at every block start */
    uha_pair pa[0x400], pb[0x200], pc[16], pd[4], pe[64];
    uint8_t *sparse; /* 4 bytes a record: hit, miss, sym, conf */
    uint32_t *sp_dirty, sp_ndirty; /* offsets of the records used since the last clear */
    bool sp_all;                   /* too many, or unknown: clear the whole table */
    uint32_t sp_at[8];
    uint32_t last[256], cnt[256], other, per, per2, per_cand;
    uint32_t a1[265], a2[391], i1, i2;
    uint32_t miss2, sp_use, gain;
    uint32_t ring[256], ri, rsum, avg0[2], avgc[2], mm_avg, casc_avg;
    uint16_t fw2[82], fw3[82];
    /* one symbol step */
    bool used4, p32, p20, psp, plit, upd20, updsp, sp7;
    uint32_t cc, lc, tot2;
    uint32_t ndeferred;
    struct {
        uint16_t ctx, fb;
        uint8_t sym;
    } deferred[8];
    uha_mm mm;
} uha_ppm;

static const uint8_t uha_ppm_fnext[10][2] = {{8, 0}, {8, 0}, {8, 1}, {8, 2}, {8, 3}, {8, 4}, {8, 5}, {8, 5}, {9, 6}, {9, 7}};
static const uint16_t uha_a1base[5] = {0, 0, 256, 258, 261};
static const uint16_t uha_a2base[17] = {0, 0, 256, 258, 261, 265, 270, 276, 283, 291, 300, 310, 321, 333, 346, 360, 375};
static const uint32_t uha_sp_base[8] = {0x00000U, 0x10000U, 0x30000U, 0x50000U, 0x60000U, 0x70000U, 0x80000U, 0xF0000U};

static void uha_ppm_free(uha_ppm *z)
{
    if (!z) return;
    xx_mem_free(z->m.c);
    xx_mem_free(z->win);
    xx_mem_free(z->t32);
    xx_mem_free(z->t20);
    xx_mem_free(z->ta_pos);
    xx_mem_free(z->ta_ctx);
    xx_mem_free(z->tb_new);
    xx_mem_free(z->tb_old);
    xx_mem_free(z->plen);
    xx_mem_free(z->sparse);
    xx_mem_free(z->sp_dirty);
    xx_mem_free(z);
}

static uint64_t uha_ppm_memory(uint32_t wbits)
{
    return ((uint64_t)1 << wbits) + (uint64_t)UHA_PPM_HASH * (sizeof(uha_t32) + 17U) + 0x10000U * sizeof(uha_t20) + UHA_PPM_SPARSE * 4U + UHA_PPM_DIRTY_MAX * sizeof(uint32_t) +
           (uint64_t)UHA_PPM_CONTEXTS * sizeof(uha_ctx) + sizeof(uha_ppm);
}

/* special: start of the first file of exactly 1029744 bytes when the header
 * has the option bit (bit6), else none. A header with the bit and no such
 * file is refused. */
static uha_ppm *uha_ppm_create(const uint8_t *in, size_t size, uint32_t wbits, const uint32_t *bounds, size_t nfiles, bool bit6)
{
    uha_ppm *z = (uha_ppm *)xx_mem_calloc(1U, sizeof(*z));
    uint32_t i;
    if (!z) return NULL;
    uha_rc_init(&z->rc, in, size);
    z->win = (uint8_t *)xx_mem_calloc((size_t)1 << wbits, 1U);
    z->t32 = (uha_t32 *)xx_mem_calloc(UHA_PPM_HASH, sizeof(uha_t32));
    z->t20 = (uha_t20 *)xx_mem_calloc(0x10000U, sizeof(uha_t20));
    z->ta_pos = (uint32_t *)xx_mem_alloc(UHA_PPM_HASH * sizeof(uint32_t));
    z->ta_ctx = (uint32_t *)xx_mem_alloc(UHA_PPM_HASH * sizeof(uint32_t));
    z->tb_new = (uint32_t *)xx_mem_alloc(UHA_PPM_HASH * sizeof(uint32_t));
    z->tb_old = (uint32_t *)xx_mem_alloc(UHA_PPM_HASH * sizeof(uint32_t));
    z->plen = (uint8_t *)xx_mem_calloc(UHA_PPM_HASH, 1U);
    z->sparse = (uint8_t *)xx_mem_alloc(UHA_PPM_SPARSE * 4U);
    z->sp_dirty = (uint32_t *)xx_mem_alloc(UHA_PPM_DIRTY_MAX * sizeof(uint32_t));
    z->sp_all = true;
    if (!z->win || !z->t32 || !z->t20 || !z->ta_pos || !z->ta_ctx || !z->tb_new || !z->tb_old || !z->plen || !z->sparse || !z->sp_dirty ||
        !uha_model_init(&z->m, &z->rc, UHA_PPM_CONTEXTS, 0x2FFU, 0x200U)) {
        uha_ppm_free(z);
        return NULL;
    }
    xx_mem_set(z->ta_pos, 0xFF, UHA_PPM_HASH * sizeof(uint32_t));
    xx_mem_set(z->ta_ctx, 0xFF, UHA_PPM_HASH * sizeof(uint32_t));
    xx_mem_set(z->tb_new, 0xFF, UHA_PPM_HASH * sizeof(uint32_t));
    xx_mem_set(z->tb_old, 0xFF, UHA_PPM_HASH * sizeof(uint32_t));
    for (i = 0U; i < UHA_PPM_CONTEXTS; ++i) {
        z->m.inc[i] = (i >= 0x2F3U && i <= 0x2FAU) ? 0x0AU : 0x20U;
        z->m.inc2[i] = i == 0x200U ? 6U : (i >= 0x2E3U && i <= 0x2FAU) ? 8U : 0x10U;
    }
    z->mask = ((uint32_t)1 << wbits) - 1U;
    z->mode = 1U;
    z->text_end = SIZE_MAX;
    z->special = SIZE_MAX;
    z->dist = UHA_NONE;
    z->pm = UHA_NONE;
    z->n_upd = z->n_hit = z->n_det = 1U;
    z->mm.off = 0xFEU;
    z->bounds = bounds;
    z->nfiles = nfiles;
    if (bit6) {
        size_t j;
        uint32_t prev = 0U;
        for (j = 0U; j < nfiles; ++j) {
            if (bounds[j] - prev == UHA_PPM_SPECIAL_SIZE) {
                z->special = prev;
                if (j == 0U) z->tab_per = 10U;
                break;
            }
            prev = bounds[j];
        }
        if (z->special == SIZE_MAX) {
            uha_ppm_free(z);
            return NULL;
        }
    }
    return z;
}

/* --------------------------------------------------------------- pairs -- */

static void uha_pair_update(uha_pair *p, bool hit)
{
    uint32_t a = p->first, b = p->second;
    if (hit) ++a;
    else ++b;
    if (a >= 0xFEU || b >= 0xFEU) {
        a = (a + 1U) >> 1;
        b = (b + 1U) >> 1;
    }
    p->first = (uint8_t)a;
    p->second = (uint8_t)b;
}

static bool uha_pair_bit(uha_ppm *z, uha_pair *p)
{
    uint32_t first = p->first, t = first + p->second;
    uint32_t v = uha_freq(&z->rc, t);
    bool hit = v < first;
    if (hit) uha_narrow(&z->rc, 0U, first);
    else uha_narrow(&z->rc, first, t);
    uha_pair_update(p, hit);
    return hit;
}

static uint32_t uha_see_total(uha_ppm *z, const uha_pair *p, uint32_t n)
{
    uint32_t e, t;
    if (p->first == 0U) {
        z->rc.bad = true;
        return 1U;
    }
    e = (n * p->second) / p->first;
    if (e < 1U) e = 1U;
    t = n + e;
    return t > 255U ? 255U : t;
}

/* --------------------------------------------------------------- aging -- */

static void uha_age_t20(uha_ppm *z)
{
    uint32_t i;
    for (i = 0U; i < 0x10000U; ++i) {
        uha_t20 *r = &z->t20[i];
        uint32_t sum = 0U;
        int k;
        if (r->esc == 0U) continue;
        for (k = 0; k < 8; ++k) {
            r->cnt[k] >>= 2;
            sum += r->cnt[k];
        }
        sum &= 0xFFU;
        r->esc = sum ? (uint8_t)((r->esc >> 2) + 1U) : 0U;
        r->miss >>= 1;
        r->total = (uint8_t)(sum + r->esc);
    }
}

static void uha_age_t32(uha_ppm *z)
{
    uint32_t base;
    for (base = 0U; base < 0x8000U; ++base) {
        uint32_t k = 0U;
        while (k < 8U) {
            uha_t32 *r = &z->t32[base + k * 0x8000U];
            uint32_t sum = 0U;
            int i;
            if (r->esc == 0U) break;
            for (i = 0; i < 13; ++i) {
                r->cnt[i] >>= 2;
                sum += r->cnt[i];
            }
            if (sum & 0xFFU) {
                r->cs >>= 1;
                r->esc = (uint8_t)((r->esc >> 2) + 1U);
                ++k;
            } else {
                /* removed: the records behind move down, the freed slot becomes empty */
                uint32_t j = k;
                while (j + 1U < 8U && z->t32[base + (j + 1U) * 0x8000U].esc != 0U) {
                    z->t32[base + j * 0x8000U] = z->t32[base + (j + 1U) * 0x8000U];
                    ++j;
                }
                z->t32[base + j * 0x8000U].esc = 0U;
            }
        }
    }
}

static void uha_zero_t32_first(uha_ppm *z)
{
    xx_mem_zero(z->t32, 0x8000U * sizeof(uha_t32));
}

/* --------------------------------------------------------- block start -- */

static void uha_ppm_block_type(uha_ppm *z)
{
    uint32_t t = uha_uni(&z->rc, 10U);
    if (t != z->type) {
        z->type = t;
        uha_mm_begin(&z->mm, t);
        z->res_bias = t == 5U || t == 6U;
    }
}

static bool uha_ppm_block_start(uha_ppm *z, uha_sink *o)
{
    static const uint8_t fib[11] = {0, 1, 2, 5, 8, 13, 21, 34, 55, 89, 144};
    static const uint8_t lo4[4] = {1, 3, 6, 9};
    static const uint8_t hi4[4] = {14, 24, 40, 64};
    uint32_t i, g, j8;
    size_t e, j;
    /* Work bound. Blocks are at least 64 KiB long, except the one before the text end, the last one, and those
     * of the files from the table file on (every file end is a block end there, so an archive can ask for one
     * block start per file, empty files included). The allowance follows the bytes really produced, not the
     * size the header declares: one block start per KiB of output plus a constant. */
    if (z->blocks >= UHA_PPM_BLOCKS_FREE + (uint64_t)(o->pos >> 10)) return false;
    ++z->blocks;
    for (i = 0U; i < 0x400U; ++i) z->pa[i].first = z->pa[i].second = 1U;
    for (i = 0U; i < 0x200U; ++i) {
        z->pb[i].first = i < 0x100U ? lo4[i & 3U] : hi4[i & 3U];
        z->pb[i].second = 1U;
    }
    for (i = 0U; i < 16U; ++i) z->pc[i].first = z->pc[i].second = 1U;
    z->pc[2].second = 3U;
    z->pc[3].second = 5U;
    z->pc[7].second = 3U;
    z->pc[8].first = 3U;
    z->pc[12].first = 5U;
    z->pc[13].first = 3U;
    for (i = 0U; i < 4U; ++i) {
        z->pd[i].first = lo4[i];
        z->pd[i].second = 1U;
    }
    for (g = 0U; g < 8U; ++g)
        for (i = 0U; i < 11U; ++i)
            for (j8 = 0U; j8 < 8U; ++j8) {
                uha_pair *p = &z->pa[128U * g + 8U * i + j8];
                if (j8 < i) p->first = (uint8_t)(1U + fib[i - j8]);
                else if (j8 > i) p->second = (uint8_t)(2U + (fib[j8 - i] >> 1));
            }
    for (i = 0U; i < 64U; ++i) z->pe[i].first = z->pe[i].second = 1U;
    /* the sparse tables: all of them, or only the records a short block used */
    if (z->sp_all) {
        xx_mem_zero(z->sparse, UHA_PPM_SPARSE * 4U);
    } else {
        for (i = 0U; i < z->sp_ndirty; ++i) xx_mem_zero(z->sparse + z->sp_dirty[i], 4U);
    }
    z->sp_all = false;
    z->sp_ndirty = 0U;
    for (i = 0U; i <= 0x202U; ++i) uha_ctx_clear(&z->m.c[i]);
    for (i = 0x2FFU; i < UHA_PPM_CONTEXTS; ++i) uha_ctx_fallback(&z->m.c[i]);
    for (i = 0U; i < 82U; ++i) {
        z->fw2[i] = uha_flagw2[i];
        z->fw3[i] = 99U;
    }
    for (i = 0x203U; i <= 0x2FEU; ++i) uha_rescale(&z->m, i);
    uha_age_t20(z);
    z->miss2 = 0U;
    z->sp_use = 0U;
    z->gain = 0x1FFU;
    xx_mem_zero(z->a1, sizeof(z->a1));
    xx_mem_zero(z->a2, sizeof(z->a2));
    z->i1 = z->i2 = 0U;
    xx_mem_zero(z->last, sizeof(z->last));
    xx_mem_zero(z->cnt, sizeof(z->cnt));
    z->other = 0U;
    z->per = 1U;
    z->per2 = 1U;
    z->per_cand = 0U;
    for (i = 0U; i < 256U; ++i) z->ring[i] = 0x9240U;
    z->ri = 0xFFU;
    z->rsum = 0x91ADC0U;
    z->avg0[0] = z->avg0[1] = z->avgc[0] = z->avgc[1] = 0U;
    z->mm_avg = z->casc_avg = 0U;
    /* block end: the first file end at or after e; from the text end or the
     * special file on, the next file end */
    {
        size_t step = z->mode == 0U ? 0x40000U : 0x10000U;
        e = o->limit - z->block_end > step ? z->block_end + step : o->limit;
    }
    j = z->bj;
    if (j >= z->nfiles) return false;
    while (e > z->bounds[j]) {
        ++j;
        if (j >= z->nfiles) return false;
        if (z->bounds[j] >= z->text_end || z->bounds[j] >= z->special) break;
    }
    z->bj = j;
    z->block_end = z->bounds[j];
    /* tunings keyed on the exact sizes of the file that ends the block and the one before it */
    if (j > 0U) {
        uint32_t a = z->bounds[j - 1U] - (j > 1U ? z->bounds[j - 2U] : 0U);
        uint32_t b = z->bounds[j] - z->bounds[j - 1U];
        if ((a == 481861U && b == 426754U) || (a == 586960U && b == 2988578U)) uha_zero_t32_first(z);
        if ((a == 1566200U && b == 2934336U) || (a == 2934336U && b == 438144U)) {
            uha_age_t32(z);
            uha_age_t20(z);
        }
        if ((a == 3706306U && b == 1498414U) || (a == 513216U && b == 246814U) ||
            (a != UHA_PPM_SPECIAL_SIZE && b == UHA_PPM_SPECIAL_SIZE && o->pos >= z->special)) {
            uha_zero_t32_first(z);
            xx_mem_zero(z->t20, 0x10000U * sizeof(uha_t20));
            if (o->pos >= z->special) z->tab_per = 10U;
        }
    }
    uha_ppm_block_type(z);
    return !z->rc.bad;
}

/* ------------------------------------------- output and text transform -- */

static bool uha_ppm_out(uha_sink *o, const uint8_t *bytes, uint32_t count)
{
    uint32_t i;
    if (count > o->limit - o->pos) return false;
    for (i = 0U; i < count; ++i) o->buf[o->pos++] = bytes[i];
    return true;
}

/* One decoded symbol to output bytes (none, one, a word, or five). */
static bool uha_ppm_emit(uha_ppm *z, uha_sink *o, uint32_t s)
{
    uint8_t d = (uint8_t)(s ^ 0xFFU);
    uint8_t five[5];
    uint32_t cls;
    if (z->ts == 1U) {
        z->ts = 0U;
        if (o->pos >= z->special) {
            if (d == 0xFEU) return uha_ppm_out(o, &d, 1U);
            five[0] = five[1] = 0U;
            five[2] = five[3] = 3U;
            five[4] = d;
            return uha_ppm_out(o, five, 5U);
        }
        if (d < 0xA6U || d > 0xB0U || z->lead < 0xA6U || z->lead > 0xAFU) return false;
        five[0] = uha_esc[(z->lead - 0xA6U) * 11U + (d - 0xA6U)];
        return uha_ppm_out(o, five, 1U);
    }
    if (o->pos >= z->special && d == 0xFEU) {
        z->ts = 1U;
        return true;
    }
    if (o->pos >= z->plain_from || (d < 0x80U && z->ts == 0U)) return uha_ppm_out(o, &d, 1U);
    cls = uha_class[d];
    if (cls == 200U) {
        d = (uint8_t)(d - z->ts);
        z->ts = 0U;
        return uha_ppm_out(o, &d, 1U);
    }
    if (cls == 100U) {
        z->lead = d;
        z->ts = 1U;
        return true;
    }
    if (cls == 99U) {
        /* A shift directly after a shift is refused: no packer writes it, and it is the only symbol that could
         * follow itself without ever producing output (with it gone, at most two symbols in a row are silent:
         * a shift, then an escape lead). */
#ifdef UHA_TEST_HOOKS
        if (z->ts == 0x20U && !uha_test_shift_runs) return false;
#else
        if (z->ts == 0x20U) return false;
#endif
        z->ts = 0x20U;
        return true;
    }
    {
        const uint8_t *word = uha_word_bytes + uha_word_off[cls];
        uint32_t length = uha_word_len[cls];
        if (z->ts != 0U) {
            if (length < 2U || length > o->limit - o->pos) return false;
            z->ts = 0U;
            o->buf[o->pos++] = (uint8_t)(word[0] - 0x20U);
            return uha_ppm_out(o, word + 1, length - 1U);
        }
        return uha_ppm_out(o, word, length);
    }
}

static void uha_ppm_push(uha_ppm *z, uint32_t s)
{
    z->h3 = (z->h3 << 8) | (z->h2 >> 24);
    z->h2 = (z->h2 << 8) | (z->h1 >> 24);
    z->h1 = (z->h1 << 8) | s;
}

/* Output and bookkeeping for one symbol. full: a symbol of the symbol step,
 * or one of the last eight of a match copy. */
static bool uha_ppm_put(uha_ppm *z, uha_sink *o, uint32_t s, bool full)
{
    const uint32_t pos = z->pos, mask = z->mask;
    if (!uha_ppm_emit(z, o, s)) return false;
    if (full) {
        uint32_t p = z->count & 1U;
        z->za[p] = (2U * z->za[p]) & 15U;
        z->zf[p] = (2U * z->zf[p]) & 15U;
        z->wide = 0U;
        if (s >= 0x80U) {
            if (s == 0xFFU) {
                z->zf[p] += 1U;
                if (z->za[1U - p] == 15U && z->zf[p] == 15U) z->wide = 2U;
            } else if (s <= 0xDFU || (s >= 0xF2U && s <= 0xF6U)) {
                z->za[p] += 1U;
                if (z->zf[1U - p] == 15U && z->za[p] == 15U) z->wide = 1U;
            }
        }
    }
    if (s != 0U && s != 0xFFU) {
        uint32_t d = (pos - z->last[s]) & mask, t;
        if (d >= 0x100U) {
            d = (pos - z->last[s - 1U]) & mask;
            if (d >= 0x100U) d = (pos - z->last[s + 1U]) & mask;
        }
        if (d > 0U && d < 0x100U) {
            z->cnt[d] += 1U;
            if (d != z->per) {
                if (s == z->win[(pos - z->per) & mask]) z->cnt[z->per] += 1U;
                else z->other += 1U;
                if (d != z->per_cand) z->per_cand = d;
                else if (z->cnt[z->per_cand] >= z->cnt[z->per]) {
                    z->per_cand = z->per;
                    z->per = d;
                    if (d > 1U) z->per2 = d;
                }
            }
        }
        t = z->other;
        z->other = t + 1U;
        if (t >= 0x40U) {
            uint32_t sum = 0U;
            int i;
            z->cnt[1] += 1U;
            for (i = 0; i < 256; ++i) {
                z->cnt[i] >>= 1;
                sum += z->cnt[i];
            }
            z->other = sum;
        }
        z->last[s] = pos;
    }
    if (z->type) uha_mm_before(&z->mm, s, z->h1, z->count);
    z->count += 1U;
    if (z->mode == 0U && s >= 4U && s <= 6U) {
        /* a line-end word counts as a space in the history */
        if ((z->h1 & 0xFFU) != 0xDFU) uha_ppm_push(z, 0xDFU);
    } else {
        uha_ppm_push(z, s);
    }
    if (z->type) uha_mm_after(&z->mm, z->h1, z->count);
    z->win[pos] = (uint8_t)s;
    z->pos = (pos + 1U) & mask;
    return true;
}

/* ---------------------------------------------------------- match step -- */

static void uha_ppm_flag_update(uha_ppm *z, uint32_t kind, uint32_t outcome)
{
    uint32_t w2 = z->fw2[kind] + (outcome == 1U ? 0x20U : 0U);
    uint32_t w3 = z->fw3[kind] + 0x20U;
    if (w3 >= 0x4000U) {
        uint32_t a = 1U + (w2 >> 1); /* w1 + ((w2 - w1 + 1) >> 1) with w1 = 1 */
        w3 = a + ((w3 - w2 + 1U) >> 1);
        w2 = a;
    }
    z->fw2[kind] = (uint16_t)w2;
    z->fw3[kind] = (uint16_t)w3;
}

/* 1: symbols were copied, 0: no match (a symbol step follows), -1: damaged. */
static int uha_ppm_match(uha_ppm *z, uha_sink *o)
{
    const uint32_t h1 = z->h1, h2 = z->h2, h3 = z->h3, pos = z->pos, mask = z->mask;
    const uint8_t *win = z->win;
    uha_rc *rc = &z->rc;
    uint32_t ia = ((h1 >> 13) ^ h1) & (UHA_PPM_HASH - 1U);
    uint32_t ib = ((((h1 >> 15) ^ h1) << 4) ^ (((h2 >> 15) ^ h2) << 6) ^ ((h3 >> 15) ^ h3)) & (UHA_PPM_HASH - 1U);
    uint32_t best = 0U, cand = UHA_NONE, kind, cont = z->cont, pass, outcome, q, lim, lctx, n, i;
    bool rep = false;
    uha_xset x;
    for (pass = 0U; pass < 2U; ++pass) {
        uint32_t c = pass == 0U ? z->tb_old[ib] : z->tb_new[ib];
        if (c != UHA_NONE && ((c - pos) & mask) >= 0x140U && win[(pos - 12U) & mask] == win[(c - 12U) & mask]) {
            uint32_t len = 0U;
            while (len < 0x40U && win[(pos - 1U - len) & mask] == win[(c - 1U - len) & mask]) ++len;
            if (len >= best) {
                best = len;
                cand = c;
            }
        }
    }
    z->tb_old[ib] = z->tb_new[ib];
    z->tb_new[ib] = pos;
    kind = best >= 12U ? 0x15U : 0U;
    if (cont != 0U) {
        cand = (pos - z->dist) & mask;
        kind = 0x50U + (cont > 2U ? 1U : 0U);
        rep = true;
    }
    if (kind == 0U) {
        bool ok = false;
        cand = (pos - z->dist) & mask;
        if (((cand - pos) & mask) >= 0x104U) {
            uint32_t v = ((uint32_t)win[(cand - 4U) & mask] << 24) | ((uint32_t)win[(cand - 3U) & mask] << 16) | ((uint32_t)win[(cand - 2U) & mask] << 8) |
                         win[(cand - 1U) & mask];
            uint32_t y = v ^ h1;
            ok = (y & 0xFFFFU) == 0U || (y & 0xFFFF00FFU) == 0U || (y & 0xFFFFFF00U) == 0U;
        }
        if (ok) {
            kind = 0x0BU;
            rep = true;
        } else if (z->ta_ctx[ia] == h1) {
            if (z->ta_pos[ia] != UHA_NONE) {
                cand = z->ta_pos[ia];
                kind = 1U;
            }
        } else {
            kind = 0x1FU;
        }
    }
    z->ta_pos[ia] = pos;
    z->ta_ctx[ia] = h1;
    if (kind == 0U || ((cand - pos) & mask) < 0x100U) {
        z->cont = 0U;
        return 0;
    }
    if (cont == 0U) kind += z->fs + (z->plen[ia] == 0U ? 0x28U : 0U) - 1U;
    if (kind >= 82U) return -1;
    if (z->pm != UHA_NONE && win[z->pm] == win[cand]) {
        /* "no match" is implied, nothing is read */
        uha_ppm_flag_update(z, kind, 2U);
        z->fs = uha_ppm_fnext[z->fs][1];
        z->plen[ia] = 0U;
        z->cont = 0U;
        return 0;
    }
    for (pass = 0U;; ++pass) {
        uint32_t w2 = z->fw2[kind], w3 = z->fw3[kind];
        uint32_t v = uha_freq(rc, w3);
        if (v < 1U) {
            uha_narrow(rc, 0U, 1U);
            if (rc->bad || pass >= UHA_TYPE_REPEAT_MAX) return -1;
            uha_ppm_block_type(z); /* a block type in the middle of a block; the flag follows */
            continue;
        }
        if (v < w2) {
            uha_narrow(rc, 1U, w2);
            outcome = 1U;
        } else {
            uha_narrow(rc, w2, w3);
            outcome = 2U;
        }
        break;
    }
    if (rc->bad) return -1;
    uha_ppm_flag_update(z, kind, outcome);
    z->fs = uha_ppm_fnext[z->fs][outcome - 1U];
    if (outcome == 2U) {
        z->plen[ia] = 0U;
        z->cont = 0U;
        return 0;
    }
    q = (4U * z->n_hit) / z->n_upd;
    if (q > 15U) q = 15U;
    x.n = 0U;
    if (!rep) {
        lim = uha_lenlim[q] - z->mode;
        if (z->n_det > z->n_upd) lim = 0x1DU;
        else if (z->wide != 0U) lim = 2U * lim;
        x.s[x.n++] = 3U;
    } else {
        lim = uha_lenlimrep[q];
    }
    for (i = lim; i > 7U; --i) x.s[x.n++] = (uint8_t)(i - 1U);
    if (cont != 0U) lctx = 0x2FDU + (cont > 2U ? 1U : 0U);
    else lctx = 0x2FBU + ((!rep && z->plen[ia] >= 0x10U) ? 1U : 0U);
    UHA_TEST_LENGTH(n = uha_decode(&z->m, lctx, 0x30CU, &x, NULL));
    if (rc->bad || n == 0U) return -1;
    uha_update(&z->m, lctx, n, 0x30CU);
    z->dist = (pos - cand) & mask;
    z->pm = UHA_NONE;
    z->plen[ia] = (uint8_t)n;
    if (n == 0xFFU) z->cont = cont + 1U;
    else {
        z->cont = 0U;
        if (n >= 7U) z->pm = (cand + n) & mask;
    }
    for (i = 0U; i < n; ++i)
        if (!uha_ppm_put(z, o, win[(cand + i) & mask], n - i <= 8U)) return -1;
    return 1;
}

/* --------------------------------------------------- sparse predictor -- */

/* Remembers the eight records of the current step for the clear at the next block start. */
static void uha_sparse_mark(uha_ppm *z)
{
    uint32_t k;
    if (z->sp_all) return;
    if (z->sp_ndirty > UHA_PPM_DIRTY_MAX - 8U) {
        z->sp_all = true;
        return;
    }
    for (k = 0U; k < 8U; ++k) z->sp_dirty[z->sp_ndirty++] = z->sp_at[k];
}

static void uha_sparse_eval(uha_ppm *z, uha_sparse_pick *pick)
{
    const uint32_t h1 = z->h1, h2 = z->h2, pos = z->pos, mask = z->mask;
    const uint32_t b0 = h1 & 0xFFU, b1 = (h1 >> 8) & 0xFFU, b2 = (h1 >> 16) & 0xFFU, b3 = h1 >> 24;
    uint32_t *x = z->sp_at;
    uint32_t cls, a, b, e, bests = 0U, per2 = z->per2;
    uint8_t *r;
    int k, bestk = -1;
    bool eligible = true;
    x[0] = (h2 >> 24) + 256U * b3;
    x[1] = ((h1 >> 8) & 0xFFFFU) + (b0 == 0xFFU ? 0x10000U : 0U);
    x[2] = (h1 >> 16) + (b0 == 0xFFU ? 0x10000U : 0U);
    x[3] = 256U * b2 + b0;
    x[4] = 256U * b3 + b1;
    x[5] = 256U * b3 + b0;
    if (b3 == 0xFFU && b2 == 0xFFU) cls = 1U;
    else if (b1 == 0xFFU && b0 == 0xFFU) cls = 2U;
    else if (b3 == 0xFFU) cls = 3U;
    else if (b2 == 0xFFU) cls = 4U;
    else if (b1 == 0xFFU) cls = 5U;
    else if (b0 == 0xFFU) cls = 6U;
    else cls = 0U;
    x[6] = (h2 & 0xFFFFU) + 0x10000U * cls;
    a = z->win[(pos - per2) & mask];
    b = z->win[(pos - 2U * per2) & mask];
    if (z->tab_per == per2) {
        e = (h1 >> 16) == 0xF6FFU ? 1U : 0U;
        if (b0 == 1U) eligible = false;
    } else {
        e = z->count % per2;
    }
    x[7] = 256U * e + ((a - b) & 0xFFU);
    for (k = 0; k < 8; ++k) x[k] = (uha_sp_base[k] + x[k]) * 4U;
    uha_sparse_mark(z);
    z->sparse[x[7] + 2U] = (uint8_t)(2U * a - b); /* linear continuation at the period */
    pick->table = -1;
    pick->pair = NULL;
    if (eligible) {
        for (k = 0; k < 8; ++k) {
            r = z->sparse + x[k];
            if (r[1] != 0U && r[3] < 0x80U) {
                uint32_t score = (((uint32_t)r[0] << 8) * r[3]) / r[1];
                if (score > bests) {
                    bests = score;
                    bestk = k;
                }
            }
        }
    }
    if (bestk >= 0) {
        r = z->sparse + x[bestk];
        if (r[0] <= r[1] && (r[3] & 0x7FU) <= 1U) bestk = -1;
    }
    if (bestk < 0) {
        if (z->per > 1U) z->a1[z->i1] >>= 1;
        return;
    }
    r = z->sparse + x[bestk];
    pick->table = bestk;
    pick->hit = r[0];
    pick->miss = r[1];
    pick->sym = r[2];
    pick->conf = r[3];
    if (per2 > 1U) z->sp7 = bestk == 7;
    if (pick->miss == 2U && pick->hit >= 3U && pick->hit <= 6U) pick->pair = &z->pe[(pick->hit - 3U) * 8U + (uint32_t)bestk];
    else if (pick->miss == 3U && pick->hit >= 4U && pick->hit <= 7U) pick->pair = &z->pe[32U + (pick->hit - 4U) * 8U + (uint32_t)bestk];
}

static void uha_sparse_update(uha_ppm *z, uint32_t s, const uha_sparse_pick *pick)
{
    int k;
    uha_sparse_mark(z);
    for (k = 0; k < 8; ++k) {
        uint8_t *r = z->sparse + z->sp_at[k];
        uint32_t hit = r[0], miss = r[1], sym = r[2], conf = r[3];
        if (miss == 0U) {
            r[0] = 2U;
            r[1] = 2U;
            r[2] = (uint8_t)s;
            r[3] = 0U;
            continue;
        }
        if (k == pick->table) {
            if (z->psp) {
                uint32_t n;
                if (s == sym) {
                    z->plit = false;
                    n = hit;
                } else {
                    n = miss;
                }
                z->cc += uha_cost_of(&z->rc, n, hit + miss);
            }
            if (pick->pair) uha_pair_update(pick->pair, s == sym);
        }
        conf &= 0x7FU;
        if (s == sym) {
            if (hit >= 0xFEU) {
                hit = (hit + 1U) >> 1;
                miss = (miss + 1U) >> 1;
            }
            hit += 1U;
            if (conf < 0x7FU) conf += 1U;
        } else {
            if (miss >= 0xFEU) {
                hit = (hit + 1U) >> 1;
                miss = (miss + 1U) >> 1;
            }
            miss += 1U;
            if (conf < 2U) {
                sym = s;
                conf = 0x80U;
            } else {
                conf = (conf >> 1) + 0x80U;
            }
        }
        r[0] = (uint8_t)hit;
        r[1] = (uint8_t)miss;
        r[2] = (uint8_t)sym;
        r[3] = (uint8_t)conf;
    }
}

/* ------------------------------------------------------- table updates -- */

static void uha_ppm_tick(uha_ppm *z)
{
    z->n_upd += 2U;
    if (z->n_upd > 0x800U) {
        z->n_upd >>= 1;
        z->n_hit >>= 1;
        z->n_det >>= 1;
    }
}

/* r: the record of ctx, or NULL when the chain of base has none. k4: the slot
 * the order-4 stage found (13 = its escape), or UHA_NONE when it did not code. */
static void uha_t32_update(uha_ppm *z, uha_t32 *r, uint32_t base, uint32_t ctx, uint32_t s, uint32_t k4, uint32_t n4, uint32_t tot4)
{
    uint32_t k, esc;
    bool rescale;
    if (!r) {
        uint32_t victim = 0U;
        bool on_empty = true;
        if (z->t32[base].esc != 0U) {
            on_empty = false;
            k = 0U;
            for (;;) {
                if ((z->t32[base + victim * 0x8000U].cs & 0x3FU) > (z->t32[base + k * 0x8000U].cs & 0x3FU)) victim = k;
                if (++k == 8U) break;
                if (z->t32[base + k * 0x8000U].esc == 0U) {
                    victim = k;
                    on_empty = true;
                    break;
                }
            }
        }
        r = &z->t32[base + victim * 0x8000U];
        xx_mem_zero(r, sizeof(*r));
        r->esc = 1U;
        r->cnt[0] = (uint8_t)(z->boost + 1U);
        r->sym[0] = (uint8_t)s;
        r->ctx = ctx;
        /* the next slot ends the chain, also when it held a record */
        if (on_empty && victim != 7U) z->t32[base + (victim + 1U) * 0x8000U].esc = 0U;
        return;
    }
    if (k4 == UHA_NONE) {
        for (k = 0U; k < 13U; ++k)
            if (r->sym[k] == s) break;
    } else {
        k = k4;
    }
    esc = r->esc;
    if (z->used4 && k < 13U && ((uint32_t)r->cnt[k] >> 6) > esc) z->n_det += 4U;
    if (z->p32) {
        uint32_t n;
        if (k < 13U) {
            z->p20 = z->psp = z->plit = false;
            n = r->cnt[k];
        } else {
            n = esc;
        }
        z->cc += uha_cost_of(&z->rc, n, tot4);
    }
    rescale = uha_limit32[esc] < n4;
    if (k < 13U) {
        uint32_t st = r->cs >> 6;
        if ((uint32_t)r->cnt[k] + 1U >= ((uint32_t)r->cnt[0] >> 1)) st >>= 1;
        else {
            st = (st + 1U) & 3U;
            if (st == 0U) rescale = true;
        }
        r->cs = (uint8_t)((r->cs & 0x3FU) | (st << 6));
    }
    if (rescale) {
        int i;
        r->esc = (uint8_t)((r->esc + 1U) >> 1);
        for (i = 0; i < 13; ++i) r->cnt[i] = (uint8_t)((r->cnt[i] + 1U) >> 1);
    }
    if (k < 13U) {
        r->cnt[k] = (uint8_t)(r->cnt[k] + 2U);
        if ((r->cs & 0x3FU) < 0x3FU) r->cs += 1U;
        z->n_hit += 5U;
    } else {
        r->esc = (uint8_t)(r->esc + 2U - (z->boost != 0U ? 1U : 0U));
        k = 1U;
        while (r->cnt[k] != 0U && k < 12U) ++k;
        if (r->cnt[k] < 6U) {
            r->cnt[k] = (uint8_t)(2U + (z->boost == 2U ? 1U : 0U));
            r->sym[k] = (uint8_t)s;
        }
        r->cs = (uint8_t)((r->cs & 0xC0U) | ((r->cs & 0x3FU) >> 1));
    }
    while (k > 0U && r->cnt[k] >= r->cnt[k - 1U]) {
        uint8_t t = r->cnt[k];
        r->cnt[k] = r->cnt[k - 1U];
        r->cnt[k - 1U] = t;
        t = r->sym[k];
        r->sym[k] = r->sym[k - 1U];
        r->sym[k - 1U] = t;
        --k;
    }
    uha_ppm_tick(z);
}

static uha_t32 *uha_t32_find(uha_ppm *z, uint32_t base, uint32_t ctx)
{
    uint32_t k;
    for (k = 0U; k < 8U; ++k) {
        uha_t32 *r = &z->t32[base + k * 0x8000U];
        if (r->esc == 0U) return NULL;
        if (r->ctx == ctx) return r;
    }
    return NULL;
}

/* esc + cnt[0] + the following counts up to the first zero. */
static uint32_t uha_t32_n4(const uha_t32 *r, uint32_t *leading)
{
    uint32_t n4 = (uint32_t)r->esc + r->cnt[0], i = 1U;
    while (i < 13U && r->cnt[i] != 0U) n4 += r->cnt[i++];
    if (leading) *leading = r->cnt[0] ? i : 0U;
    return n4;
}

/* k20: the slot the order-2 stage found (8 = its escape), or UHA_NONE. */
static void uha_t20_update(uha_ppm *z, uha_t20 *r, uint32_t s, uint32_t k20)
{
    uint32_t k;
    if (r->esc == 0U) {
        xx_mem_zero(r, sizeof(*r));
        r->esc = 3U;
        r->cnt[0] = 3U;
        r->sym[0] = (uint8_t)s;
        r->total = 6U;
        return;
    }
    if (k20 == UHA_NONE) {
        for (k = 0U; k < 8U; ++k)
            if (r->sym[k] == s) break;
    } else {
        k = k20;
    }
    if (z->p20) {
        uint32_t n;
        if (k < 8U) {
            z->psp = z->plit = false;
            n = r->cnt[k];
        } else {
            n = r->esc;
        }
        z->cc += uha_cost_of(&z->rc, n, z->tot2);
    }
    if (r->total > uha_limit20[r->esc]) {
        uint32_t sum;
        int i;
        r->esc = (uint8_t)((r->esc + 1U) >> 1);
        sum = r->esc;
        for (i = 0; i < 8; ++i) {
            r->cnt[i] = (uint8_t)((r->cnt[i] + 1U) >> 1);
            sum += r->cnt[i];
        }
        r->total = (uint8_t)sum;
    }
    r->total = (uint8_t)(r->total + 4U);
    if (k < 8U) {
        z->miss2 = (3U * z->miss2) >> 2;
        r->miss >>= 1;
        r->cnt[k] = (uint8_t)(r->cnt[k] + 4U);
        z->n_hit += 5U;
    } else {
        z->miss2 += 1U;
        r->miss = (uint8_t)(r->miss + 1U);
        r->esc = (uint8_t)(r->esc + 4U);
        k = 1U;
        while (r->cnt[k] != 0U && k < 7U) ++k;
        if (r->cnt[k] < 12U) {
            r->total = (uint8_t)(r->total + 4U - r->cnt[k]);
            r->cnt[k] = 4U;
            r->sym[k] = (uint8_t)s;
        }
    }
    while (k > 0U && r->cnt[k] >= r->cnt[k - 1U]) {
        uint8_t t = r->cnt[k];
        r->cnt[k] = r->cnt[k - 1U];
        r->cnt[k - 1U] = t;
        t = r->sym[k];
        r->sym[k] = r->sym[k - 1U];
        r->sym[k - 1U] = t;
        --k;
    }
    uha_ppm_tick(z);
}

/* --------------------------------------------------------- symbol step -- */

static void uha_ppm_defer(uha_ppm *z, uint32_t ctx, uint32_t s, uint32_t fb)
{
    if (z->ndeferred >= 8U) {
        z->rc.bad = true;
        return;
    }
    z->deferred[z->ndeferred].ctx = (uint16_t)ctx;
    z->deferred[z->ndeferred].fb = (uint16_t)fb;
    z->deferred[z->ndeferred].sym = (uint8_t)s;
    ++z->ndeferred;
}

static uint32_t uha_avg(uint32_t v)
{
    return (uint32_t)(((uint64_t)v * 31U) >> 5);
}

/* The three-mode literal coder; context updates are deferred. */
static uint32_t uha_ppm_lit(uha_ppm *z, uint32_t ctx, uint32_t fb, const uha_xset *x)
{
    uha_model *m = &z->m;
    uint32_t i = fb == 0x2FFU ? 1U : 0U, s, c;
    z->ri = (z->ri + 1U) & 0xFFU;
    z->rsum -= z->ring[z->ri];
    if (z->rsum < 0x6D4250U || z->rsum >= 0xFEFF01U) {
        s = uha_decode(m, ctx, fb, x, &c);
        if (z->plit) z->lc += c;
    } else if (z->rsum >= 0x91ADC0U) {
        s = uha_uni(&z->rc, 256U);
        if (z->plit) z->lc += 0x9240U;
        c = uha_price(m, ctx, s, fb, x);
    } else {
        uint32_t fb0 = 0x300U + i, c0, ca;
        if (z->avg0[i] >= z->avgc[i]) {
            s = uha_decode(m, ctx, fb, x, &ca);
            if (z->plit) z->lc += ca;
            c0 = uha_price(m, 0x200U, s, fb0, x);
        } else {
            s = uha_decode(m, 0x200U, fb0, x, &c0);
            if (z->plit) z->lc += c0;
            ca = uha_price(m, ctx, s, fb, x);
        }
        uha_ppm_defer(z, 0x200U, s, fb0);
        z->rsum += c0;
        z->ring[z->ri] = c0;
        z->avg0[i] = uha_avg(z->avg0[i]) + c0;
        uha_ppm_defer(z, ctx, s, fb);
        z->avgc[i] = uha_avg(z->avgc[i]) + ca;
        return s;
    }
    uha_ppm_defer(z, ctx, s, fb);
    z->ring[z->ri] = c;
    z->rsum += c;
    z->avg0[i] = uha_avg(z->avg0[i]) + c;
    z->avgc[i] = uha_avg(z->avgc[i]) + c;
    return s;
}

static void uha_ppm_price_defer(uha_ppm *z, uint32_t ctx, uint32_t fb, uint32_t s, const uha_xset *x)
{
    uint32_t c = uha_price(&z->m, ctx, s, fb, x);
    uint32_t i = fb == 0x2FFU ? 1U : 0U;
    uha_ppm_defer(z, ctx, s, fb);
    z->avg0[i] = uha_avg(z->avg0[i]) + c;
    z->avgc[i] = uha_avg(z->avgc[i]) + c;
}

/* Order-2 stage. Returns the symbol or UHA_NONE; *k20 = slot, 8 after an
 * escape, UHA_NONE when the stage did not code. */
static uint32_t uha_stage_o2(uha_ppm *z, const uha_t20 *r, uha_xset *x, bool shadow, bool bypass, uint32_t *k20)
{
    uha_rc *rc = &z->rc;
    uint32_t esc = r->esc, nsym = 0U, tot2, inactive = 0U, i, t, v, lo, dd, sym = UHA_NONE;
    uha_pair *pair = NULL;
    *k20 = UHA_NONE;
    z->upd20 = !(z->miss2 != 0U && r->miss != 0U && (z->gain >= 0xFFFFU || z->a1[z->i1] > 0x3FEU));
    if (!z->upd20 || esc == 0U) return UHA_NONE;
    while (nsym < 8U && r->cnt[nsym] != 0U) ++nsym;
    tot2 = r->total;
    if (x->n) {
        for (i = 0U; i < nsym; ++i)
            if (uha_xhas(x, r->sym[i])) {
                inactive |= 1U << i;
                tot2 = (tot2 - r->cnt[i]) & 0xFFU;
            }
    }
    z->tot2 = tot2;
    if (!(4U * tot2 > 5U * esc && 4U * r->miss + z->miss2 < 0x10U)) return UHA_NONE;
    z->p20 = shadow;
    if (bypass) return UHA_NONE;
    if (esc == 3U && r->cnt[0] < 0x10U && r->cnt[1] == 0U && r->cnt[2] == 0U && r->cnt[3] == 0U) {
        if (uha_pair_bit(z, &z->pd[r->cnt[0] >> 2])) {
            if (r->cnt[0] > tot2 / 4U) z->boost += 1U;
            *k20 = 0U;
            return r->sym[0];
        }
        if (!uha_xadd(x, r->sym[0])) rc->bad = true;
        *k20 = 8U;
        return UHA_NONE;
    }
    dd = (tot2 - esc) & 0xFFU;
    if (nsym <= 4U && dd < 0x10U) {
        if (nsym < 1U) {
            rc->bad = true;
            return UHA_NONE;
        }
        pair = &z->pc[(dd & 0x0CU) + nsym - 1U];
        t = uha_see_total(z, pair, dd);
    } else {
        t = tot2;
    }
    v = uha_freq(rc, t);
    lo = 0U;
    *k20 = 8U;
    for (i = 0U; i < 8U; ++i) {
        uint32_t c = r->cnt[i];
        if (c == 0U) break;
        if (inactive & (1U << i)) continue;
        if (v < lo + c) {
            uha_narrow(rc, lo, lo + c);
            sym = r->sym[i];
            *k20 = i;
            if (4U * c >= t) z->boost = 1U + (t > 0x10U ? 1U : 0U);
            break;
        }
        if (!uha_xadd(x, r->sym[i])) rc->bad = true;
        lo += c;
    }
    if (*k20 == 8U) uha_narrow(rc, lo, t); /* lo < t is checked there */
    if (pair) uha_pair_update(pair, *k20 != 8U);
    return sym;
}

static uint32_t uha_stage_sparse(uha_ppm *z, const uha_sparse_pick *pick, uha_xset *x, bool shadow, bool bypass, uint32_t sym)
{
    uha_rc *rc = &z->rc;
    uint32_t n0, n1, v;
    z->updsp = sym == UHA_NONE && z->mode == 1U;
    if (sym != UHA_NONE || pick->table < 0) return sym;
    z->sp_use >>= 2;
    if (uha_xhas(x, pick->sym)) {
        if (pick->miss > 3U || (pick->hit >> 6) > pick->miss) z->updsp = false;
        return UHA_NONE;
    }
    z->psp = shadow;
    if (bypass) return UHA_NONE;
    if (pick->pair) {
        n0 = pick->pair->first;
        n1 = pick->pair->second;
    } else {
        n0 = pick->hit;
        n1 = pick->miss;
    }
    v = uha_freq(rc, n0 + n1);
    if (rc->bad) return UHA_NONE;
    if (v < n0) {
        uha_narrow(rc, 0U, n0);
        if (z->sp7) {
            z->a1[z->i1] += z->gain;
            z->a2[z->i2] += z->gain;
            z->gain = 2U * z->gain > 0xFFFFU ? 0xFFFFU : 2U * z->gain;
        }
        return pick->sym;
    }
    uha_narrow(rc, n0, n0 + n1);
    if (!uha_xadd(x, pick->sym)) rc->bad = true;
    if (z->sp7) {
        z->a1[z->i1] >>= 1;
        z->a2[z->i2] >>= 1;
        z->gain = (z->gain >> 1) + 0xFFU;
    }
    return UHA_NONE;
}

static void uha_xmap(const uha_xset *x, uha_xset *out, uint32_t bl, bool flip)
{
    uint32_t i;
    out->n = x->n;
    for (i = 0U; i < x->n; ++i) out->s[i] = (uint8_t)(flip ? bl - x->s[i] : x->s[i] - bl);
}

static bool uha_ppm_symbol(uha_ppm *z, uha_sink *o)
{
    static const uha_t20 empty20 = {0, {0}, {0}, 0, 0, 0};
    uha_rc *rc = &z->rc;
    const uint32_t pos = z->pos, mask = z->mask, mode = z->mode, h1 = z->h1, per = z->per, per2 = z->per2, type = z->type;
    const uint8_t *win = z->win;
    uint32_t ctx, b0, b1, base, sym = UHA_NONE, k4 = UHA_NONE, k20 = UHA_NONE, n4 = 0U, tot4 = 0U, i;
    uha_t20 *r2w;
    const uha_t20 *r2;
    uha_t32 *r;
    uha_sparse_pick pick;
    uha_xset x;
    bool res_first, mm_on, shadow, bypass;
    z->used4 = z->p32 = z->p20 = z->psp = z->plit = z->upd20 = z->updsp = z->sp7 = false;
    z->boost = 0U;
    z->cc = z->lc = 0U;
    z->tot2 = 0U;
    z->ndeferred = 0U;
    x.n = 0U;
    pick.table = -1;
    pick.pair = NULL;
    pick.hit = pick.miss = pick.sym = pick.conf = 0U;
    if (z->pm != UHA_NONE) {
        x.s[x.n++] = win[z->pm];
        z->pm = UHA_NONE;
    }
    if (z->wide == 2U) ctx = ((h1 >> 8) & 0xFFU) | ((h1 >> 24) << 8) | (((z->h2 >> 8) & 0xFFU) << 16) | ((z->h2 >> 24) << 24);
    else ctx = h1;
    b0 = ctx & 0xFFU;
    b1 = (ctx >> 8) & 0xFFU;
    r2w = &z->t20[ctx & 0xFFFFU];
    r2 = r2w;
    (void)empty20;
    if (per > 1U || (per2 >= 2U && per2 <= 4U)) {
        z->i1 = per2 > 4U ? per2 : uha_a1base[per2] + z->count % per2;
        z->i2 = per2 > 16U ? per2 : uha_a2base[per2] + z->count % per2;
    }
    if (mode == 1U) res_first = z->res_bias ? (uint64_t)31U * z->avgc[0] < (uint64_t)32U * z->avgc[1] : z->avgc[0] < z->avgc[1];
    else res_first = false;
    mm_on = type != 0U && (per <= 4U || z->a1[z->i1] <= 0x3FEU);
    shadow = res_first && mm_on;
    bypass = shadow && z->mm_avg < z->casc_avg;
    if (mm_on && (z->mm.mctx < 0x203U || z->mm.mctx > 0x2FAU)) return false;

    /* stage 1: the order-4 record */
    base = ((ctx >> 13) ^ ctx) & 0x7FFFU;
    r = uha_t32_find(z, base, ctx);
    if (r) {
        uint32_t esc = r->esc, leading, inactive = UHA_NONE, a, dd, t, v, lo;
        uha_pair *pair = NULL;
        n4 = uha_t32_n4(r, &leading);
        do {
            if (z->sp_use == 0U && z->n_det <= z->n_upd && per > 1U && z->a1[z->i1] > 0x3FEU && z->a2[z->i2] > 0U) break;
            a = r->cs & 0x3FU;
            if (a < 8U && r2->esc != 0U) {
                if (r2->total == 0U) return false;
                if (((0x3E0U - 32U * a) * r2->cnt[0]) / r2->total > ((uint32_t)r->cnt[0] << 10) / n4) break;
            }
            z->used4 = true;
            tot4 = n4;
            if (x.n) {
                for (i = 0U; i < leading; ++i)
                    if (r->sym[i] == x.s[0]) {
                        inactive = i;
                        tot4 -= r->cnt[i];
                        break;
                    }
            }
            if (esc >= tot4) break;
            z->p32 = shadow;
            z->used4 = !bypass;
            if (bypass) break;
            if (esc == 1U && r->cnt[0] < 0x50U && r->cnt[1] == 0U && r->cnt[2] == 0U && r->cnt[3] == 0U) {
                uint32_t pi = uha_detidx[r->cnt[0]] + (ctx & 0xF0U) + (mode == 1U ? (ctx >> 11) & 0x0CU : 4U * uha_ct[b1] + 8U * uha_ct[b0]);
                if (uha_pair_bit(z, &z->pb[pi & 0x1FFU])) {
                    sym = r->sym[0];
                    k4 = 0U;
                } else {
                    if (!uha_xadd(&x, r->sym[0])) return false;
                    k4 = 13U;
                }
                break;
            }
            dd = tot4 - esc;
            if (esc < 0x20U && dd < 0x80U) {
                uint32_t pi = 8U * uha_seed[dd] + uha_seen[esc] +
                              (mode == 1U ? 2U * (ctx & 0xC0U) : 256U * uha_ct[b1] + 128U * uha_ct[b0] + (b0 == 0xDFU ? 512U : 0U));
                pair = &z->pa[pi & 0x3FFU];
                t = uha_see_total(z, pair, dd);
            } else {
                t = tot4;
            }
            v = uha_freq(rc, t);
            lo = 0U;
            k4 = 13U;
            for (i = 0U; i < 13U; ++i) {
                uint32_t c = r->cnt[i];
                if (c == 0U) break;
                if (i == inactive) continue;
                if (v < lo + c) {
                    uha_narrow(rc, lo, lo + c);
                    sym = r->sym[i];
                    k4 = i;
                    break;
                }
                if (!uha_xadd(&x, r->sym[i])) return false;
                lo += c;
            }
            if (k4 == 13U) uha_narrow(rc, lo, t); /* lo < t is checked there */
            if (pair) uha_pair_update(pair, k4 != 13U);
        } while (0);
        if (rc->bad) return false;
    }

    /* the middle stages: sparse predictor and order-2 record */
    if (sym == UHA_NONE) {
        if (mode == 1U) uha_sparse_eval(z, &pick);
        if (pick.table >= 0) z->sp_use += 2U;
        if (pick.table >= 0 && (3U * pick.hit >= 5U * pick.miss || (pick.conf & 0x7FU) > 2U)) {
            sym = uha_stage_sparse(z, &pick, &x, shadow, bypass, sym);
            if (sym == UHA_NONE && !rc->bad) sym = uha_stage_o2(z, r2, &x, shadow, bypass, &k20);
        } else {
            sym = uha_stage_o2(z, r2, &x, shadow, bypass, &k20);
            if (!rc->bad) sym = uha_stage_sparse(z, &pick, &x, shadow, bypass, sym);
        }
        if (rc->bad) return false;
    }

    /* stage 4: frequency contexts */
    if (sym == UHA_NONE) {
        uint32_t bl, o1, cx, fbr = 0x302U, s;
        bool flip = false;
        uha_xset xr;
        z->plit = shadow;
        if (mode == 1U && per > 1U && z->a1[z->i1] != 0U) {
            bl = win[(pos - per) & mask];
            o1 = 0x100U + bl;
            cx = bl == win[(pos - 2U * per) & mask] ? 0x202U : 0x201U;
        } else {
            bl = b0;
            o1 = bl + ((mode == 0U && uha_ct[b1] != 0U) ? 0x100U : 0U);
            cx = b0 == b1 ? 0x202U : 0x201U;
        }
        if (mm_on) {
            cx = z->mm.mctx;
            fbr = 0x302U + type;
            bl = z->mm.pred;
            flip = z->mm.flip;
        }
        if (!res_first) {
            s = uha_ppm_lit(z, o1, 0x2FFU, &x);
            if (mode == 1U) {
                uha_xmap(&x, &xr, bl, flip);
                uha_ppm_price_defer(z, cx, fbr, (flip ? bl - s : s - bl) & 0xFFU, &xr);
            }
        } else {
            uint32_t res;
            uha_xmap(&x, &xr, bl, flip);
            res = uha_ppm_lit(z, cx, fbr, &xr);
            s = (flip ? bl - res : res + bl) & 0xFFU;
            uha_ppm_price_defer(z, o1, 0x2FFU, s, &x);
        }
        if (rc->bad) return false;
        sym = s;
    }

    /* after the symbol is known */
    uha_t32_update(z, r, base, ctx, sym, k4, n4, tot4);
    if (z->upd20) uha_t20_update(z, r2w, sym, k20);
    if (z->updsp) uha_sparse_update(z, sym, &pick);
    if (shadow) {
        uint32_t res = (z->mm.flip ? z->mm.pred - sym : sym - z->mm.pred) & 0xFFU;
        uint32_t c = uha_price(&z->m, z->mm.mctx, res, 0x302U + type, NULL);
        z->mm_avg = uha_avg(z->mm_avg) + c;
        if (z->plit) z->cc += z->lc;
        z->casc_avg = uha_avg(z->casc_avg) + z->cc;
    }
    for (i = z->ndeferred; i > 0U; --i) uha_update(&z->m, z->deferred[i - 1U].ctx, z->deferred[i - 1U].sym, z->deferred[i - 1U].fb);
    if (rc->bad) return false;
    return uha_ppm_put(z, o, sym, true);
}

/* ---------------------------------------------- end of the text part -- */

/* The window holds the coded symbols (dictionary codes) of the text part; it
 * is rewritten to hold the expanded text, and the match tables and order-4
 * records are primed from it, so that the general part can refer to it. */
static bool uha_ppm_end_text(uha_ppm *z, uha_sink *o)
{
    const uint32_t mask = z->mask;
    uint8_t *win = z->win;
    uint8_t saved[256];
    uint32_t keep_upd = z->n_upd, keep_hit = z->n_hit, keep_det = z->n_det;
    uint32_t pos = z->pos, half = (mask + 1U - 0x140U) >> 1, dst0 = (pos + 0x140U) & mask, dst = dst0, src, ts = 0U, lead = 0U, length, i;
    bool stop = false;
    for (i = 0U; i < 256U; ++i) saved[i] = win[(pos + i) & mask];
    src = half > z->count ? 0U : (dst0 + half) & mask;
    while (src != pos && !stop) {
        uint8_t d = (uint8_t)(win[src] ^ 0xFFU);
        uint8_t one;
        const uint8_t *bytes = &one;
        uint32_t nbytes = 1U, k;
        const uint32_t cur = src; /* the stop test compares with the symbol just read */
        bool capital = false;
        src = (src + 1U) & mask;
        if (ts == 1U) {
            ts = 0U;
            if (d < 0xA6U || d > 0xB0U || lead < 0xA6U || lead > 0xAFU) return false;
            one = uha_esc[(lead - 0xA6U) * 11U + (d - 0xA6U)];
        } else if (d < 0x80U && ts == 0U) {
            one = d;
        } else {
            uint32_t cls = uha_class[d];
            if (cls == 200U) {
                one = (uint8_t)(d - ts);
                ts = 0U;
            } else if (cls == 100U) {
                lead = d;
                ts = 1U;
                nbytes = 0U;
            } else if (cls == 99U) {
                ts = 0x20U;
                nbytes = 0U;
            } else {
                bytes = uha_word_bytes + uha_word_off[cls];
                nbytes = uha_word_len[cls];
                if (ts != 0U) {
                    if (nbytes < 2U) return false;
                    ts = 0U;
                    capital = true;
                }
            }
        }
        if (nbytes == 0U) {
            if (dst == cur) stop = true;
            continue;
        }
        for (k = 0U; k < nbytes; ++k) {
            uint8_t b = bytes[k];
            if (capital && k == 0U) b = (uint8_t)(b - 0x20U);
            win[dst] = (uint8_t)(b ^ 0xFFU);
            dst = (dst + 1U) & mask;
            if (capital && k == 0U) continue;
            if (dst == cur) {
                stop = true;
                break;
            }
        }
    }
    z->ts = 0U;
    pos = z->pos = dst;
    for (i = 0U; i < 256U; ++i) win[(pos + i) & mask] = saved[i];
    for (i = 1U; i <= 0x40U; ++i) win[(dst0 - i) & mask] = 0U;
    uha_age_t32(z);
    uha_age_t20(z);
    xx_mem_set(z->ta_pos, 0xFF, UHA_PPM_HASH * sizeof(uint32_t));
    xx_mem_set(z->ta_ctx, 0xFF, UHA_PPM_HASH * sizeof(uint32_t));
    xx_mem_set(z->tb_new, 0xFF, UHA_PPM_HASH * sizeof(uint32_t));
    xx_mem_set(z->tb_old, 0xFF, UHA_PPM_HASH * sizeof(uint32_t));
    z->h1 = z->h2 = z->h3 = 0U;
    length = (pos - dst0) & mask;
    z->used4 = z->p32 = false;
    for (i = 0U; i < length; ++i) {
        const uint32_t p = (dst0 + i) & mask, h1 = z->h1, h2 = z->h2, h3 = z->h3;
        const uint32_t ia = ((h1 >> 13) ^ h1) & (UHA_PPM_HASH - 1U);
        const uint32_t ib = ((((h1 >> 15) ^ h1) << 4) ^ (((h2 >> 15) ^ h2) << 6) ^ ((h3 >> 15) ^ h3)) & (UHA_PPM_HASH - 1U);
        const uint32_t s = win[p];
        z->tb_old[ib] = z->tb_new[ib];
        z->tb_new[ib] = p;
        z->ta_pos[ia] = p;
        z->ta_ctx[ia] = h1;
        if (length <= 0x8000U || length - i <= 0x8000U) {
            uint32_t base = ((h1 >> 13) ^ h1) & 0x7FFFU;
            uha_t32 *r = uha_t32_find(z, base, h1);
            uha_t32_update(z, r, base, h1, s, UHA_NONE, r ? uha_t32_n4(r, NULL) : 0U, 0U);
        }
        uha_ppm_push(z, s);
    }
    z->n_upd = keep_upd;
    z->n_hit = keep_hit;
    z->n_det = keep_det;
    for (i = 0x2FBU; i <= 0x2FEU; ++i) uha_ctx_clear(&z->m.c[i]);
    z->block_end = o->pos;
    z->text_end = SIZE_MAX;
    z->mode = 1U;
    return !z->rc.bad;
}

static bool uha_ppm_run(uha_ppm *z, uha_sink *o, size_t until)
{
    uha_rc *rc = &z->rc;
    uint32_t work = 0U;
    if (!z->started) {
        z->started = true;
        z->mode = uha_uni(rc, 2U);
        if (z->mode == 0U) {
            uint64_t n = 0U;
            uint32_t k = 0U;
            do {
                if (k >= 3U) return uha_fail(o, "UHARC PPM data is damaged");
                n += (uint64_t)uha_uni(rc, 0x800U) << (11U * k);
                ++k;
            } while (uha_uni(rc, 2U) != 0U && !rc->bad);
            if (rc->bad) return uha_fail(o, "UHARC PPM data is damaged");
            z->text_end = z->plain_from = n > (uint64_t)o->limit ? o->limit : (size_t)n;
            if (n > (uint64_t)o->limit) z->text_end = SIZE_MAX; /* never reached: the whole stream is text */
        } else {
            z->text_end = SIZE_MAX;
            z->plain_from = 0U;
        }
    }
    while (o->pos < until) {
        const size_t before = o->pos;
        int matched;
        /* The caller polls for cancellation between calls: return after a bounded amount of work even when
         * `until` is not reached. */
        if (++work > UHA_PPM_CALL_WORK) return true;
        if (o->pos >= z->text_end && !uha_ppm_end_text(z, o)) return uha_fail(o, "UHARC PPM data is damaged");
        if (o->pos >= z->block_end) {
            if (!uha_ppm_block_start(z, o)) return uha_fail(o, "UHARC PPM data is damaged (block structure)");
            work += 0x4000U;
        }
        matched = uha_ppm_match(z, o);
        if (matched < 0 || (matched == 0 && !uha_ppm_symbol(z, o)) || rc->bad) return uha_fail(o, "UHARC PPM data is damaged");
        if (o->pos != before) z->idle = 0U;
        else if (++z->idle > UHA_PPM_IDLE_MAX) return uha_fail(o, "UHARC PPM data is damaged (no output)");
    }
    return true;
}
