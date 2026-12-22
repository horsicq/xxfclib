/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * UHARC 0.4: the residual predictors for multimedia data (block types 1..9,
 * shared by ALZ and PPM) and the ALZ decoder (methods 40..87).
 * Included by xx_uharc.c after xx_uharc_codec.inc.
 */

/* ------------------------------------------------ multimedia predictor -- */

typedef struct uha_chan {
    int32_t h[5];
    int32_t w[5];
    int32_t last, diff;
    uint32_t acc[11];
    int32_t ea, eb, ea0, eb0;
    uint32_t n;
    uint32_t c1, c2, c3;
} uha_chan;

typedef struct uha_sound {
    uha_chan ch[4];
    bool chflip[4];
    uint32_t sel, lag_a, lag_b;
    int32_t s1, s2;
    int32_t d[128];
    uint32_t lagscore[128];
    int32_t p[6];
    uint8_t er[6][256];
    int32_t es[6];
    int32_t g, g2, p0;
} uha_sound;

typedef struct uha_mm {
    uint32_t type;
    uint32_t off;  /* subtracted from the context numbers (0 for ALZ, 0xFE for PPM) */
    uint32_t pred; /* predicted byte */
    uint32_t mctx; /* context of the next residual */
    uint32_t chan;
    bool flip;
    bool exact, savedflip;
    uint32_t phase, streak;
    uint32_t guess[6], hits[6];
    uha_sound snd;
} uha_mm;

static const uint8_t uha_mm_period[10] = {1, 1, 2, 3, 4, 1, 1, 2, 2, 4};
static const uint16_t uha_mm_start[10] = {0, 0x301, 0x321, 0x341, 0x3A1, 0x3E1, 0x3E5, 0x3E9, 0x3F1, 0x3F4};
static const uint8_t uha_mm_shift[10] = {0, 0, 8, 16, 24, 0, 0, 0, 0, 0};
static const uint8_t uha_mm_lagmask[6] = {127, 127, 127, 127, 7, 3};

/* a - b in 32-bit two's complement (the predictions are not bounded). */
static int32_t uha_sub(int32_t a, int32_t b)
{
    return (int32_t)((uint32_t)a - (uint32_t)b);
}

static int32_t uha_s8(int32_t x)
{
    return (int32_t)(int8_t)(uint8_t)((uint32_t)x & 0xFFU);
}

/* Absolute value of x taken as a 12-bit two's complement number. */
static uint32_t uha_ab(int32_t x)
{
    uint32_t v = (uint32_t)x & 0xFFFU;
    return v >= 0x800U ? 0x1000U - v : v;
}

static uint32_t uha_fold(uint32_t r)
{
    return r < 256U - r ? r : 256U - r;
}

static void uha_mm_begin(uha_mm *mm, uint32_t type)
{
    mm->type = type;
    mm->mctx = type ? uha_mm_start[type] - mm->off : 0U;
    mm->pred = 0U;
    mm->flip = false;
    mm->chan = 0U;
    if (type >= 5U) {
        int i;
        xx_mem_zero(&mm->snd, sizeof(mm->snd));
        mm->snd.lag_b = 2U;
        for (i = 0; i < 4; ++i) mm->snd.ch[i].c1 = mm->snd.ch[i].c2 = mm->snd.ch[i].c3 = UHA_NONE;
    }
}

static void uha_chan_trial(uha_chan *r, int32_t e, int32_t x)
{
    int i;
    r->acc[0] += uha_ab(e);
    for (i = 0; i < 4; ++i) {
        r->acc[1 + 2 * i] += uha_ab(e - r->h[i]);
        r->acc[2 + 2 * i] += uha_ab(e + r->h[i]);
    }
    r->acc[9] += uha_ab(e - x);
    r->acc[10] += uha_ab(e + x);
}

static void uha_chan_weights(uha_chan *r)
{
    int index = 0, i, k;
    int32_t guard;
    for (i = 1; i < 11; ++i)
        if (r->acc[i] < r->acc[index]) index = i;
    for (i = 0; i < 11; ++i) r->acc[i] = 0U;
    if (index == 0) return;
    k = (index - 1) >> 1;
    guard = k == 4 ? r->w[3] : r->w[k];
    if (index & 1) {
        if (guard > -32) r->w[k] -= 1;
    } else {
        if (guard < 32) r->w[k] += 1;
    }
}

