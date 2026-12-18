/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * JPEG-LS decoder (ITU-T T.87 | ISO/IEC 14495-1, written from the standard):
 * LOCO-I context modelling, regular and run modes, lossless and
 * near-lossless (NEAR), 2..16 bit samples, 1..4 components, interleave modes
 * 0 (one component per scan), 1 (line; subsampled components allowed) and
 * 2 (sample), LSE preset parameters (id 1), mapping tables (id 2/3) and
 * oversize dimensions (id 4).  Not supported: restart markers (DRI with a
 * non-zero interval), point transform (Al != 0) and colour transforms
 * (HP APP8 "mrfx"); they return XX_IMAGE_ERR_UNSUPPORTED.
 *
 * Output is 8-bit: samples are scaled by (v * 255 + MAXVAL / 2) / MAXVAL
 * (identity for MAXVAL 255), subsampled components are replicated, one
 * component is grey, three are RGB, four RGBA.  Load only.
 */

#include "xxfclib/formats/image/xx_image_codec.h"
#include "xx_jpeg_ls_format.h"

#include <stdlib.h>
#include <string.h>

#define JLS_MAX_COMP 4U
#define JLS_MAX_TABLES 8U

static const int jls_J[32] = {0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3,
                              4, 4, 5, 5, 6, 6, 7, 7, 8, 9, 10, 11, 12, 13, 14, 15};

typedef struct jls_bits {
    const uint8_t *d;
    size_t pos, end;
    uint64_t acc;
    int count;
    bool last_ff;
    size_t overrun; /* zero bits supplied past the end */
} jls_bits;

static void jb_fill(jls_bits *b)
{
    while (b->count <= 56) {
        unsigned byte, nb;
        if (b->pos >= b->end) {
            b->count += 8;
            b->overrun += 8;
            continue;
        }
        byte = b->d[b->pos++];
        nb = b->last_ff ? 7U : 8U;
        b->last_ff = byte == 0xFF;
        b->acc |= (uint64_t)(byte & ((1U << nb) - 1U)) << (64 - b->count - (int)nb);
        b->count += (int)nb;
    }
}

static unsigned jb_read(jls_bits *b, int k)
{
    unsigned v;
    if (k == 0) return 0;
    if (b->count < k) jb_fill(b);
    v = (unsigned)(b->acc >> (64 - k));
    b->acc <<= k;
    b->count -= k;
    return v;
}

static int jb_bit(jls_bits *b)
{
    return (int)jb_read(b, 1);
}

/* Zero bits before the next 1, at most limit (returns limit when longer). */
static int jb_zeros(jls_bits *b, int limit)
{
    int z = 0;
    while (z < limit) {
        if (b->count < 1) jb_fill(b);
        if (b->acc >> 63) {
            b->acc <<= 1;
            b->count -= 1;
            return z;
        }
        b->acc <<= 1;
        b->count -= 1;
        ++z;
    }
    return limit;
}

typedef struct jls_ctx {
    int64_t A, B;
    int C, N;
} jls_ctx;

typedef struct jls_rctx {
    int64_t A;
    int N, Nn;
} jls_rctx;

typedef struct jls_scan {
    int maxval, nearv, range, qbpp, limit, reset, t1, t2, t3;
    jls_ctx ctx[365];
    jls_rctx rctx[2];
    jls_bits bits;
    bool bad;
} jls_scan;

static int jls_bits_for(int v)
{
    int n = 0;
    while ((1 << n) < v) ++n;
    return n;
}

static int jls_clamp_t(int i, int j, int maxval)
{
    return (i > maxval || i < j) ? j : i;
}

static void jls_scan_init(jls_scan *s, int maxval, int nearv, const int *preset)
{
    int i, a, bpp;
    s->maxval = maxval;
    s->nearv = nearv;
    s->range = (maxval + 2 * nearv) / (2 * nearv + 1) + 1;
    s->qbpp = jls_bits_for(s->range);
    bpp = jls_bits_for(maxval + 1);
    if (bpp < 2) bpp = 2;
    s->limit = 2 * (bpp + (bpp > 8 ? bpp : 8));
    s->reset = preset[3] ? preset[3] : 64;
    if (maxval >= 128) {
        int factor = ((maxval < 4095 ? maxval : 4095) + 128) >> 8;
        s->t1 = jls_clamp_t(factor * (3 - 2) + 2 + 3 * nearv, nearv + 1, maxval);
        s->t2 = jls_clamp_t(factor * (7 - 3) + 3 + 5 * nearv, s->t1, maxval);
        s->t3 = jls_clamp_t(factor * (21 - 4) + 4 + 7 * nearv, s->t2, maxval);
    } else {
        int factor = 256 / (maxval + 1);
        int v1 = 3 / factor + 3 * nearv, v2 = 7 / factor + 5 * nearv, v3 = 21 / factor + 7 * nearv;
        s->t1 = jls_clamp_t(v1 > 2 ? v1 : 2, nearv + 1, maxval);
        s->t2 = jls_clamp_t(v2 > 3 ? v2 : 3, s->t1, maxval);
        s->t3 = jls_clamp_t(v3 > 4 ? v3 : 4, s->t2, maxval);
    }
    if (preset[0]) s->t1 = preset[0];
    if (preset[1]) s->t2 = preset[1];
    if (preset[2]) s->t3 = preset[2];
    a = (s->range + 32) >> 6;
    if (a < 2) a = 2;
    for (i = 0; i < 365; ++i) {
        s->ctx[i].A = a;
        s->ctx[i].B = 0;
        s->ctx[i].C = 0;
        s->ctx[i].N = 1;
    }
    for (i = 0; i < 2; ++i) {
        s->rctx[i].A = a;
        s->rctx[i].N = 1;
        s->rctx[i].Nn = 0;
    }
    s->bad = false;
}

static int jls_q(const jls_scan *s, int d)
{
    if (d <= -s->t3) return -4;
    if (d <= -s->t2) return -3;
    if (d <= -s->t1) return -2;
    if (d < -s->nearv) return -1;
    if (d <= s->nearv) return 0;
    if (d < s->t1) return 1;
    if (d < s->t2) return 2;
    if (d < s->t3) return 3;
    return 4;
}

static int jls_decode_value(jls_scan *s, int k, int limit)
{
    int high = jb_zeros(&s->bits, limit);
    if (high >= limit - (s->qbpp + 1)) return (int)jb_read(&s->bits, s->qbpp) + 1;
    if (k == 0) return high;
    if (k > 24) {
        s->bad = true;
        return 0;
    }
    return (high << k) + (int)jb_read(&s->bits, k);
}

static int jls_fix(const jls_scan *s, int v)
{
    int m = s->range * (2 * s->nearv + 1);
    if (v < -s->nearv) v += m;
    else if (v > s->maxval + s->nearv) v -= m;
    if (v < 0) v = 0;
    if (v > s->maxval) v = s->maxval;
    return v;
}