/* Weighted prediction, divided by 16 rounding toward zero. The sum is formed
 * in 64 bits: w[4] is not bounded by its own guard. */
static int32_t uha_chan_predict(const uha_chan *r, int32_t last_term)
{
    int64_t sum = (int64_t)r->w[0] * r->h[0] + 16 * (int64_t)r->last + (int64_t)r->w[1] * r->h[1] + (int64_t)r->w[2] * r->h[2] + (int64_t)r->w[3] * r->h[3] +
                  (int64_t)r->w[4] * last_term;
    return (int32_t)(uint32_t)(uint64_t)(sum / 16);
}

/* Types 5 and 6: one 8-bit channel. cnt = bytes before this one. */
static void uha_snd56_update(uha_mm *mm, uint32_t b, uint32_t res, uint32_t cnt)
{
    uha_sound *s = &mm->snd;
    uha_chan *r = &s->ch[0];
    int32_t v = mm->type == 5U ? (int32_t)b - 0x80 : uha_s8((int32_t)b);
    int32_t dv = v - s->s1;
    int32_t e = uha_s8(uha_sub(s->p[3], v)) * 16;
    int32_t errs[6];
    int k, best_k = 0;
    uha_chan_trial(r, e, r->h[4]);
    r->n += 1U;
    r->diff = uha_s8(v - r->last);
    r->last = v;
    if ((r->n & 15U) == 0U) uha_chan_weights(r);
    s->d[cnt & 127U] = dv;
    if ((cnt & uha_mm_lagmask[s->sel]) == 0U) {
        uint32_t best = 0xFFFFU, lag;
        int32_t d0 = s->d[cnt & 127U], d1 = s->d[(cnt - 1U) & 127U], d2 = s->d[(cnt - 2U) & 127U];
        s->lag_a = s->lag_b = 2U;
        for (lag = 2U; lag < 0x7CU; ++lag) {
            uint32_t sum = uha_ab(d1 - s->d[(cnt - 1U - lag) & 127U]) + uha_ab(d0 - s->d[(cnt - lag) & 127U]) + uha_ab(d2 - s->d[(cnt - 2U - lag) & 127U]);
            s->lagscore[lag] = ((s->lagscore[lag] * 13U) >> 4) + sum;
            if (s->lagscore[lag] < s->lagscore[s->lag_a]) s->lag_a = lag;
            if (sum < best) {
                best = sum;
                s->lag_b = lag;
            }
        }
    }
    errs[0] = v - s->p[0];
    errs[1] = v - s->p[1];
    errs[2] = v - s->p[2];
    errs[3] = uha_sub(v, s->p[3]);
    errs[4] = dv - s->p[4];
    errs[5] = dv - s->p[5];
    for (k = 0; k < 6; ++k) {
        uint8_t q = uha_errq[(uint32_t)errs[k] & 0x1FFU];
        s->es[k] += (int32_t)q - (int32_t)s->er[k][cnt & 255U];
        s->er[k][cnt & 255U] = q;
    }
    for (k = 1; k < 6; ++k)
        if (s->es[k] < s->es[best_k]) best_k = k;
    s->sel = (uint32_t)best_k;
    s->s2 = s->s1;
    s->s1 = v;
    r->c1 = (r->c1 << 8) + res;
    r->c2 = (r->c2 << 8) + (uha_fold(res) >> 2);
    r->c3 = (r->c3 << 8) + (uha_fold(res) >> 4);
}

/* cnt = bytes including this one. */
static void uha_snd56_predict(uha_mm *mm, uint32_t cnt)
{
    uha_sound *s = &mm->snd;
    uha_chan *r = &s->ch[0];
    int32_t dl = s->d[(cnt - s->lag_a) & 127U], x;
    s->p[0] = 0;
    s->p[1] = s->s1;
    s->p[2] = 2 * s->s1 - s->s2;
    r->h[4] = dl;
    r->h[3] = r->h[2];
    r->h[2] = r->h[1];
    r->h[1] = r->diff - r->h[0];
    r->h[0] = r->diff;
    s->p[3] = uha_chan_predict(r, r->h[4]);
    s->p[4] = dl;
    s->p[5] = s->d[(cnt - s->lag_b) & 127U];
    x = s->p[s->sel];
    if (s->sel >= 4U) x += s->s1;
    mm->pred = ((uint32_t)x + (mm->type == 5U ? 0x80U : 0U)) & 0xFFU;
    mm->mctx = (mm->type == 5U ? 0x3E1U : 0x3E5U) - mm->off + (r->c1 == 0U ? 1U : r->c2 == 0U ? 2U : r->c3 == 0U ? 3U : 0U);
}

/* Types 7, 8, 9: byte lanes, each with its own channel record. */
static void uha_snd789_update(uha_mm *mm, uint32_t b, uint32_t res)
{
    uha_sound *s = &mm->snd;
    uha_chan *r = &s->ch[mm->chan & 3U];
    int32_t v = mm->type == 7U ? (int32_t)b - 0x80 : uha_s8((int32_t)b);
    int32_t e = uha_s8(uha_sub(s->p0, v)) * 16;
    s->chflip[mm->chan & 3U] = mm->flip;
    uha_chan_trial(r, e, s->g);
    r->ea += uha_qe[(uint32_t)uha_sub(s->p0, v) & 0xFFU];
    r->eb += uha_qe[(uint32_t)(r->last - v) & 0xFFU];
    r->diff = uha_s8(v - r->last);
    s->g = r->diff;
    r->n += 1U;
    r->last = v;
    if ((r->n & 15U) == 0U) {
        uha_chan_weights(r);
        if ((r->n & 255U) == 0U) {
            r->ea -= r->ea0;
            r->ea0 = r->ea;
            r->eb -= r->eb0;
            r->eb0 = r->eb;
        }
    }
    if (mm->type == 9U) {
        int32_t t = s->g;
        s->g = s->g2;
        s->g2 = t;
    }
    r->c1 = (r->c1 << 8) + res;
    if (mm->type == 7U) {
        r->c2 = (r->c2 << 8) + (uha_fold(res) >> 3);
        r->c3 = (r->c3 << 8) + (uha_fold(res) >> 6);
    }
}

static void uha_snd789_predict(uha_mm *mm)
{
    uha_sound *s = &mm->snd;
    uint32_t chan = mm->chan & 3U;
    uha_chan *r = &s->ch[chan];
    int32_t x;
    r->h[3] = r->h[2];
    r->h[2] = r->h[1];
    r->h[1] = r->diff - r->h[0];
    r->h[0] = r->diff;
    s->p0 = uha_chan_predict(r, s->g);
    x = r->ea > r->eb ? r->last : s->p0;
    mm->pred = ((uint32_t)x + (mm->type == 7U ? 0x80U : 0U)) & 0xFFU;
    mm->flip = s->chflip[chan];
    if (mm->type == 7U) mm->mctx = 0x3E9U - mm->off + chan + (r->c1 == 0U ? 2U : r->c2 == 0U ? 4U : r->c3 == 0U ? 6U : 0U);
    else if (mm->type == 8U) mm->mctx = 0x3F1U - mm->off + (r->c1 == 0U ? 2U : chan);
    else mm->mctx = 0x3F4U - mm->off + (r->c1 == 0U ? 4U : chan);
}

/* Before the byte enters the history. hist and count are those before it.
 * Only for type != 0. */
static void uha_mm_before(uha_mm *mm, uint32_t b, uint32_t hist, uint32_t count)
{
    uint32_t res = (b - mm->pred) & 255U;
    if (mm->flip) res = (0U - res) & 255U;
    if (res >= 0x80U) mm->flip = !mm->flip;
    switch (mm->type) {
        case 1: mm->mctx = 0x301U - mm->off + 16U * uha_t1[(mm->mctx + mm->off - 0x301U) & 15U] + uha_q16[res]; break;
        case 2: mm->mctx = 0x321U - mm->off + 16U * mm->chan + uha_q16[res]; break;
        case 3:
            if (mm->exact) {
                mm->flip = mm->savedflip;
                res = (b - ((hist >> 16) & 0xFFU)) & 255U;
                if (mm->flip) res = (0U - res) & 255U;
                if (res >= 0x80U) mm->flip = !mm->flip;
            }
            if (b == mm->guess[mm->phase]) mm->hits[mm->phase] += 1U;
            else mm->hits[mm->phase] >>= 1;
            mm->mctx = 0x341U - mm->off + 32U * mm->chan + uha_q32[res];
            break;
        case 4: mm->mctx = 0x3A1U - mm->off + 16U * mm->chan + uha_q16[res]; break;
        case 5:
        case 6: uha_snd56_update(mm, b, res, count); break;
        default: uha_snd789_update(mm, b, res); break;
    }
}