static int jls_regular(jls_scan *s, int qs, int ra, int rb, int rc)
{
    int sign = qs < 0 ? -1 : 1, px, k, e;
    jls_ctx *c;
    if (qs < 0) qs = -qs;
    c = &s->ctx[qs];
    if (rc >= (ra > rb ? ra : rb)) px = ra < rb ? ra : rb;
    else if (rc <= (ra < rb ? ra : rb)) px = ra > rb ? ra : rb;
    else px = ra + rb - rc;
    px += sign * c->C;
    if (px < 0) px = 0;
    if (px > s->maxval) px = s->maxval;
    for (k = 0; ((int64_t)c->N << k) < c->A && k < 30; ++k) {
    }
    e = jls_decode_value(s, k, s->limit);
    e = (e & 1) ? -((e + 1) >> 1) : (e >> 1);
    if (k == 0 && s->nearv == 0 && 2 * c->B + c->N - 1 < 0) e = ~e;
    /* context update (T.87 A.6) */
    c->B += (int64_t)e * (2 * s->nearv + 1);
    c->A += e < 0 ? -e : e;
    if (c->N == s->reset) {
        c->A >>= 1;
        c->B = c->B >= 0 ? c->B >> 1 : -((1 - c->B) >> 1);
        c->N >>= 1;
    }
    c->N += 1;
    if (c->B <= -c->N) {
        c->B += c->N;
        if (c->C > -128) c->C--;
        if (c->B <= -c->N) c->B = -c->N + 1;
    } else if (c->B > 0) {
        c->B -= c->N;
        if (c->C < 127) c->C++;
        if (c->B > 0) c->B = 0;
    }
    if (c->A > ((int64_t)1 << 40) || c->B < -((int64_t)1 << 40)) s->bad = true;
    return jls_fix(s, px + sign * e * (2 * s->nearv + 1));
}

static int jls_ri_error(jls_scan *s, int ritype, int run_index)
{
    jls_rctx *c = &s->rctx[ritype];
    int64_t temp = c->A + (int64_t)(c->N >> 1) * ritype, nt = c->N;
    int k = 0, em, tmp, map, abs_e, e;
    while (nt < temp && k < 30) {
        nt <<= 1;
        ++k;
    }
    em = jls_decode_value(s, k, s->limit - jls_J[run_index] - 1);
    tmp = em + ritype;
    map = tmp & 1;
    abs_e = (tmp + map) / 2;
    e = ((k != 0 || 2 * c->Nn >= c->N) == (map != 0)) ? -abs_e : abs_e;
    if (e < 0) c->Nn++;
    c->A += (em + 1 - ritype) >> 1;
    if (c->N == s->reset) {
        c->A >>= 1;
        c->N >>= 1;
        c->Nn >>= 1;
    }
    c->N++;
    return e;
}

/* Lines are int arrays with one pad sample on both sides: sample x at x+1. */
typedef struct jls_comp {
    unsigned id, h, v, tm;
    uint32_t w, hgt;
    uint16_t *plane;
    int *prev, *cur;
    int run_index;
    uint32_t line;
} jls_comp;

static void jls_line_begin(jls_comp *c)
{
    c->prev[c->w + 1] = c->prev[c->w];
    c->cur[0] = c->prev[1];
}

static void jls_line_end(jls_comp *c)
{
    int *t;
    uint32_t x;
    for (x = 0; x < c->w; ++x) c->plane[(size_t)c->line * c->w + x] = (uint16_t)c->cur[x + 1];
    c->line++;
    t = c->prev;
    c->prev = c->cur;
    c->cur = t;
}

static void jls_decode_line(jls_scan *s, jls_comp *c)
{
    uint32_t x = 0, w = c->w;
    int *cur = c->cur, *prev = c->prev;
    while (x < w && !s->bad) {
        int ra = cur[x], rb = prev[x + 1], rc = prev[x], rd = prev[x + 2];
        int q1 = jls_q(s, rd - rb), q2 = jls_q(s, rb - rc), q3 = jls_q(s, rc - ra);
        if (q1 == 0 && q2 == 0 && q3 == 0) {
            int runval = ra;
            bool ended = false;
            while (jb_bit(&s->bits)) {
                uint32_t rl = 1U << jls_J[c->run_index], cnt = rl < w - x ? rl : w - x, i;
                for (i = 0; i < cnt; ++i) cur[x + 1 + i] = runval;
                x += cnt;
                if (cnt == rl && c->run_index < 31) c->run_index++;
                if (x == w) {
                    ended = true;
                    break;
                }
                if (s->bits.overrun > 64) {
                    s->bad = true;
                    return;
                }
            }
            if (ended) break;
            {
                uint32_t cnt = jb_read(&s->bits, jls_J[c->run_index]), i;
                if (cnt > w - x) {
                    s->bad = true;
                    return;
                }
                for (i = 0; i < cnt; ++i) cur[x + 1 + i] = runval;
                x += cnt;
            }
            if (x == w) break;
            {
                int a = cur[x], b = prev[x + 1], v;
                if ((a > b ? a - b : b - a) <= s->nearv) {
                    int e = jls_ri_error(s, 1, c->run_index);
                    v = jls_fix(s, a + e * (2 * s->nearv + 1));
                } else {
                    int e = jls_ri_error(s, 0, c->run_index);
                    v = jls_fix(s, b + e * (b - a < 0 ? -1 : 1) * (2 * s->nearv + 1));
                }
                cur[x + 1] = v;
                x++;
                if (c->run_index > 0) c->run_index--;
            }
        } else {
            cur[x + 1] = jls_regular(s, (q1 * 9 + q2) * 9 + q3, ra, rb, rc);
            x++;
        }
        if (s->bits.overrun > 64) s->bad = true;
    }
}

/* Sample-interleaved line of n components of the same width. */
static void jls_decode_line_ilv2(jls_scan *s, jls_comp **cs, unsigned n, int *run_index)
{
    uint32_t x = 0, w = cs[0]->w;
    unsigned i;
    while (x < w && !s->bad) {
        int qs[JLS_MAX_COMP];
        bool flat = true;
        for (i = 0; i < n; ++i) {
            int *cur = cs[i]->cur, *prev = cs[i]->prev;
            int ra = cur[x], rb = prev[x + 1], rc = prev[x], rd = prev[x + 2];
            qs[i] = (jls_q(s, rd - rb) * 9 + jls_q(s, rb - rc)) * 9 + jls_q(s, rc - ra);
            if (qs[i]) flat = false;
        }
        if (flat) {
            int runval[JLS_MAX_COMP];
            bool ended = false;
            for (i = 0; i < n; ++i) runval[i] = cs[i]->cur[x];
            while (jb_bit(&s->bits)) {
                uint32_t rl = 1U << jls_J[*run_index], cnt = rl < w - x ? rl : w - x, j;
                for (j = 0; j < cnt; ++j)
                    for (i = 0; i < n; ++i) cs[i]->cur[x + 1 + j] = runval[i];
                x += cnt;
                if (cnt == rl && *run_index < 31) (*run_index)++;
                if (x == w) {
                    ended = true;
                    break;
                }
                if (s->bits.overrun > 64) {
                    s->bad = true;
                    return;
                }
            }
            if (ended) break;
            {
                uint32_t cnt = jb_read(&s->bits, jls_J[*run_index]), j;
                if (cnt > w - x) {
                    s->bad = true;
                    return;
                }
                for (j = 0; j < cnt; ++j)
                    for (i = 0; i < n; ++i) cs[i]->cur[x + 1 + j] = runval[i];
                x += cnt;
            }
            if (x == w) break;
            for (i = 0; i < n; ++i) {
                int a = cs[i]->cur[x], b = cs[i]->prev[x + 1];
                int e = jls_ri_error(s, 0, *run_index);
                cs[i]->cur[x + 1] = jls_fix(s, b + e * (b - a < 0 ? -1 : 1) * (2 * s->nearv + 1));
            }
            x++;
            if (*run_index > 0) (*run_index)--;
        } else {
            for (i = 0; i < n; ++i) {
                int *cur = cs[i]->cur, *prev = cs[i]->prev;
                cur[x + 1] = jls_regular(s, qs[i], cur[x], prev[x + 1], prev[x]);
            }
            x++;
        }
        if (s->bits.overrun > 64) s->bad = true;
    }
}

typedef struct jls_table {
    unsigned id, wt;
    uint8_t *data;
    size_t size;
} jls_table;

typedef struct jls_frame {
    int p, maxval;
    uint32_t w, h;
    unsigned nf, hmax, vmax;
    jls_comp comp[JLS_MAX_COMP];
    int preset[4];
    jls_table tables[JLS_MAX_TABLES];
    unsigned table_count;
    bool have_frame;
} jls_frame;