/* After the byte entered the history. hist and count include it. */
static void uha_mm_after(uha_mm *mm, uint32_t hist, uint32_t count)
{
    uint32_t type = mm->type, oldchan = mm->chan;
    mm->chan = count % uha_mm_period[type];
    mm->pred = (hist >> uha_mm_shift[type]) & 0xFFU;
    if (type == 3U) {
        uint32_t phase = count % 6U;
        bool big = mm->hits[phase] > 8U;
        mm->phase = phase;
        mm->guess[phase] = ((hist & 0xFFU) - (hist >> 24) + mm->pred) & 255U;
        mm->exact = big && mm->streak < 5U;
        if (mm->exact) {
            mm->savedflip = mm->flip;
            mm->flip = false;
            mm->mctx = 0x351U - mm->off + 32U * oldchan;
            mm->pred = mm->guess[phase];
        }
        mm->streak = big ? mm->streak + 1U : 0U;
    } else if (type >= 7U) {
        uha_snd789_predict(mm);
    } else if (type >= 5U) {
        uha_snd56_predict(mm, count);
    }
}

/* ----------------------------------------------------------------- ALZ -- */

#define UHA_ALZ_CONTEXTS 0x411U

typedef struct uha_alz {
    uha_rc rc;
    uha_model m;
    uint8_t *win;
    uint32_t ws, mask, pos;
    uint32_t hist;
    uint32_t cont, tstate;
    uint32_t excl; /* one excluded byte value, or UHA_NONE */
    uint32_t hd[12];
    uint16_t rec[66][5];
    uint8_t *tokpred;  /* 0x10000 */
    uint32_t pp;
    uint8_t *lp, *lc;  /* 0x20000 each */
    uint32_t dbit;
    bool o1alt;
    size_t blockend;
    size_t bj;
    const uint32_t *bounds;
    size_t nfiles;
    uint32_t ring[256];
    uint32_t ri, rsum, ca, cb;
    uha_mm mm;
} uha_alz;

static void uha_alz_free(uha_alz *z)
{
    if (!z) return;
    xx_mem_free(z->m.c);
    xx_mem_free(z->win);
    xx_mem_free(z->tokpred);
    xx_mem_free(z->lp);
    xx_mem_free(z->lc);
    xx_mem_free(z);
}

static uint64_t uha_alz_memory(uint32_t wbits)
{
    return ((uint64_t)1 << wbits) + 0x10000U + 0x40000U + (uint64_t)UHA_ALZ_CONTEXTS * sizeof(uha_ctx) + sizeof(uha_alz);
}

static uha_alz *uha_alz_create(const uint8_t *in, size_t size, uint32_t wbits, const uint32_t *bounds, size_t nfiles)
{
    uha_alz *z = (uha_alz *)xx_mem_calloc(1U, sizeof(*z));
    uint32_t i;
    if (!z) return NULL;
    uha_rc_init(&z->rc, in, size);
    z->win = (uint8_t *)xx_mem_calloc((size_t)1 << wbits, 1U);
    z->tokpred = (uint8_t *)xx_mem_calloc(0x10000U, 1U);
    z->lp = (uint8_t *)xx_mem_calloc(0x20000U, 1U);
    z->lc = (uint8_t *)xx_mem_alloc(0x20000U);
    if (!z->win || !z->tokpred || !z->lp || !z->lc || !uha_model_init(&z->m, &z->rc, UHA_ALZ_CONTEXTS, 0x403U, 0x300U)) {
        uha_alz_free(z);
        return NULL;
    }
    xx_mem_set(z->lc, 0x3F, 0x20000U);
    for (i = 0U; i < UHA_ALZ_CONTEXTS; ++i) {
        z->m.inc[i] = i >= 0x3F9U ? 0x2CU : i >= 0x3F1U ? 0x0AU : 0x21U;
        z->m.inc2[i] = i == 0x300U ? 6U : (i >= 0x3E1U && i <= 0x3F8U) ? 8U : 0x0FU;
    }
    z->ws = (uint32_t)1 << wbits;
    z->mask = z->ws - 1U;
    z->excl = UHA_NONE;
    z->pp = UHA_NONE;
    for (i = 0U; i < 12U; ++i) z->hd[i] = UHA_NONE;
    for (i = 0U; i < 66U; ++i) {
        static const uint16_t a[5] = {1, 66, 88, 111, 199};
        static const uint16_t b[5] = {1, 55, 155, 177, 199};
        xx_mem_copy(z->rec[i], i < 64U ? a : b, sizeof(a));
    }
    z->dbit = 0x800U;
    z->bounds = bounds;
    z->nfiles = nfiles;
    return z;
}