static void jls_frame_free(jls_frame *f)
{
    unsigned i;
    for (i = 0; i < JLS_MAX_COMP; ++i) {
        free(f->comp[i].plane);
        free(f->comp[i].prev);
        free(f->comp[i].cur);
    }
    for (i = 0; i < f->table_count; ++i) free(f->tables[i].data);
}

/* End of the entropy-coded data starting at at: the first FF xx, xx >= 0x80. */
static size_t jls_scan_end(const uint8_t *d, size_t n, size_t at)
{
    while (at + 1 < n) {
        if (d[at] == 0xFF && d[at + 1] >= 0x80) return at;
        ++at;
    }
    return n;
}

static xx_image_status jls_alloc_comps(jls_frame *f, const xx_image_load_options *o)
{
    unsigned i;
    xx_image_status st = xx_image_check_dimensions(f->w, f->h, o);
    if (st != XX_IMAGE_OK) return st;
    for (i = 0; i < f->nf; ++i) {
        jls_comp *c = &f->comp[i];
        c->w = (uint32_t)(((uint64_t)f->w * c->h + f->hmax - 1) / f->hmax);
        c->hgt = (uint32_t)(((uint64_t)f->h * c->v + f->vmax - 1) / f->vmax);
        c->plane = (uint16_t *)calloc((size_t)c->w * c->hgt, sizeof(uint16_t));
        if (!c->plane) return XX_IMAGE_ERR_MEMORY;
    }
    return XX_IMAGE_OK;
}

static xx_image_status jls_prepare_comp(jls_comp *c)
{
    free(c->prev);
    free(c->cur);
    c->prev = (int *)calloc((size_t)c->w + 2U, sizeof(int));
    c->cur = (int *)calloc((size_t)c->w + 2U, sizeof(int));
    if (!c->prev || !c->cur) return XX_IMAGE_ERR_MEMORY;
    c->run_index = 0;
    c->line = 0;
    return XX_IMAGE_OK;
}

static xx_image_status jls_do_scan(jls_frame *f, const uint8_t *seg, unsigned len, const uint8_t *d, size_t n, size_t data_at, size_t *next)
{
    unsigned ns, i, ilv, al;
    int nearv;
    jls_comp *cs[JLS_MAX_COMP];
    jls_scan *s;
    xx_image_status st = XX_IMAGE_OK;
    if (len < 1) return XX_IMAGE_ERR_CORRUPT;
    ns = seg[0];
    if (ns < 1 || ns > f->nf || len < 1U + 2U * ns + 3U) return XX_IMAGE_ERR_CORRUPT;
    for (i = 0; i < ns; ++i) {
        unsigned id = seg[1 + 2 * i], k;
        cs[i] = NULL;
        for (k = 0; k < f->nf; ++k)
            if (f->comp[k].id == id) cs[i] = &f->comp[k];
        if (!cs[i]) return XX_IMAGE_ERR_CORRUPT;
        cs[i]->tm = seg[2 + 2 * i];
        st = jls_prepare_comp(cs[i]);
        if (st != XX_IMAGE_OK) return st;
    }
    nearv = seg[1 + 2 * ns];
    ilv = seg[2 + 2 * ns];
    al = seg[3 + 2 * ns] & 15U;
    if (al != 0) return XX_IMAGE_ERR_UNSUPPORTED;
    if (ilv > 2 || (ilv == 0 && ns != 1)) return XX_IMAGE_ERR_CORRUPT;
    if (nearv > f->maxval / 2) return XX_IMAGE_ERR_CORRUPT;
    s = (jls_scan *)malloc(sizeof(*s));
    if (!s) return XX_IMAGE_ERR_MEMORY;
    jls_scan_init(s, f->maxval, nearv, f->preset);
    memset(&s->bits, 0, sizeof(s->bits));
    s->bits.d = d;
    s->bits.pos = data_at;
    s->bits.end = jls_scan_end(d, n, data_at);
    *next = s->bits.end;
    if (ilv == 2 && ns > 1) {
        int run_index = 0;
        uint32_t y;
        for (i = 1; i < ns; ++i)
            if (cs[i]->w != cs[0]->w || cs[i]->hgt != cs[0]->hgt) st = XX_IMAGE_ERR_UNSUPPORTED;
        for (y = 0; st == XX_IMAGE_OK && y < cs[0]->hgt && !s->bad; ++y) {
            for (i = 0; i < ns; ++i) jls_line_begin(cs[i]);
            jls_decode_line_ilv2(s, cs, ns, &run_index);
            for (i = 0; i < ns; ++i) jls_line_end(cs[i]);
        }
    } else if (ns == 1) {
        uint32_t y;
        for (y = 0; y < cs[0]->hgt && !s->bad; ++y) {
            jls_line_begin(cs[0]);
            jls_decode_line(s, cs[0]);
            jls_line_end(cs[0]);
        }
    } else {
        /* line interleaved: per group of vmax image lines, Vi lines of each component */
        bool more = true;
        while (more && !s->bad) {
            more = false;
            for (i = 0; i < ns && !s->bad; ++i) {
                unsigned v;
                for (v = 0; v < cs[i]->v && cs[i]->line < cs[i]->hgt && !s->bad; ++v) {
                    jls_line_begin(cs[i]);
                    jls_decode_line(s, cs[i]);
                    jls_line_end(cs[i]);
                }
                if (cs[i]->line < cs[i]->hgt) more = true;
            }
        }
    }
    if (st == XX_IMAGE_OK && s->bad) st = XX_IMAGE_ERR_CORRUPT;
    free(s);
    return st;
}