/* Every interval width w becomes (w + 1) >> 1; the first bound stays. */
static void uha_token_rescale(uint16_t *r)
{
    uint32_t b2 = r[0] + ((r[1] - r[0] + 1U) >> 1);
    uint32_t b3 = b2 + ((r[2] - r[1] + 1U) >> 1);
    uint32_t b4 = b3 + ((r[3] - r[2] + 1U) >> 1);
    uint32_t b5 = b4 + ((r[4] - r[3] + 1U) >> 1);
    r[1] = (uint16_t)b2;
    r[2] = (uint16_t)b3;
    r[3] = (uint16_t)b4;
    r[4] = (uint16_t)b5;
}

static void uha_alz_block_type(uha_alz *z)
{
    uint32_t v = uha_uni(&z->rc, 11U);
    if (v == z->mm.type) {
        z->o1alt = false;
        return;
    }
    z->o1alt = v == 10U;
    if (v == 10U) {
        uint32_t c;
        for (c = 0x200U; c < 0x300U; ++c) uha_rescale(&z->m, c);
        v = 0U;
        /* the value 10 while the type is 0 keeps the type; the predictor start below is harmless for type 0 */
    }
    uha_mm_begin(&z->mm, v);
}

static void uha_alz_put(uha_alz *z, uha_sink *o, uint32_t b)
{
    if (z->mm.type) {
        uha_mm_before(&z->mm, b, z->hist, (uint32_t)o->pos);
        z->hist = (z->hist << 8) | b;
        o->buf[o->pos++] = (uint8_t)b;
        uha_mm_after(&z->mm, z->hist, (uint32_t)o->pos);
    } else {
        z->hist = (z->hist << 8) | b;
        o->buf[o->pos++] = (uint8_t)b;
    }
    z->win[z->pos] = (uint8_t)b;
    z->pos = (z->pos + 1U) & z->mask;
}

static bool uha_alz_block_start(uha_alz *z, uha_sink *o)
{
    uint32_t c;
    size_t e;
    for (c = 0U; c <= 0x300U; ++c) uha_ctx_clear(&z->m.c[c]);
    for (c = 0U; c < 66U; ++c) uha_token_rescale(z->rec[c]);
    for (c = 0x301U; c < UHA_ALZ_CONTEXTS; ++c) uha_rescale(&z->m, c);
    for (c = 0U; c < 256U; ++c) z->ring[c] = 0x9240U;
    z->ri = 0xFFU;
    z->rsum = 0x91ADC0U;
    z->ca = z->cb = 0U;
    e = o->limit - z->blockend > 0x20000U ? z->blockend + 0x20000U : o->limit;
    while (z->bj < z->nfiles && z->bounds[z->bj] < e) ++z->bj;
    if (z->bj >= z->nfiles) return false;
    z->blockend = z->bounds[z->bj];
    uha_alz_block_type(z);
    return true;
}

static bool uha_alz_literal(uha_alz *z, uha_sink *o)
{
    uha_model *m = &z->m;
    uint32_t type = z->mm.type, ctx, fb, pred = 0U, sym, byte, c0, c1;
    bool flip = false;
    uha_xset x;
    x.n = 0U;
    if (type == 0U) {
        uint32_t c = z->hist & 0xFFU;
        ctx = z->o1alt ? 0x200U + c : (c & 0xC0U) == ((z->hist >> 8) & 0xC0U) ? 0x100U + c : c;
        fb = 0x403U;
        if (z->excl != UHA_NONE) {
            x.n = 1U;
            x.s[0] = (uint8_t)z->excl;
        }
    } else {
        ctx = z->mm.mctx;
        fb = 0x405U + type;
        pred = z->mm.pred;
        flip = z->mm.flip;
        if (ctx < 0x301U || ctx > 0x3F8U) return false;
        if (z->excl != UHA_NONE) {
            x.n = 1U;
            x.s[0] = (uint8_t)(flip ? pred - z->excl : z->excl - pred);
        }
    }
    z->ri = (z->ri + 1U) & 0xFFU;
    z->rsum -= z->ring[z->ri];
    if (z->rsum < 0x6D4250U || z->rsum >= 0xFEFF01U) {
        sym = uha_decode(m, ctx, fb, &x, &c1);
        byte = (flip ? pred - sym : pred + sym) & 255U;
        z->ring[z->ri] = c1;
        z->rsum += c1;
        z->cb = ((z->cb * 31U) >> 5) + c1;
    } else if (z->rsum >= 0x91ADC0U) {
        sym = uha_uni(&z->rc, 256U);
        c1 = uha_price(m, ctx, sym, fb, &x);
        byte = (flip ? pred - sym : pred + sym) & 255U;
        z->ring[z->ri] = c1;
        z->rsum += c1;
        z->cb = ((z->cb * 31U) >> 5) + c1;
    } else {
        if (z->cb >= z->ca) {
            sym = uha_decode(m, ctx, fb, &x, &c1);
            byte = (flip ? pred - sym : pred + sym) & 255U;
            c0 = uha_price(m, 0x300U, byte, 0x405U, NULL);
            z->ring[z->ri] = c1;
            z->rsum += c1;
        } else {
            byte = uha_decode(m, 0x300U, 0x405U, NULL, &c0);
            z->ring[z->ri] = c0;
            z->rsum += c0;
            sym = (flip ? pred - byte : byte - pred) & 255U;
            c1 = uha_price(m, ctx, sym, fb, &x);
        }
        uha_update(m, 0x300U, byte, 0x405U);
        z->cb = ((z->cb * 31U) >> 5) + c0;
    }
    if (z->rc.bad) return false;
    uha_update(m, ctx, sym, fb);
    z->ca = ((z->ca * 31U) >> 5) + c1;
    z->excl = UHA_NONE;
    uha_alz_put(z, o, byte);
    return true;
}

static bool uha_alz_match(uha_alz *z, uha_sink *o, uint32_t k)
{
    uha_model *m = &z->m;
    uha_rc *rc = &z->rc;
    const uint32_t mask = z->mask;
    uint32_t count = (uint32_t)o->pos, dist, slot, lctx, q = UHA_NONE, sym = UHA_NONE, length, src;
    uha_xset x;
    x.n = 0U;
    z->excl = UHA_NONE;
    if (k == 2U) {
        dist = z->hd[0];
        slot = 0U;
    } else if (k == 3U) {
        uint32_t s = uha_decode(m, 0x3FAU, 0x410U, NULL, NULL);
        if (rc->bad || s >= 12U) return false;
        uha_update(m, 0x3FAU, s, 0x410U);
        dist = z->hd[s];
        slot = s;
    } else {
        uint32_t s = uha_decode(m, 0x3F9U, 0x410U, NULL, NULL);
        if (rc->bad || s >= 44U) return false;
        uha_update(m, 0x3F9U, s, 0x410U);
        dist = uha_dbase[s];
        if (s > 0U) {
            uint32_t n = uha_dcount[s], extra = 0U, bit = 0U;
            bool has_bit = false;
            if (dist > count) return false;
            if (n - 1U > count - dist) n = count - dist + 1U;
            if (n >= 4U) {
                uint32_t v = uha_freq(rc, 0x1000U);
                has_bit = true;
                if (v >= z->dbit) {
                    bit = 1U;
                    uha_narrow(rc, z->dbit, 0x1000U);
                    z->dbit -= z->dbit >> 6;
                } else {
                    uha_narrow(rc, 0U, z->dbit);
                    z->dbit += (0x1000U - z->dbit) >> 6;
                }
                n >>= 1;
            }
            if (n > 0x800U) {
                uint32_t k2 = ((n - 1U) >> 11) + 1U;
                uint32_t v = uha_uni(rc, k2);
                extra = v << 11;
                n = v + 1U == k2 ? n - (v << 11) : 0x800U;
            }
            if (n >= 2U) extra += uha_uni(rc, n);
            if (has_bit) extra = 2U * extra + bit;
            dist += extra;
        }
        slot = 255U;
    }
    if (rc->bad || dist == UHA_NONE || dist == 0U || dist > count || dist > z->ws) return false;
    if (k == 1U) lctx = dist < 0x100U ? 0x3FBU : dist < 0x1000U ? 0x3FCU : dist < 0x10000U ? 0x3FDU : dist < 0x100000U ? 0x3FEU : 0x3FFU;
    else lctx = 0x400U + (z->cont > 0U ? 1U : 0U) + (z->cont > 2U ? 1U : 0U);
    if (lctx <= 0x400U && dist > 1U) {
        uint32_t a = z->win[(z->pos - dist) & mask], b = z->win[(z->pos - dist + 1U) & mask], lc;
        q = 256U * a + b + (lctx == 0x400U ? 0x10000U : 0U);
        lc = z->lc[q];
        if (lc <= 0x32U) {
            uint32_t v = uha_freq(rc, 0x100U);
            if (v < lc) {
                uha_narrow(rc, 0U, lc);
                x.n = 1U;
                x.s[0] = z->lp[q];
            } else {
                uha_narrow(rc, lc, 0x100U);
                sym = z->lp[q];
            }
        }
    }
    if (sym == UHA_NONE) {
        sym = uha_decode(m, lctx, 0x40FU, &x, NULL);
        if (rc->bad) return false;
        uha_update(m, lctx, sym, 0x40FU);
    }
    if (rc->bad || sym >= 24U) return false;
    if (q != UHA_NONE) {
        z->lc[q] = z->lp[q] == sym ? uha_lnext1[z->lc[q] & 63U] : uha_lnext0[z->lc[q] & 63U];
        z->lp[q] = (uint8_t)sym;
    }
    length = uha_lbase[sym];
    if (uha_lextra[sym]) length += uha_uni(rc, uha_lextra[sym]);
    if (rc->bad) return false;
    if (dist > 1U && slot != 0U) {
        uint32_t j = k == 3U ? slot : 11U;
        for (; j > 0U; --j) z->hd[j] = z->hd[j - 1U];
        z->hd[0] = dist;
    }
    z->cont = length == 255U ? z->cont + 1U : 0U;
    if (length > o->limit - o->pos) return false;
    src = (z->pos - dist) & mask;
    while (length--) {
        uha_alz_put(z, o, z->win[src]);
        src = (src + 1U) & mask;
    }
    /* the byte the match did not continue with, read after the copy */
    z->excl = z->cont ? UHA_NONE : z->win[src];
    return true;
}