static int jls_scale(int v, int maxval)
{
    if (maxval == 255) return v;
    return (int)(((int64_t)v * 255 + maxval / 2) / maxval);
}

static xx_image_status jls_load(const uint8_t *d, size_t n, const xx_image_load_options *o, xx_image *img)
{
    jls_frame *f;
    size_t at = 2;
    xx_image_status st = XX_IMAGE_OK;
    bool done = false, scanned = false;
    unsigned scans = 0;
    if (!jls_find_sof(d, n)) return n < 4 ? XX_IMAGE_ERR_CORRUPT : XX_IMAGE_ERR_FORMAT;
    f = (jls_frame *)calloc(1, sizeof(*f));
    if (!f) return XX_IMAGE_ERR_MEMORY;
    while (!done && st == XX_IMAGE_OK) {
        unsigned m, len;
        const uint8_t *seg;
        if (at + 2 > n) break;
        if (d[at] != 0xFF) {
            st = XX_IMAGE_ERR_CORRUPT;
            break;
        }
        m = d[at + 1];
        if (m == 0xFF) {
            ++at;
            continue;
        }
        if (m == 0xD9) break;
        if (m >= 0xD0 && m <= 0xD7) {
            st = XX_IMAGE_ERR_UNSUPPORTED; /* restart markers */
            break;
        }
        if (at + 4 > n) break;
        len = xx_image_rd_u16be(d + at + 2);
        if (len < 2 || at + 2 + len > n) {
            st = XX_IMAGE_ERR_CORRUPT;
            break;
        }
        seg = d + at + 4;
        len -= 2;
        if (m == 0xF7) {
            unsigned i;
            if (f->have_frame || len < 6) {
                st = XX_IMAGE_ERR_CORRUPT;
                break;
            }
            f->p = seg[0];
            if (xx_image_rd_u16be(seg + 1)) f->h = xx_image_rd_u16be(seg + 1);
            if (xx_image_rd_u16be(seg + 3)) f->w = xx_image_rd_u16be(seg + 3);
            f->nf = seg[5];
            if (f->p < 2 || f->p > 16 || f->nf < 1 || f->nf > JLS_MAX_COMP || len < 6 + 3 * f->nf) {
                st = XX_IMAGE_ERR_CORRUPT;
                break;
            }
            f->hmax = f->vmax = 1;
            for (i = 0; i < f->nf; ++i) {
                jls_comp *c = &f->comp[i];
                c->id = seg[6 + 3 * i];
                c->h = seg[7 + 3 * i] >> 4;
                c->v = seg[7 + 3 * i] & 15U;
                if (c->h < 1 || c->h > 4 || c->v < 1 || c->v > 4) {
                    st = XX_IMAGE_ERR_CORRUPT;
                    break;
                }
                if (c->h > f->hmax) f->hmax = c->h;
                if (c->v > f->vmax) f->vmax = c->v;
            }
            if (st != XX_IMAGE_OK) break;
            if (!f->maxval) f->maxval = (1 << f->p) - 1;
            f->have_frame = true;
        } else if (m == 0xF8) {
            if (len < 1) {
                st = XX_IMAGE_ERR_CORRUPT;
                break;
            }
            if (seg[0] == 1 && len >= 11) {
                int mv = xx_image_rd_u16be(seg + 1);
                if (mv) f->maxval = mv;
                f->preset[0] = xx_image_rd_u16be(seg + 3);
                f->preset[1] = xx_image_rd_u16be(seg + 5);
                f->preset[2] = xx_image_rd_u16be(seg + 7);
                f->preset[3] = xx_image_rd_u16be(seg + 9);
            } else if ((seg[0] == 2 || seg[0] == 3) && len >= 3) {
                unsigned tid = seg[1], wt = seg[2], k;
                jls_table *t = NULL;
                for (k = 0; k < f->table_count; ++k)
                    if (f->tables[k].id == tid) t = &f->tables[k];
                if (!t && seg[0] == 2 && f->table_count < JLS_MAX_TABLES) {
                    t = &f->tables[f->table_count++];
                    t->id = tid;
                    t->wt = wt;
                }
                if (t && wt >= 1 && wt <= 4 && t->size + (len - 3) <= 65536U * 4U) {
                    uint8_t *nd = (uint8_t *)realloc(t->data, t->size + (len - 3) + 1);
                    if (!nd) {
                        st = XX_IMAGE_ERR_MEMORY;
                        break;
                    }
                    memcpy(nd + t->size, seg + 3, len - 3);
                    t->data = nd;
                    t->size += len - 3;
                }
            } else if (seg[0] == 4 && len >= 2) {
                unsigned wxy = seg[1];
                if ((wxy == 2 || wxy == 3 || wxy == 4) && len >= 2 + 2 * wxy) {
                    uint32_t hv = 0, wv = 0, k;
                    for (k = 0; k < wxy; ++k) {
                        hv = (hv << 8) | seg[2 + k];
                        wv = (wv << 8) | seg[2 + wxy + k];
                    }
                    f->h = hv;
                    f->w = wv;
                }
            }
        } else if (m == 0xDD) {
            if (len >= 2 && xx_image_rd_u16be(seg)) {
                st = XX_IMAGE_ERR_UNSUPPORTED;
                break;
            }
        } else if (m == 0xDA) {
            size_t next;
            if (!f->have_frame || !f->w || !f->h || f->maxval < 1 || f->maxval > 65535) {
                st = XX_IMAGE_ERR_CORRUPT;
                break;
            }
            if (!scanned) {
                st = jls_alloc_comps(f, o);
                if (st != XX_IMAGE_OK) break;
                scanned = true;
            }
            if (++scans > JLS_MAX_COMP) {
                st = XX_IMAGE_ERR_CORRUPT;
                break;
            }
            st = jls_do_scan(f, seg, len, d, n, at + 2 + len + 2, &next);
            at = next;
            continue;
        } else if (!((m >= 0xE0 && m <= 0xEF) || m == 0xFE)) {
            if (m >= 0xC0 && m <= 0xCF) st = XX_IMAGE_ERR_FORMAT;
        }
        at += 4U + len;
    }
    if (st == XX_IMAGE_OK && !scanned) st = XX_IMAGE_ERR_CORRUPT;
    if (st == XX_IMAGE_OK) {
        xx_image_frame *fr = xx_image_add_frame(img, f->w, f->h);
        uint32_t x, y;
        unsigned c;
        const jls_table *map = NULL;
        if (!fr) st = XX_IMAGE_ERR_MEMORY;
        if (st == XX_IMAGE_OK && f->nf == 1 && f->comp[0].tm) {
            unsigned k;
            for (k = 0; k < f->table_count; ++k)
                if (f->tables[k].id == f->comp[0].tm) map = &f->tables[k];
        }
        for (y = 0; st == XX_IMAGE_OK && y < f->h; ++y) {
            for (x = 0; x < f->w; ++x) {
                uint8_t *p = fr->rgba + ((size_t)y * f->w + x) * 4;
                int v[JLS_MAX_COMP];
                for (c = 0; c < f->nf; ++c) {
                    const jls_comp *cc = &f->comp[c];
                    uint32_t sx = (uint32_t)((uint64_t)x * cc->h / f->hmax), sy = (uint32_t)((uint64_t)y * cc->v / f->vmax);
                    v[c] = cc->plane[(size_t)sy * cc->w + sx];
                }
                if (map) {
                    size_t e = (size_t)v[0] * map->wt;
                    if (e + map->wt <= map->size) {
                        if (map->wt >= 3) {
                            p[0] = map->data[e];
                            p[1] = map->data[e + 1];
                            p[2] = map->data[e + 2];
                        } else {
                            p[0] = p[1] = p[2] = map->data[e];
                        }
                    } else {
                        p[0] = p[1] = p[2] = 0;
                    }
                    p[3] = 255;
                } else if (f->nf >= 3) {
                    p[0] = (uint8_t)jls_scale(v[0], f->maxval);
                    p[1] = (uint8_t)jls_scale(v[1], f->maxval);
                    p[2] = (uint8_t)jls_scale(v[2], f->maxval);
                    p[3] = f->nf == 4 ? (uint8_t)jls_scale(v[3], f->maxval) : 255;
                } else {
                    p[0] = p[1] = p[2] = (uint8_t)jls_scale(v[0], f->maxval);
                    p[3] = f->nf == 2 ? (uint8_t)jls_scale(v[1], f->maxval) : 255;
                }
            }
        }
        if (st == XX_IMAGE_OK) {
            img->info.color_model = map ? XX_IMAGE_COLOR_INDEXED : f->nf >= 3 ? (f->nf == 4 ? XX_IMAGE_COLOR_RGBA : XX_IMAGE_COLOR_RGB) : XX_IMAGE_COLOR_GRAY;
            img->info.channels = f->nf;
            img->info.bits_per_sample = (uint32_t)f->p;
            img->info.bits_per_pixel = (uint32_t)f->p * f->nf;
            img->info.has_alpha = f->nf == 4 || f->nf == 2;
            img->info.is_compressed = true;
            XX_IMAGE_SET_STR(img->info.compression, "JPEG-LS");
            if (!o->skip_metadata) {
                xx_image_add_prop_uint(img, "JPEG-LS", "MAXVAL", (uint64_t)f->maxval);
                xx_image_add_prop_uint(img, "JPEG-LS", "scans", scans);
                xx_image_add_prop_uint(img, "JPEG-LS", "components", f->nf);
            }
        }
    }
    jls_frame_free(f);
    free(f);
    return st;
}

const xx_image_codec xx_image_codec_jpegls = {
    "jpegls",
    "JPEG-LS",
    "jls",
    "image/jls",
    XX_IMAGE_CODEC_LOAD | XX_IMAGE_CODEC_INFO,
    XX_FILE_TYPE_JPEG_LS,
    jls_probe,
    jls_load,
    NULL
};