static bool uha_alz_run(uha_alz *z, uha_sink *o, size_t until)
{
    uha_rc *rc = &z->rc;
    while (o->pos < until) {
        uint32_t model, k, v, t, i;
        uint16_t *r;
        if (o->pos >= z->blockend && !uha_alz_block_start(z, o)) return uha_fail(o, "UHARC ALZ data is damaged");
        model = z->cont == 0U ? z->tstate : 0x40U + (z->cont > 2U ? 1U : 0U);
        if (model <= 0x0FU) {
            z->pp = z->hist & 0xFFFFU;
            if (z->tokpred[z->pp] & 0x38U) model = (z->tokpred[z->pp] >> 3) + 0x20U;
        }
        if (model >= 66U) return uha_fail(o, "UHARC ALZ data is damaged");
        r = z->rec[model];
        for (i = 0U;; ++i) {
            if (i > UHA_TYPE_REPEAT_MAX) return uha_fail(o, "UHARC ALZ data is damaged");
            v = uha_freq(rc, r[4]);
            k = 0U;
            while (k < 4U && v >= r[k]) ++k;
            uha_narrow(rc, k ? r[k - 1U] : 0U, r[k]);
            if (rc->bad) return uha_fail(o, "UHARC ALZ data is damaged");
            if (k != 0U) break;
            uha_alz_block_type(z); /* a block type in the middle of a block; the token follows */
        }
        for (i = k; i < 5U; ++i) r[i] = (uint16_t)(r[i] + 0x58U);
        if (r[4] >= 0x4000U) uha_token_rescale(r);
        t = k - 1U;
        if (z->pp != UHA_NONE) {
            uint32_t p = z->tokpred[z->pp];
            if ((p >> 6) == t) {
                if ((p & 0x3FU) != 0x3FU) z->tokpred[z->pp] = (uint8_t)(p + 1U);
            } else {
                z->tokpred[z->pp] = (uint8_t)(t << 6);
            }
            z->pp = UHA_NONE;
        }
        z->tstate = uha_tnext[t][z->tstate & 31U];
        if (k == 4U) {
            z->cont = 0U;
            if (!uha_alz_literal(z, o)) return uha_fail(o, "UHARC ALZ data is damaged");
        } else if (!uha_alz_match(z, o, k)) {
            return uha_fail(o, o->pos + 255U > o->limit ? "UHARC ALZ data is damaged or runs past the unpacked size" : "UHARC ALZ data is damaged");
        }
    }
    return true;
}
