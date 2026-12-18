/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * JPEG 2000 Part 1 codec (ITU-T T.800 | ISO/IEC 15444-1): JP2 files and raw
 * codestreams (.j2k / .j2c), written from the standard.
 *
 * Load: tier-2 packet parsing (all five progression orders, precincts, quality
 * layers, tile-parts, SOP / EPH markers), tier-1 EBCOT block decoding (all
 * code-block styles: arithmetic bypass, context reset, termination on each
 * pass, vertically causal contexts, predictable termination, segmentation
 * symbols), the reversible 5/3 and irreversible 9/7 wavelets, the reversible
 * and irreversible component transforms, tiles, component subsampling,
 * signed and unsigned samples of 1..24 bits.  JP2: colour specification
 * (sRGB, gray, sYCC, CMYK), palettes (pclr / cmap) and channel definitions
 * (cdef, with straight or premultiplied opacity).
 * Lossless streams decode bit-exactly.
 *
 * Also: progression order changes (POC), packed packet headers (PPM / PPT)
 * and the maximum-shift region of interest (RGN).
 *
 * Not supported (XX_IMAGE_ERR_UNSUPPORTED): the HT block coder of Part 15,
 * Part 2 extensions (other component transforms, other RGN styles).
 * ICC profiles are kept as a property and not applied.
 *
 * A subsampled component shows each sample over its cell of the reference
 * grid (no interpolation), across tile borders; three components with
 * subsampled chroma and no colour box are taken as YCbCr, as OpenJPEG's
 * opj_decompress does.
 *
 * Samples are reduced to 8 bits (v >> (precision - 8), or v * 255 / max below
 * 8 bits); signed components are offset by half their range.
 */

#include "xxfclib/formats/image/xx_image_codec.h"

#include "../xx_image_mqdec.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define J2K_MAX_COMPS 512
#define J2K_MAX_RES 33
#define J2K_MAX_BANDS 97
#define J2K_ARENA_LIMIT ((size_t)1 << 30)
#define J2K_MAX_NODES ((uint32_t)1 << 22) /* code-blocks + precincts per tile */

/* ---- coding parameters ------------------------------------------------------ */

typedef struct j2k_cod {
    uint8_t nlevels; /* decomposition levels */
    uint8_t cbw, cbh; /* code-block size exponents */
    uint8_t cbstyle;
    uint8_t reversible;
    uint8_t ppx[J2K_MAX_RES], ppy[J2K_MAX_RES];
} j2k_cod;

typedef struct j2k_qcd {
    uint8_t style, guard;
    uint8_t count;
    uint8_t expn[J2K_MAX_BANDS];
    uint16_t mant[J2K_MAX_BANDS];
} j2k_qcd;

typedef struct j2k_tcp {
    uint8_t prog, mct, sop, eph;
    uint32_t layers;
    j2k_cod cod[J2K_MAX_COMPS];
    j2k_qcd qcd[J2K_MAX_COMPS];
    uint8_t coc_set[J2K_MAX_COMPS], qcc_set[J2K_MAX_COMPS];
    uint8_t roi[J2K_MAX_COMPS]; /* RGN: the region-of-interest up-shift */
    /* POC: progression order changes */
    struct {
        uint8_t res0, res1, prog;
        uint16_t comp0, comp1, layers;
    } poc[32];
    uint8_t npoc, poc_local;
} j2k_tcp;

typedef struct j2k_comp_info {
    uint8_t prec;
    bool is_signed;
    uint32_t dx, dy;
} j2k_comp_info;

/* ---- tile structures (arena allocated) ---------------------------------------- */

typedef struct j2k_tt_node {
    uint32_t low, value;
} j2k_tt_node;

typedef struct j2k_tagtree {
    uint32_t w, h;
    j2k_tt_node *nodes;
} j2k_tagtree;

typedef struct j2k_chunk {
    const uint8_t *p;
    uint32_t len;
} j2k_chunk;

typedef struct j2k_seg {
    uint32_t len;
    uint16_t passes, maxpasses;
} j2k_seg;

typedef struct j2k_cblk {
    int32_t x0, y0, x1, y1;
    uint8_t included, zbp, lblock;
    uint16_t npasses;
    uint16_t nsegs, segcap;
    uint32_t nchunks, chunkcap;
    j2k_seg *segs;
    j2k_chunk *chunks;
} j2k_cblk;

typedef struct j2k_precinct {
    uint32_t cw, ch;
    j2k_cblk *cblks;
    j2k_tagtree incl, zbp;
} j2k_precinct;

typedef struct j2k_band {
    int32_t x0, y0, x1, y1;
    int orient; /* 0 LL, 1 HL, 2 LH, 3 HH */
    int numbps;
    float step;
    uint32_t off_x, off_y; /* position of the band inside the tile-component buffer */
    j2k_precinct *precs;
} j2k_band;

typedef struct j2k_res {
    int32_t x0, y0, x1, y1;
    uint32_t pw, ph;
    int nbands;
    uint8_t ppx, ppy;
    j2k_band bands[3];
    uint16_t *ldone; /* per precinct: the layers whose packets were read */
} j2k_res;

typedef struct j2k_tcomp {
    int32_t x0, y0, x1, y1;
    int nres;
    j2k_res *res;
    int32_t *idata; /* reversible */
    float *fdata;   /* irreversible */
    bool used;
} j2k_tcomp;

typedef struct j2k_arena_chunk {
    struct j2k_arena_chunk *next;
    size_t used, cap;
} j2k_arena_chunk;

typedef struct j2k_arena {
    j2k_arena_chunk *head;
    size_t total;
    bool failed;
} j2k_arena;

/* one segment of one code-block inside the packet being read */
typedef struct j2k_pending {
    j2k_cblk *cblk;
    uint32_t len;
} j2k_pending;

/* tile-part record */
typedef struct j2k_part {
    uint32_t tile;
    size_t hdr, data, end;
    int32_t next;
} j2k_part;

/* JP2 channel description */
typedef struct j2k_channel {
    uint16_t comp;
    int16_t pcol;  /* palette column, -1 = direct */
    int8_t role;   /* 0..3 colour index, 8 opacity, 9 premultiplied opacity, -1 unused */
} j2k_channel;

enum { J2K_CS_UNKNOWN = 0, J2K_CS_GRAY, J2K_CS_RGB, J2K_CS_SYCC, J2K_CS_CMYK };

typedef struct j2k_dec {
    const uint8_t *d;
    size_t n;
    /* SIZ */
    uint32_t x1, y1, x0, y0, tw, th, tx0, ty0;
    uint32_t ncomp, ntx, nty;
    j2k_comp_info comp[J2K_MAX_COMPS];
    j2k_tcp *main_tcp, *tcp;
    /* tile parts */
    j2k_part *parts;
    size_t nparts, part_cap;
    int32_t *first_part;
    /* JP2 */
    int colorspace;
    j2k_channel chan[8];
    int nchan;
    uint32_t *pal;       /* pal_n * pal_cols entries */
    uint32_t pal_n, pal_cols;
    uint8_t pal_bits[8];
    bool has_alpha;
    /* current tile */
    j2k_arena arena;
    j2k_tcomp *tc;
    int32_t t_x0, t_y0, t_x1, t_y1;
    uint32_t nodes;
    j2k_pending *pending;
    size_t npending, pending_cap;
    /* tier-1 scratch */
    uint16_t flags[1030 * 6 + 64];
    uint32_t mag[4096];
    uint8_t zc_lut[4][256];
    uint8_t sc_lut[256]; /* context | xor bit << 7 */
    uint8_t *cbdata;
    size_t cbdata_cap;
    xx_image_frame *frame;
    /* packed packet headers: PPM (main header, all tile-parts) and PPT / the current tile's share */
    uint8_t *ppm, *pph;
    size_t ppm_size, pph_size, ppm_pos;
    const uint8_t *ph; /* where the packet headers of the current tile are read from */
    size_t ph_size, ph_pos;
    bool use_pph, in_tile, ppm_flat, have_ppm, have_ppt;
    struct {
        const uint8_t *p;
        size_t len;
    } ppm_seg[256], ppt_seg[256]; /* the marker segments by their index byte: files store them in any order */
    /* the shown channels as 8-bit planes over the whole image, at component resolution */
    uint8_t *cplane[8];
    uint32_t cpw[8], cph[8];
    int32_t cpx0[8], cpy0[8];
} j2k_dec;

/* ---- helpers --------------------------------------------------------------------- */

static inline int64_t j2k_ceildiv(int64_t a, int64_t b) { return (a + b - 1) / b; }
static inline int64_t j2k_ceilpow2(int64_t a, int b) { return (a + ((int64_t)1 << b) - 1) >> b; }
static inline int64_t j2k_floorpow2(int64_t a, int b) { return a >> b; }

static void *j2k_alloc(j2k_arena *a, size_t size)
{
    void *p;
    size = (size + 15) & ~(size_t)15;
    if (a->failed) return NULL;
    if (!a->head || a->head->cap - a->head->used < size) {
        size_t cap = size > ((size_t)1 << 20) ? size : ((size_t)1 << 20);
        j2k_arena_chunk *c;
        if (a->total + cap > J2K_ARENA_LIMIT) {
            a->failed = true;
            return NULL;
        }
        c = (j2k_arena_chunk *)malloc(sizeof(j2k_arena_chunk) + cap);
        if (!c) {
            a->failed = true;
            return NULL;
        }
        c->next = a->head;
        c->used = 0;
        c->cap = cap;
        a->head = c;
        a->total += cap;
    }
    p = (uint8_t *)(a->head + 1) + a->head->used;
    a->head->used += size;
    memset(p, 0, size);
    return p;
}

static void j2k_arena_free(j2k_arena *a)
{
    while (a->head) {
        j2k_arena_chunk *n = a->head->next;
        free(a->head);
        a->head = n;
    }
    a->total = 0;
    a->failed = false;
}

/* ---- tag trees ------------------------------------------------------------------- */

static bool j2k_tt_create(j2k_arena *a, j2k_tagtree *t, uint32_t w, uint32_t h)
{
    uint64_t n = 0;
    uint32_t lw = w, lh = h;
    t->w = w;
    t->h = h;
    t->nodes = NULL;
    if (!w || !h) return true;
    for (;;) {
        n += (uint64_t)lw * lh;
        if (lw == 1 && lh == 1) break;
        lw = (lw + 1) >> 1;
        lh = (lh + 1) >> 1;
    }
    if (n > J2K_MAX_NODES * 2) return false;
    t->nodes = (j2k_tt_node *)j2k_alloc(a, (size_t)n * sizeof(j2k_tt_node));
    if (!t->nodes) return false;
    for (uint64_t i = 0; i < n; ++i) t->nodes[i].value = 0xFFFFFFFFU;
    return true;
}

/* ---- packet header bit reader ------------------------------------------------------ */

typedef struct j2k_bio {
    const uint8_t *p, *end;
    uint32_t buf;
    int ct;
    bool eof;
} j2k_bio;

static inline uint32_t j2k_bit(j2k_bio *b)
{
    if (b->ct == 0) {
        b->buf = (b->buf << 8) & 0xffff;
        b->ct = b->buf == 0xff00 ? 7 : 8;
        if (b->p < b->end) b->buf |= *b->p++;
        else b->eof = true;
    }
    --b->ct;
    return (b->buf >> b->ct) & 1;
}

static inline uint32_t j2k_bits(j2k_bio *b, int n)
{
    uint32_t v = 0;
    while (n-- > 0) v = (v << 1) | j2k_bit(b);
    return v;
}

static void j2k_align(j2k_bio *b)
{
    if ((b->buf & 0xff) == 0xff) {
        /* the byte after 0xFF carries a stuffed bit: it belongs to the header */
        b->ct = 0;
        (void)j2k_bit(b);
    }
    b->ct = 0;
}

/* Decodes the tag tree value of leaf (x, y) against a threshold; true when value < threshold. */
static bool j2k_tt_decode(j2k_bio *b, j2k_tagtree *t, uint32_t leaf, uint32_t threshold)
{
    uint32_t stack[33];
    uint32_t lw = t->w, lh = t->h, x = leaf % t->w, y = leaf / t->w, off = 0, low = 0;
    int depth = 0;
    for (;;) {
        stack[depth++] = off + y * lw + x;
        if ((lw == 1 && lh == 1) || depth >= 33) break;
        off += lw * lh;
        lw = (lw + 1) >> 1;
        lh = (lh + 1) >> 1;
        x >>= 1;
        y >>= 1;
    }
    while (depth > 0) {
        j2k_tt_node *node = &t->nodes[stack[--depth]];
        if (low > node->low) node->low = low;
        else low = node->low;
        while (low < threshold && low < node->value) {
            if (b->eof) return false;
            if (j2k_bit(b)) node->value = low;
            else ++low;
        }
        node->low = low;
    }
    return t->nodes[stack[0]].value < threshold;
}

/* ---- marker segments ----------------------------------------------------------------- */

static xx_image_status j2k_read_cox(const uint8_t *p, size_t len, bool precincts, j2k_cod *c)
{
    if (len < 5) return XX_IMAGE_ERR_CORRUPT;
    c->nlevels = p[0];
    c->cbw = (uint8_t)(p[1] + 2);
    c->cbh = (uint8_t)(p[2] + 2);
    c->cbstyle = p[3];
    if (c->nlevels > 32) return XX_IMAGE_ERR_CORRUPT;
    if (p[1] > 8 || p[2] > 8 || p[1] + p[2] > 8) return XX_IMAGE_ERR_CORRUPT;
    if (c->cbstyle & 0xC0) return XX_IMAGE_ERR_UNSUPPORTED; /* HT block coding (Part 15) */
    if (p[4] > 1) return XX_IMAGE_ERR_UNSUPPORTED;          /* Part 2 wavelets */
    c->reversible = p[4];
    for (int r = 0; r <= c->nlevels; ++r) {
        if (precincts) {
            if (len < (size_t)(6 + r)) return XX_IMAGE_ERR_CORRUPT;
            c->ppx[r] = p[5 + r] & 15;
            c->ppy[r] = p[5 + r] >> 4;
            if (r > 0 && (c->ppx[r] == 0 || c->ppy[r] == 0)) return XX_IMAGE_ERR_CORRUPT;
        } else c->ppx[r] = c->ppy[r] = 15;
    }
    return XX_IMAGE_OK;
}

static xx_image_status j2k_read_qcx(const uint8_t *p, size_t len, j2k_qcd *q)
{
    size_t n;
    if (len < 1) return XX_IMAGE_ERR_CORRUPT;
    memset(q, 0, sizeof(*q));
    q->style = p[0] & 31;
    q->guard = p[0] >> 5;
    ++p;
    --len;
    if (q->style == 0) {
        n = len;
        if (n > J2K_MAX_BANDS) n = J2K_MAX_BANDS;
        for (size_t i = 0; i < n; ++i) q->expn[i] = p[i] >> 3;
    } else if (q->style == 1 || q->style == 2) {
        n = len / 2;
        if (n > J2K_MAX_BANDS) n = J2K_MAX_BANDS;
        if (q->style == 1 && n > 1) n = 1;
        for (size_t i = 0; i < n; ++i) {
            uint16_t v = xx_image_rd_u16be(p + i * 2);
            q->expn[i] = (uint8_t)(v >> 11);
            q->mant[i] = v & 0x7ff;
        }
    } else return XX_IMAGE_ERR_CORRUPT;
    if (n == 0) return XX_IMAGE_ERR_CORRUPT;
    q->count = (uint8_t)n;
    return XX_IMAGE_OK;
}

/* Applies one COD / COC / QCD / QCC / RGN / POC / PPx marker segment to a tile
 * coding parameter set.  `p` points at the segment payload (after the length). */
static xx_image_status j2k_apply_marker(j2k_dec *J, j2k_tcp *t, uint16_t marker, const uint8_t *p, size_t len)
{
    xx_image_status st;
    size_t cw = J->ncomp > 256 ? 2 : 1;
    switch (marker) {
    case 0xFF52: { /* COD */
        j2k_cod c;
        if (len < 10) return XX_IMAGE_ERR_CORRUPT;
        memset(&c, 0, sizeof(c));
        st = j2k_read_cox(p + 5, len - 5, (p[0] & 1) != 0, &c);
        if (st != XX_IMAGE_OK) return st;
        t->sop = (p[0] & 2) != 0;
        t->eph = (p[0] & 4) != 0;
        t->prog = p[1];
        t->layers = xx_image_rd_u16be(p + 2);
        t->mct = p[4];
        if (t->prog > 4 || t->layers == 0) return XX_IMAGE_ERR_CORRUPT;
        if (t->mct > 1) return XX_IMAGE_ERR_UNSUPPORTED;
        for (uint32_t i = 0; i < J->ncomp; ++i)
            if (!t->coc_set[i]) t->cod[i] = c;
        return XX_IMAGE_OK;
    }
    case 0xFF53: { /* COC */
        uint32_t ci;
        if (len < cw + 6) return XX_IMAGE_ERR_CORRUPT;
        ci = cw == 1 ? p[0] : xx_image_rd_u16be(p);
        if (ci >= J->ncomp) return XX_IMAGE_ERR_CORRUPT;
        st = j2k_read_cox(p + cw + 1, len - cw - 1, (p[cw] & 1) != 0, &t->cod[ci]);
        if (st != XX_IMAGE_OK) return st;
        t->coc_set[ci] = 1;
        return XX_IMAGE_OK;
    }
    case 0xFF5C: { /* QCD */
        j2k_qcd q;
        st = j2k_read_qcx(p, len, &q);
        if (st != XX_IMAGE_OK) return st;
        for (uint32_t i = 0; i < J->ncomp; ++i)
            if (!t->qcc_set[i]) t->qcd[i] = q;
        return XX_IMAGE_OK;
    }
    case 0xFF5D: { /* QCC */
        uint32_t ci;
        if (len < cw + 2) return XX_IMAGE_ERR_CORRUPT;
        ci = cw == 1 ? p[0] : xx_image_rd_u16be(p);
        if (ci >= J->ncomp) return XX_IMAGE_ERR_CORRUPT;
        st = j2k_read_qcx(p + cw, len - cw, &t->qcd[ci]);
        if (st != XX_IMAGE_OK) return st;
        t->qcc_set[ci] = 1;
        return XX_IMAGE_OK;
    }
    case 0xFF5E: { /* RGN: maximum shift region of interest */
        uint32_t ci;
        if (len < cw + 2) return XX_IMAGE_ERR_CORRUPT;
        ci = cw == 1 ? p[0] : xx_image_rd_u16be(p);
        if (ci >= J->ncomp) return XX_IMAGE_ERR_CORRUPT;
        if (p[cw] != 0) return XX_IMAGE_ERR_UNSUPPORTED;
        if (p[cw + 1] > 30) return XX_IMAGE_ERR_UNSUPPORTED;
        t->roi[ci] = p[cw + 1];
        return XX_IMAGE_OK;
    }
    case 0xFF5F: { /* POC */
        size_t entry = 5 + 2 * cw;
        if (J->in_tile && !t->poc_local) {
            t->npoc = 0; /* the tile's own list replaces the main header's */
            t->poc_local = 1;
        }
        for (size_t q = 0; q + entry <= len; q += entry) {
            const uint8_t *e = p + q;
            if (t->npoc >= 32) return XX_IMAGE_ERR_UNSUPPORTED;
            t->poc[t->npoc].res0 = e[0];
            t->poc[t->npoc].comp0 = cw == 1 ? e[1] : xx_image_rd_u16be(e + 1);
            t->poc[t->npoc].layers = xx_image_rd_u16be(e + 1 + cw);
            t->poc[t->npoc].res1 = e[3 + cw];
            t->poc[t->npoc].comp1 = cw == 1 ? e[4 + cw] : xx_image_rd_u16be(e + 4 + cw);
            if (cw == 1 && t->poc[t->npoc].comp1 == 0) t->poc[t->npoc].comp1 = 256;
            t->poc[t->npoc].prog = e[4 + 2 * cw];
            if (t->poc[t->npoc].prog > 4) return XX_IMAGE_ERR_CORRUPT;
            ++t->npoc;
        }
        return XX_IMAGE_OK;
    }
    case 0xFF60: /* PPM: packet headers of all tile-parts */
    case 0xFF61: { /* PPT: packet headers of this tile */
        bool ppm = marker == 0xFF60;
        if (len < 1) return XX_IMAGE_ERR_CORRUPT;
        if (ppm == J->in_tile) return XX_IMAGE_ERR_CORRUPT;
        if (ppm) {
            J->ppm_seg[p[0]].p = p + 1;
            J->ppm_seg[p[0]].len = len - 1;
            J->have_ppm = true;
        } else {
            J->ppt_seg[p[0]].p = p + 1;
            J->ppt_seg[p[0]].len = len - 1;
            J->have_ppt = true;
        }
        return XX_IMAGE_OK;
    }
    default: return XX_IMAGE_OK; /* TLM, PLM, PLT, CRG, COM and unknown: skipped */
    }
}

/* ---- tile set-up ------------------------------------------------------------------------- */

static bool j2k_init_precinct(j2k_dec *J, const j2k_cod *cod, const j2k_res *res, int r, const j2k_band *band, uint32_t pi, uint32_t pj, j2k_precinct *prc)
{
    int ppx = res->ppx, ppy = res->ppy;
    int cbgw = r ? ppx - 1 : ppx, cbgh = r ? ppy - 1 : ppy;
    int cbw = cod->cbw < cbgw ? cod->cbw : cbgw, cbh = cod->cbh < cbgh ? cod->cbh : cbgh;
    int64_t gx0 = (j2k_floorpow2(res->x0, ppx) + pi) << ppx, gy0 = (j2k_floorpow2(res->y0, ppy) + pj) << ppy;
    int64_t px0, py0, px1, py1, cx0, cy0, cx1, cy1;
    if (r) {
        gx0 >>= 1;
        gy0 >>= 1;
    }
    px0 = gx0 > band->x0 ? gx0 : band->x0;
    py0 = gy0 > band->y0 ? gy0 : band->y0;
    px1 = gx0 + ((int64_t)1 << cbgw) < band->x1 ? gx0 + ((int64_t)1 << cbgw) : band->x1;
    py1 = gy0 + ((int64_t)1 << cbgh) < band->y1 ? gy0 + ((int64_t)1 << cbgh) : band->y1;
    prc->cw = prc->ch = 0;
    if (px1 <= px0 || py1 <= py0) return true;
    cx0 = j2k_floorpow2(px0, cbw) << cbw;
    cy0 = j2k_floorpow2(py0, cbh) << cbh;
    cx1 = j2k_ceilpow2(px1, cbw) << cbw;
    cy1 = j2k_ceilpow2(py1, cbh) << cbh;
    prc->cw = (uint32_t)((cx1 - cx0) >> cbw);
    prc->ch = (uint32_t)((cy1 - cy0) >> cbh);
    if ((uint64_t)prc->cw * prc->ch > J2K_MAX_NODES || J->nodes + prc->cw * prc->ch > J2K_MAX_NODES) return false;
    J->nodes += prc->cw * prc->ch;
    prc->cblks = (j2k_cblk *)j2k_alloc(&J->arena, (size_t)prc->cw * prc->ch * sizeof(j2k_cblk));
    if (!prc->cblks) return false;
    for (uint32_t j = 0; j < prc->ch; ++j) {
        for (uint32_t i = 0; i < prc->cw; ++i) {
            j2k_cblk *cb = &prc->cblks[j * prc->cw + i];
            int64_t bx0 = cx0 + ((int64_t)i << cbw), by0 = cy0 + ((int64_t)j << cbh);
            int64_t bx1 = bx0 + ((int64_t)1 << cbw), by1 = by0 + ((int64_t)1 << cbh);
            cb->x0 = (int32_t)(bx0 > px0 ? bx0 : px0);
            cb->y0 = (int32_t)(by0 > py0 ? by0 : py0);
            cb->x1 = (int32_t)(bx1 < px1 ? bx1 : px1);
            cb->y1 = (int32_t)(by1 < py1 ? by1 : py1);
        }
    }
    return j2k_tt_create(&J->arena, &prc->incl, prc->cw, prc->ch) && j2k_tt_create(&J->arena, &prc->zbp, prc->cw, prc->ch);
}

static xx_image_status j2k_init_tile(j2k_dec *J, uint32_t tileno)
{
    const j2k_tcp *tcp = J->tcp;
    uint32_t p = tileno % J->ntx, q = tileno / J->ntx;
    int64_t tx0 = (int64_t)J->tx0 + (int64_t)p * J->tw, ty0 = (int64_t)J->ty0 + (int64_t)q * J->th;
    int64_t tx1 = tx0 + J->tw, ty1 = ty0 + J->th;
    uint64_t area_sum = 0;
    if (tx0 < J->x0) tx0 = J->x0;
    if (ty0 < J->y0) ty0 = J->y0;
    if (tx1 > J->x1) tx1 = J->x1;
    if (ty1 > J->y1) ty1 = J->y1;
    if (tx1 <= tx0 || ty1 <= ty0) return XX_IMAGE_ERR_CORRUPT;
    J->t_x0 = (int32_t)tx0;
    J->t_y0 = (int32_t)ty0;
    J->t_x1 = (int32_t)tx1;
    J->t_y1 = (int32_t)ty1;
    J->nodes = 0;
    J->tc = (j2k_tcomp *)j2k_alloc(&J->arena, J->ncomp * sizeof(j2k_tcomp));
    if (!J->tc) return XX_IMAGE_ERR_MEMORY;
    for (uint32_t c = 0; c < J->ncomp; ++c) {
        j2k_tcomp *tc = &J->tc[c];
        const j2k_cod *cod = &tcp->cod[c];
        const j2k_qcd *qcd = &tcp->qcd[c];
        int nl = cod->nlevels;
        uint64_t w, h;
        tc->x0 = (int32_t)j2k_ceildiv(tx0, J->comp[c].dx);
        tc->y0 = (int32_t)j2k_ceildiv(ty0, J->comp[c].dy);
        tc->x1 = (int32_t)j2k_ceildiv(tx1, J->comp[c].dx);
        tc->y1 = (int32_t)j2k_ceildiv(ty1, J->comp[c].dy);
        tc->nres = nl + 1;
        tc->res = (j2k_res *)j2k_alloc(&J->arena, (size_t)tc->nres * sizeof(j2k_res));
        if (!tc->res) return XX_IMAGE_ERR_MEMORY;
        w = (uint64_t)(tc->x1 - tc->x0);
        h = (uint64_t)(tc->y1 - tc->y0);
        area_sum += w * h;
        if (area_sum > ((uint64_t)1 << 30)) return XX_IMAGE_ERR_LIMIT;
        for (int r = 0; r <= nl; ++r) {
            j2k_res *res = &tc->res[r];
            int lev = nl - r;
            res->x0 = (int32_t)j2k_ceilpow2(tc->x0, lev);
            res->y0 = (int32_t)j2k_ceilpow2(tc->y0, lev);
            res->x1 = (int32_t)j2k_ceilpow2(tc->x1, lev);
            res->y1 = (int32_t)j2k_ceilpow2(tc->y1, lev);
            res->ppx = cod->ppx[r];
            res->ppy = cod->ppy[r];
            res->pw = res->x1 > res->x0 ? (uint32_t)(j2k_ceilpow2(res->x1, res->ppx) - j2k_floorpow2(res->x0, res->ppx)) : 0;
            res->ph = res->y1 > res->y0 ? (uint32_t)(j2k_ceilpow2(res->y1, res->ppy) - j2k_floorpow2(res->y0, res->ppy)) : 0;
            if ((uint64_t)res->pw * res->ph > J2K_MAX_NODES || J->nodes + res->pw * res->ph > J2K_MAX_NODES) return XX_IMAGE_ERR_LIMIT;
            J->nodes += res->pw * res->ph;
            res->ldone = (uint16_t *)j2k_alloc(&J->arena, ((size_t)res->pw * res->ph + 1) * sizeof(uint16_t));
            if (!res->ldone) return XX_IMAGE_ERR_MEMORY;
            memset(res->ldone, 0, ((size_t)res->pw * res->ph + 1) * sizeof(uint16_t));
            res->nbands = r ? 3 : 1;
            for (int b = 0; b < res->nbands; ++b) {
                j2k_band *band = &res->bands[b];
                int orient = r ? b + 1 : 0, nb = r ? nl - r + 1 : nl, bi = r ? 3 * (r - 1) + b + 1 : 0;
                int xob = orient & 1, yob = orient >> 1, expn, gain;
                band->orient = orient;
                if (r == 0) {
                    band->x0 = res->x0;
                    band->y0 = res->y0;
                    band->x1 = res->x1;
                    band->y1 = res->y1;
                } else {
                    int64_t ox = xob ? ((int64_t)1 << (nb - 1)) : 0, oy = yob ? ((int64_t)1 << (nb - 1)) : 0;
                    band->x0 = (int32_t)j2k_ceilpow2((int64_t)tc->x0 - ox, nb);
                    band->y0 = (int32_t)j2k_ceilpow2((int64_t)tc->y0 - oy, nb);
                    band->x1 = (int32_t)j2k_ceilpow2((int64_t)tc->x1 - ox, nb);
                    band->y1 = (int32_t)j2k_ceilpow2((int64_t)tc->y1 - oy, nb);
                    band->off_x = xob ? (uint32_t)(tc->res[r - 1].x1 - tc->res[r - 1].x0) : 0;
                    band->off_y = yob ? (uint32_t)(tc->res[r - 1].y1 - tc->res[r - 1].y0) : 0;
                }
                if (qcd->style == 1) {
                    expn = (int)qcd->expn[0] - (r ? r - 1 : 0);
                    if (expn < 0) expn = 0;
                    band->step = (float)(1.0 + qcd->mant[0] / 2048.0);
                } else {
                    if (bi >= qcd->count) return XX_IMAGE_ERR_CORRUPT;
                    expn = qcd->expn[bi];
                    band->step = (float)(1.0 + qcd->mant[bi] / 2048.0);
                }
                gain = orient == 0 ? 0 : orient == 3 ? 2 : 1;
                band->numbps = expn + qcd->guard - 1;
                band->step = (float)ldexp((double)band->step, (int)J->comp[c].prec + gain - expn);
                if (res->pw && res->ph) {
                    band->precs = (j2k_precinct *)j2k_alloc(&J->arena, (size_t)res->pw * res->ph * sizeof(j2k_precinct));
                    if (!band->precs) return XX_IMAGE_ERR_MEMORY;
                    for (uint32_t pj = 0; pj < res->ph; ++pj)
                        for (uint32_t pi = 0; pi < res->pw; ++pi)
                            if (!j2k_init_precinct(J, cod, res, r, band, pi, pj, &band->precs[pj * res->pw + pi]))
                                return J->arena.failed ? XX_IMAGE_ERR_MEMORY : XX_IMAGE_ERR_LIMIT;
                }
            }
        }
    }
    return XX_IMAGE_OK;
}

/* ---- tier 2: packets ------------------------------------------------------------------------ */

static bool j2k_cblk_add_seg(j2k_dec *J, j2k_cblk *cb, uint8_t style)
{
    j2k_seg *s;
    if (cb->nsegs == cb->segcap) {
        uint32_t cap = cb->segcap ? (uint32_t)cb->segcap * 2 : 2;
        j2k_seg *ns;
        if (cap > 512) return false;
        ns = (j2k_seg *)j2k_alloc(&J->arena, cap * sizeof(j2k_seg));
        if (!ns) return false;
        if (cb->nsegs) memcpy(ns, cb->segs, cb->nsegs * sizeof(j2k_seg));
        cb->segs = ns;
        cb->segcap = (uint16_t)cap;
    }
    s = &cb->segs[cb->nsegs];
    s->len = 0;
    s->passes = 0;
    if (style & 0x04) s->maxpasses = 1; /* termination on each pass */
    else if (style & 0x01) {            /* arithmetic bypass */
        if (cb->nsegs == 0) s->maxpasses = 10;
        else s->maxpasses = (cb->segs[cb->nsegs - 1].maxpasses == 1 || cb->segs[cb->nsegs - 1].maxpasses == 10) ? 2 : 1;
    } else s->maxpasses = 10000;
    ++cb->nsegs;
    return true;
}

static bool j2k_cblk_add_chunk(j2k_dec *J, j2k_cblk *cb, const uint8_t *p, uint32_t len)
{
    if (len == 0) return true;
    if (cb->nchunks == cb->chunkcap) {
        uint32_t cap = cb->chunkcap ? cb->chunkcap * 2 : 2;
        j2k_chunk *nc = (j2k_chunk *)j2k_alloc(&J->arena, cap * sizeof(j2k_chunk));
        if (!nc) return false;
        if (cb->nchunks) memcpy(nc, cb->chunks, cb->nchunks * sizeof(j2k_chunk));
        cb->chunks = nc;
        cb->chunkcap = cap;
    }
    cb->chunks[cb->nchunks].p = p;
    cb->chunks[cb->nchunks].len = len;
    ++cb->nchunks;
    return true;
}

static uint32_t j2k_num_passes(j2k_bio *b)
{
    uint32_t n;
    if (!j2k_bit(b)) return 1;
    if (!j2k_bit(b)) return 2;
    n = j2k_bits(b, 2);
    if (n != 3) return 3 + n;
    n = j2k_bits(b, 5);
    if (n != 31) return 6 + n;
    return 37 + j2k_bits(b, 7);
}

static inline int j2k_floorlog2(uint32_t v)
{
    int l = 0;
    while (v > 1) {
        v >>= 1;
        ++l;
    }
    return l;
}

/* Reads one packet at *pos.  Returns false when the data ends or is corrupt
 * (packet parsing of the tile stops there). */
static bool j2k_read_packet(j2k_dec *J, const uint8_t *d, size_t end, size_t *pos, uint32_t c, int r, uint32_t precno, uint32_t layer)
{
    const j2k_tcp *tcp = J->tcp;
    j2k_res *res = &J->tc[c].res[r];
    uint8_t style = tcp->cod[c].cbstyle;
    j2k_bio b;
    size_t p = *pos;
    if (p >= end) return false;
    if (tcp->sop && end - p >= 6 && d[p] == 0xFF && d[p + 1] == 0x91) p += 6;
    if (J->use_pph) {
        if (J->ph_pos >= J->ph_size) return false;
        b.p = J->ph + J->ph_pos;
        b.end = J->ph + J->ph_size;
    } else {
        b.p = d + p;
        b.end = d + end;
    }
    b.buf = 0;
    b.ct = 0;
    b.eof = false;
    J->npending = 0;
    if (j2k_bit(&b)) {
        for (int bi = 0; bi < res->nbands; ++bi) {
            j2k_band *band = &res->bands[bi];
            j2k_precinct *prc;
            uint32_t ncb;
            if (band->x1 <= band->x0 || band->y1 <= band->y0 || !band->precs) continue;
            prc = &band->precs[precno];
            ncb = prc->cw * prc->ch;
            for (uint32_t k = 0; k < ncb; ++k) {
                j2k_cblk *cb = &prc->cblks[k];
                uint32_t npass, incl;
                if (b.eof) return false;
                if (!cb->included) incl = j2k_tt_decode(&b, &prc->incl, k, layer + 1);
                else incl = j2k_bit(&b);
                if (!incl) continue;
                if (!cb->included) {
                    uint32_t i = 1;
                    while (!j2k_tt_decode(&b, &prc->zbp, k, i)) {
                        if (b.eof || ++i > 80) return false;
                    }
                    cb->zbp = (uint8_t)(i - 1);
                    cb->lblock = 3;
                    cb->included = 1;
                }
                npass = j2k_num_passes(&b);
                while (j2k_bit(&b)) {
                    if (b.eof || ++cb->lblock > 32) return false;
                }
                if ((uint32_t)cb->npasses + npass > 400) return false;
                cb->npasses = (uint16_t)(cb->npasses + npass);
                while (npass > 0) {
                    j2k_seg *s;
                    uint32_t take, len;
                    int bits;
                    if (cb->nsegs == 0 || cb->segs[cb->nsegs - 1].passes >= cb->segs[cb->nsegs - 1].maxpasses) {
                        if (!j2k_cblk_add_seg(J, cb, style)) return false;
                    }
                    s = &cb->segs[cb->nsegs - 1];
                    take = (uint32_t)(s->maxpasses - s->passes);
                    if (take > npass) take = npass;
                    bits = cb->lblock + j2k_floorlog2(take);
                    if (bits > 32) return false;
                    len = j2k_bits(&b, bits);
                    if (b.eof) return false;
                    s->passes = (uint16_t)(s->passes + take);
                    if (len > 0x7fffffffU - s->len) return false;
                    s->len += len;
                    npass -= take;
                    if (J->npending == J->pending_cap) {
                        size_t cap = J->pending_cap ? J->pending_cap * 2 : 256;
                        j2k_pending *np = (j2k_pending *)realloc(J->pending, cap * sizeof(j2k_pending));
                        if (!np) return false;
                        J->pending = np;
                        J->pending_cap = cap;
                    }
                    J->pending[J->npending].cblk = cb;
                    J->pending[J->npending].len = len;
                    ++J->npending;
                }
            }
        }
    }
    if (b.eof) return false;
    j2k_align(&b);
    if (J->use_pph) {
        J->ph_pos = (size_t)(b.p - J->ph);
        if (tcp->eph && J->ph_size - J->ph_pos >= 2 && J->ph[J->ph_pos] == 0xFF && J->ph[J->ph_pos + 1] == 0x92) J->ph_pos += 2;
    } else {
        p = (size_t)(b.p - d);
        if (tcp->eph) {
            if (end - p >= 2 && d[p] == 0xFF && d[p + 1] == 0x92) p += 2;
        }
    }
    for (size_t i = 0; i < J->npending; ++i) {
        uint32_t len = J->pending[i].len;
        bool cut = false;
        if (len > end - p) {
            /* truncated: keep what is there, the block decoder pads the rest */
            j2k_cblk *cb = J->pending[i].cblk;
            uint32_t have = (uint32_t)(end - p);
            j2k_cblk_add_chunk(J, cb, d + p, have);
            cut = true;
            len = have;
        } else if (!j2k_cblk_add_chunk(J, J->pending[i].cblk, d + p, len)) return false;
        p += len;
        if (cut) {
            *pos = end;
            return false;
        }
    }
    *pos = p;
    return true;
}

/* Precinct index of component c, resolution r at reference grid position (x, y); -1 when none starts there. */
static int64_t j2k_precinct_at(const j2k_dec *J, uint32_t c, int r, int64_t x, int64_t y)
{
    const j2k_tcomp *tc = &J->tc[c];
    const j2k_res *res = &tc->res[r];
    int lev = tc->nres - 1 - r;
    int rpx = res->ppx + lev, rpy = res->ppy + lev;
    int64_t dx = J->comp[c].dx, dy = J->comp[c].dy, pi, pj;
    if (res->pw == 0 || res->ph == 0) return -1;
    if (rpx > 40 || rpy > 40) return -1;
    if (!((y % (dy << rpy) == 0) || (y == J->t_y0 && (((int64_t)res->y0 << lev) % ((int64_t)1 << rpy)) != 0))) return -1;
    if (!((x % (dx << rpx) == 0) || (x == J->t_x0 && (((int64_t)res->x0 << lev) % ((int64_t)1 << rpx)) != 0))) return -1;
    pi = j2k_floorpow2(j2k_ceildiv(x, dx << lev), res->ppx) - j2k_floorpow2(res->x0, res->ppx);
    pj = j2k_floorpow2(j2k_ceildiv(y, dy << lev), res->ppy) - j2k_floorpow2(res->y0, res->ppy);
    if (pi < 0 || pj < 0 || pi >= res->pw || pj >= res->ph) return -1;
    return pi + pj * res->pw;
}

/* Reads the packets of one progression volume: layers [0, layers), resolutions [r0, r1), components [c0, c1) in
 * the order `prog`; packets read by an earlier volume are skipped.  False when the data ended. */
static bool j2k_progression(j2k_dec *J, const uint8_t *d, size_t end, size_t *pos, int prog, uint32_t layers, int r0, int r1, uint32_t c0, uint32_t c1, uint64_t *budget)
{
    int64_t step_x = (int64_t)1 << 40, step_y = (int64_t)1 << 40;
    for (uint32_t c = 0; c < J->ncomp; ++c) {
        const j2k_tcomp *tc = &J->tc[c];
        for (int r = 0; r < tc->nres; ++r) {
            int lev = tc->nres - 1 - r;
            int sx = tc->res[r].ppx + lev, sy = tc->res[r].ppy + lev;
            int64_t dx = sx > 32 ? ((int64_t)1 << 40) : ((int64_t)J->comp[c].dx << sx), dy = sy > 32 ? ((int64_t)1 << 40) : ((int64_t)J->comp[c].dy << sy);
            if (dx < step_x) step_x = dx;
            if (dy < step_y) step_y = dy;
        }
    }
#define J2K_PACKET(c, r, p, l)                                                  \
    do {                                                                        \
        j2k_res *res_ = &J->tc[c].res[r];                                       \
        if (res_->ldone[p] == (l)) {                                            \
            if (!j2k_read_packet(J, d, end, pos, (c), (r), (p), (l))) return false; \
            ++res_->ldone[p];                                                   \
        } else {                                                                \
            if (!*budget) return false; /* skipped packets consume no data */  \
            --*budget;                                                          \
        }                                                                       \
    } while (0)
    switch (prog) {
    case 0: /* LRCP */
        for (uint32_t l = 0; l < layers; ++l)
            for (int r = r0; r < r1; ++r)
                for (uint32_t c = c0; c < c1; ++c) {
                    uint32_t np;
                    if (r >= J->tc[c].nres) continue;
                    np = J->tc[c].res[r].pw * J->tc[c].res[r].ph;
                    for (uint32_t p = 0; p < np; ++p) J2K_PACKET(c, r, p, l);
                }
        break;
    case 1: /* RLCP */
        for (int r = r0; r < r1; ++r)
            for (uint32_t l = 0; l < layers; ++l)
                for (uint32_t c = c0; c < c1; ++c) {
                    uint32_t np;
                    if (r >= J->tc[c].nres) continue;
                    np = J->tc[c].res[r].pw * J->tc[c].res[r].ph;
                    for (uint32_t p = 0; p < np; ++p) J2K_PACKET(c, r, p, l);
                }
        break;
    case 2: /* RPCL */
        for (int r = r0; r < r1; ++r)
            for (int64_t y = J->t_y0; y < J->t_y1; y += step_y - (y % step_y))
                for (int64_t x = J->t_x0; x < J->t_x1; x += step_x - (x % step_x))
                    for (uint32_t c = c0; c < c1; ++c) {
                        int64_t p;
                        if (r >= J->tc[c].nres) continue;
                        if (!*budget) return false;
                        --*budget;
                        p = j2k_precinct_at(J, c, r, x, y);
                        if (p < 0) continue;
                        for (uint32_t l = 0; l < layers; ++l) J2K_PACKET(c, r, (uint32_t)p, l);
                    }
        break;
    case 3: /* PCRL */
        for (int64_t y = J->t_y0; y < J->t_y1; y += step_y - (y % step_y))
            for (int64_t x = J->t_x0; x < J->t_x1; x += step_x - (x % step_x))
                for (uint32_t c = c0; c < c1; ++c)
                    for (int r = r0; r < r1 && r < J->tc[c].nres; ++r) {
                        int64_t p;
                        if (!*budget) return false;
                        --*budget;
                        p = j2k_precinct_at(J, c, r, x, y);
                        if (p < 0) continue;
                        for (uint32_t l = 0; l < layers; ++l) J2K_PACKET(c, r, (uint32_t)p, l);
                    }
        break;
    default: /* CPRL */
        for (uint32_t c = c0; c < c1; ++c)
            for (int64_t y = J->t_y0; y < J->t_y1; y += step_y - (y % step_y))
                for (int64_t x = J->t_x0; x < J->t_x1; x += step_x - (x % step_x))
                    for (int r = r0; r < r1 && r < J->tc[c].nres; ++r) {
                        int64_t p;
                        if (!*budget) return false;
                        --*budget;
                        p = j2k_precinct_at(J, c, r, x, y);
                        if (p < 0) continue;
                        for (uint32_t l = 0; l < layers; ++l) J2K_PACKET(c, r, (uint32_t)p, l);
                    }
        break;
    }
#undef J2K_PACKET
    return true;
}

static void j2k_read_packets(j2k_dec *J, const uint8_t *d, size_t end)
{
    const j2k_tcp *tcp = J->tcp;
    size_t pos = 0;
    int maxres = 0;
    uint64_t budget = (uint64_t)1 << 27; /* position checks: bounds the walk over hostile precinct grids */
    for (uint32_t c = 0; c < J->ncomp; ++c)
        if (J->tc[c].nres > maxres) maxres = J->tc[c].nres;
    for (int i = 0; i < tcp->npoc; ++i) {
        uint32_t layers = tcp->poc[i].layers < tcp->layers ? tcp->poc[i].layers : tcp->layers;
        uint32_t c1 = tcp->poc[i].comp1 < J->ncomp ? tcp->poc[i].comp1 : J->ncomp;
        int r1 = tcp->poc[i].res1 < maxres ? tcp->poc[i].res1 : maxres;
        if (!j2k_progression(J, d, end, &pos, tcp->poc[i].prog, layers, tcp->poc[i].res0, r1, tcp->poc[i].comp0, c1, &budget)) return;
    }
    if (!tcp->npoc) (void)j2k_progression(J, d, end, &pos, tcp->prog, tcp->layers, 0, maxres, 0, J->ncomp, &budget);
}

/* ---- tier 1: EBCOT block decoder ---------------------------------------------------------------- */

#define T1_SIG_NE 0x0001
#define T1_SIG_SE 0x0002
#define T1_SIG_SW 0x0004
#define T1_SIG_NW 0x0008
#define T1_SIG_N 0x0010
#define T1_SIG_E 0x0020
#define T1_SIG_S 0x0040
#define T1_SIG_W 0x0080
#define T1_SIG_OTH 0x00FF
#define T1_SGN_N 0x0100
#define T1_SGN_E 0x0200
#define T1_SGN_S 0x0400
#define T1_SGN_W 0x0800
#define T1_SIG 0x1000
#define T1_REFINE 0x2000
#define T1_VISIT 0x4000
#define T1_NEG 0x8000
#define T1_VSC_MASK ((uint16_t)~(T1_SIG_S | T1_SIG_SE | T1_SIG_SW | T1_SGN_S))

#define T1_CTX_SC 9
#define T1_CTX_MAG 14
#define T1_CTX_AGG 17
#define T1_CTX_UNI 18

static void j2k_t1_luts(j2k_dec *J)
{
    for (int f = 0; f < 256; ++f) {
        int h = ((f & T1_SIG_W) != 0) + ((f & T1_SIG_E) != 0);
        int v = ((f & T1_SIG_N) != 0) + ((f & T1_SIG_S) != 0);
        int d = ((f & T1_SIG_NE) != 0) + ((f & T1_SIG_SE) != 0) + ((f & T1_SIG_SW) != 0) + ((f & T1_SIG_NW) != 0);
        for (int o = 0; o < 4; ++o) {
            int n, hh = h, vv = v;
            if (o == 1) {
                hh = v;
                vv = h;
            }
            if (o == 3) {
                int hv = h + v;
                if (d >= 3) n = 8;
                else if (d == 2) n = hv >= 1 ? 7 : 6;
                else if (d == 1) n = hv >= 2 ? 5 : hv == 1 ? 4 : 3;
                else n = hv >= 2 ? 2 : hv;
            } else {
                if (hh == 2) n = 8;
                else if (hh == 1) n = vv >= 1 ? 7 : d >= 1 ? 6 : 5;
                else if (vv == 2) n = 4;
                else if (vv == 1) n = 3;
                else n = d >= 2 ? 2 : d;
            }
            J->zc_lut[o][f] = (uint8_t)n;
        }
    }
    for (int f = 0; f < 256; ++f) {
        /* bit 0 N, 1 E, 2 S, 3 W significant; bits 4..7 their signs (1 = negative) */
        int n = (f & 1) ? ((f & 0x10) ? -1 : 1) : 0, e = (f & 2) ? ((f & 0x20) ? -1 : 1) : 0;
        int s = (f & 4) ? ((f & 0x40) ? -1 : 1) : 0, w = (f & 8) ? ((f & 0x80) ? -1 : 1) : 0;
        int hc = e + w, vc = n + s, x = 0, ctx;
        if (hc > 1) hc = 1;
        if (hc < -1) hc = -1;
        if (vc > 1) vc = 1;
        if (vc < -1) vc = -1;
        if (hc < 0) {
            hc = -hc;
            vc = -vc;
            x = 1;
        }
        if (hc == 0) {
            if (vc < 0) {
                x = 1;
                ctx = 10;
            } else ctx = vc ? 10 : 9;
        } else ctx = vc < 0 ? 11 : vc == 0 ? 12 : 13;
        J->sc_lut[f] = (uint8_t)(ctx | (x << 7));
    }
}

typedef struct j2k_raw {
    const uint8_t *p, *end;
    uint32_t c;
    int ct;
} j2k_raw;

static inline int j2k_raw_bit(j2k_raw *r)
{
    if (r->ct == 0) {
        r->ct = 8;
        if (r->p >= r->end) r->c = 0xff;
        else {
            if (r->c == 0xff) r->ct = 7;
            r->c = *r->p++;
        }
    }
    --r->ct;
    return (int)((r->c >> r->ct) & 1);
}

static inline void j2k_t1_set_sig(uint16_t *fp, int stride, int neg)
{
    uint16_t *np = fp - stride, *sp = fp + stride;
    np[-1] |= T1_SIG_SE;
    np[0] |= (uint16_t)(T1_SIG_S | (neg ? T1_SGN_S : 0));
    np[1] |= T1_SIG_SW;
    fp[-1] |= (uint16_t)(T1_SIG_E | (neg ? T1_SGN_E : 0));
    fp[0] |= (uint16_t)(T1_SIG | (neg ? T1_NEG : 0));
    fp[1] |= (uint16_t)(T1_SIG_W | (neg ? T1_SGN_W : 0));
    sp[-1] |= T1_SIG_NE;
    sp[0] |= (uint16_t)(T1_SIG_N | (neg ? T1_SGN_N : 0));
    sp[1] |= T1_SIG_NW;
}

static void j2k_t1_reset_ctx(uint8_t *cx)
{
    memset(cx, 0, 19);
    cx[0] = 4 << 1;
    cx[T1_CTX_AGG] = 3 << 1;
    cx[T1_CTX_UNI] = 46 << 1;
}

/* Decodes one code-block; the magnitudes (with one fraction bit) land in J->mag, the signs in J->flags. */
static void j2k_t1_decode(j2k_dec *J, const j2k_cblk *cb, int orient, int numbps, uint8_t style)
{
    int w = cb->x1 - cb->x0, h = cb->y1 - cb->y0, stride = w + 2;
    uint16_t *flags = J->flags;
    uint32_t *mag = J->mag;
    const uint8_t *zc = J->zc_lut[orient];
    uint8_t cx[19];
    xx_mqdec mq;
    j2k_raw raw;
    bool vsc = (style & 0x08) != 0, lazy = (style & 0x01) != 0;
    size_t total = 0, off = 0;
    int bpno = numbps - 1, passtype = 2, seg = 0, seg_left = 0;
    bool seg_raw = false;

    memset(flags, 0, (size_t)stride * (size_t)(h + 2) * sizeof(uint16_t));
    memset(mag, 0, (size_t)w * (size_t)h * sizeof(uint32_t));
    for (uint32_t i = 0; i < cb->nchunks; ++i) total += cb->chunks[i].len;
    if (total + 2 > J->cbdata_cap) {
        uint8_t *nb = (uint8_t *)realloc(J->cbdata, total + 4096);
        if (!nb) return;
        J->cbdata = nb;
        J->cbdata_cap = total + 4096;
    }
    for (uint32_t i = 0; i < cb->nchunks; ++i) {
        memcpy(J->cbdata + off, cb->chunks[i].p, cb->chunks[i].len);
        off += cb->chunks[i].len;
    }
    off = 0;
    j2k_t1_reset_ctx(cx);
    memset(&mq, 0, sizeof(mq));
    memset(&raw, 0, sizeof(raw));

    for (int pass = 0; pass < (int)cb->npasses && bpno >= 0; ++pass) {
        bool is_raw = lazy && bpno <= numbps - 1 - 4 && passtype < 2;
        uint32_t one = (uint32_t)3 << bpno, half = (uint32_t)1 << bpno;
        if (seg_left == 0) {
            size_t len;
            if (seg >= cb->nsegs) break;
            len = cb->segs[seg].len;
            if (len > total - off) len = total - off;
            seg_left = cb->segs[seg].passes;
            seg_raw = is_raw;
            if (is_raw) {
                raw.p = J->cbdata + off;
                raw.end = raw.p + len;
                raw.c = 0;
                raw.ct = 0;
            } else xx_mq_init(&mq, J->cbdata + off, len);
            off += len;
            ++seg;
            if (seg_left == 0) continue;
        }
        if (is_raw != seg_raw) break; /* malformed segmentation */
        if (passtype == 0) {
            /* significance propagation */
            for (int k = 0; k < h; k += 4) {
                for (int i = 0; i < w; ++i) {
                    for (int j = k; j < k + 4 && j < h; ++j) {
                        uint16_t *fp = &flags[(j + 1) * stride + i + 1];
                        uint16_t f = *fp;
                        if (vsc && (j & 3) == 3) f &= T1_VSC_MASK;
                        if ((f & T1_SIG_OTH) && !(f & (T1_SIG | T1_VISIT))) {
                            int v, s;
                            if (is_raw) {
                                v = j2k_raw_bit(&raw);
                                s = v ? j2k_raw_bit(&raw) : 0;
                            } else {
                                v = xx_mq_decode(&mq, &cx[zc[f & 0xff]]);
                                if (v) {
                                    uint8_t sc = J->sc_lut[(f >> 4) & 0xff];
                                    s = xx_mq_decode(&mq, &cx[sc & 0x7f]) ^ (sc >> 7);
                                } else s = 0;
                            }
                            if (v) {
                                mag[j * w + i] = one;
                                j2k_t1_set_sig(fp, stride, s);
                            }
                            *fp |= T1_VISIT;
                        }
                    }
                }
            }
        } else if (passtype == 1) {
            /* magnitude refinement */
            for (int k = 0; k < h; k += 4) {
                for (int i = 0; i < w; ++i) {
                    for (int j = k; j < k + 4 && j < h; ++j) {
                        uint16_t *fp = &flags[(j + 1) * stride + i + 1];
                        uint16_t f = *fp;
                        if ((f & (T1_SIG | T1_VISIT)) == T1_SIG) {
                            int v;
                            if (vsc && (j & 3) == 3) f &= T1_VSC_MASK;
                            if (is_raw) v = j2k_raw_bit(&raw);
                            else v = xx_mq_decode(&mq, &cx[(f & T1_REFINE) ? 16 : (f & T1_SIG_OTH) ? 15 : 14]);
                            if (v) mag[j * w + i] += half;
                            else mag[j * w + i] -= half;
                            *fp |= T1_REFINE;
                        }
                    }
                }
            }
        } else {
            /* cleanup */
            for (int k = 0; k < h; k += 4) {
                for (int i = 0; i < w; ++i) {
                    int j = k, runlen = -1;
                    if (k + 3 < h) {
                        uint16_t *fp = &flags[(k + 1) * stride + i + 1];
                        uint16_t f3 = fp[3 * stride];
                        if (vsc) f3 &= T1_VSC_MASK;
                        if (!((fp[0] | fp[stride] | fp[2 * stride] | f3) & (T1_SIG | T1_VISIT | T1_SIG_OTH))) {
                            if (!xx_mq_decode(&mq, &cx[T1_CTX_AGG])) continue;
                            runlen = xx_mq_decode(&mq, &cx[T1_CTX_UNI]);
                            runlen = (runlen << 1) | xx_mq_decode(&mq, &cx[T1_CTX_UNI]);
                            j = k + runlen;
                        }
                    }
                    for (; j < k + 4 && j < h; ++j) {
                        uint16_t *fp = &flags[(j + 1) * stride + i + 1];
                        uint16_t f = *fp;
                        int v;
                        if (vsc && (j & 3) == 3) f &= T1_VSC_MASK;
                        if (runlen >= 0 && j == k + runlen) v = 1;
                        else if (!(f & (T1_SIG | T1_VISIT))) v = xx_mq_decode(&mq, &cx[zc[f & 0xff]]);
                        else v = 0;
                        if (v) {
                            uint8_t sc = J->sc_lut[(f >> 4) & 0xff];
                            int s = xx_mq_decode(&mq, &cx[sc & 0x7f]) ^ (sc >> 7);
                            mag[j * w + i] = one;
                            j2k_t1_set_sig(fp, stride, s);
                        }
                        *fp &= (uint16_t)~T1_VISIT;
                    }
                }
            }
            if (style & 0x20) {
                /* segmentation symbol 1010: read and ignored */
                for (int q = 0; q < 4; ++q) (void)xx_mq_decode(&mq, &cx[T1_CTX_UNI]);
            }
        }
        if (style & 0x02) j2k_t1_reset_ctx(cx);
        --seg_left;
        if (++passtype == 3) {
            passtype = 0;
            --bpno;
        }
    }
}

static void j2k_decode_blocks(j2k_dec *J, uint32_t c)
{
    j2k_tcomp *tc = &J->tc[c];
    const j2k_cod *cod = &J->tcp->cod[c];
    uint32_t tw = (uint32_t)(tc->x1 - tc->x0);
    for (int r = 0; r < tc->nres; ++r) {
        j2k_res *res = &tc->res[r];
        for (int bi = 0; bi < res->nbands; ++bi) {
            j2k_band *band = &res->bands[bi];
            if (!band->precs || band->x1 <= band->x0 || band->y1 <= band->y0) continue;
            for (uint32_t p = 0; p < res->pw * res->ph; ++p) {
                j2k_precinct *prc = &band->precs[p];
                for (uint32_t k = 0; k < prc->cw * prc->ch; ++k) {
                    j2k_cblk *cb = &prc->cblks[k];
                    int w = cb->x1 - cb->x0, h = cb->y1 - cb->y0, roi = J->tcp->roi[c], numbps = band->numbps + roi - cb->zbp;
                    size_t base;
                    if (!cb->included || !cb->npasses || w <= 0 || h <= 0) continue;
                    if (numbps <= 0 || numbps > 31) continue;
                    j2k_t1_decode(J, cb, band->orient, numbps, cod->cbstyle);
                    if (roi) {
                        /* maximum shift: the coefficients of the region were coded shifted up */
                        for (int q = 0; q < w * h; ++q)
                            if ((J->mag[q] >> 1) >> roi) J->mag[q] >>= roi;
                    }
                    base = (size_t)(band->off_y + (uint32_t)(cb->y0 - band->y0)) * tw + band->off_x + (uint32_t)(cb->x0 - band->x0);
                    for (int y = 0; y < h; ++y) {
                        const uint32_t *m = &J->mag[y * w];
                        const uint16_t *f = &J->flags[(y + 1) * (w + 2) + 1];
                        if (tc->idata) {
                            int32_t *dst = tc->idata + base + (size_t)y * tw;
                            for (int x = 0; x < w; ++x) {
                                int32_t v = (int32_t)(m[x] >> 1);
                                dst[x] = (f[x] & T1_NEG) ? -v : v;
                            }
                        } else {
                            float *dst = tc->fdata + base + (size_t)y * tw;
                            float step = band->step * 0.5f;
                            for (int x = 0; x < w; ++x) {
                                float v = (float)m[x] * step;
                                dst[x] = (f[x] & T1_NEG) ? -v : v;
                            }
                        }
                    }
                }
            }
        }
    }
}

/* ---- inverse wavelet transforms ---------------------------------------------------------------- */

static void j2k_lift53(int32_t *a, int n, int cas)
{
    if (n == 1) {
        if (cas) a[0] /= 2;
        return;
    }
    for (int i = cas; i < n; i += 2) {
        int32_t l = a[i > 0 ? i - 1 : i + 1], r = a[i + 1 < n ? i + 1 : i - 1];
        a[i] -= (l + r + 2) >> 2;
    }
    for (int i = 1 - cas; i < n; i += 2) {
        int32_t l = a[i > 0 ? i - 1 : i + 1], r = a[i + 1 < n ? i + 1 : i - 1];
        a[i] += (l + r) >> 1;
    }
}

static inline void j2k_lift97_step(float *a, int n, int start, float k)
{
    for (int i = start; i < n; i += 2) {
        float l = a[i > 0 ? i - 1 : i + 1], r = a[i + 1 < n ? i + 1 : i - 1];
        a[i] -= k * (l + r);
    }
}

static void j2k_lift97(float *a, int n, int cas)
{
    static const float K = 1.230174104914001f, IK = 1.0f / 1.230174104914001f;
    if (n == 1) {
        if (cas) a[0] *= 0.5f;
        return;
    }
    for (int i = cas; i < n; i += 2) a[i] *= K;
    for (int i = 1 - cas; i < n; i += 2) a[i] *= IK;
    j2k_lift97_step(a, n, cas, 0.443506852043971f);
    j2k_lift97_step(a, n, 1 - cas, 0.882911075530934f);
    j2k_lift97_step(a, n, cas, -0.052980118572961f);
    j2k_lift97_step(a, n, 1 - cas, -1.586134342059924f);
}

static bool j2k_idwt(j2k_tcomp *tc)
{
    uint32_t tw = (uint32_t)(tc->x1 - tc->x0), th = (uint32_t)(tc->y1 - tc->y0);
    size_t maxn = tw > th ? tw : th;
    int32_t *ti = NULL;
    float *tf = NULL;
    if (tc->nres < 2 || !tw || !th) return true;
    if (tc->idata) ti = (int32_t *)malloc((maxn + 1) * sizeof(int32_t));
    else tf = (float *)malloc((maxn + 1) * sizeof(float));
    if (!ti && !tf) return false;
    for (int r = 1; r < tc->nres; ++r) {
        const j2k_res *res = &tc->res[r], *low = &tc->res[r - 1];
        int w = res->x1 - res->x0, h = res->y1 - res->y0;
        int sw = low->x1 - low->x0, sh = low->y1 - low->y0;
        int cx = res->x0 & 1, cy = res->y0 & 1;
        if (w <= 0 || h <= 0) continue;
        if (tc->idata) {
            for (int y = 0; y < h; ++y) {
                int32_t *row = tc->idata + (size_t)y * tw;
                for (int i = 0; i < sw; ++i) ti[2 * i + cx] = row[i];
                for (int i = 0; i < w - sw; ++i) ti[2 * i + 1 - cx] = row[sw + i];
                j2k_lift53(ti, w, cx);
                memcpy(row, ti, (size_t)w * sizeof(int32_t));
            }
            for (int x = 0; x < w; ++x) {
                int32_t *col = tc->idata + x;
                for (int i = 0; i < sh; ++i) ti[2 * i + cy] = col[(size_t)i * tw];
                for (int i = 0; i < h - sh; ++i) ti[2 * i + 1 - cy] = col[(size_t)(sh + i) * tw];
                j2k_lift53(ti, h, cy);
                for (int i = 0; i < h; ++i) col[(size_t)i * tw] = ti[i];
            }
        } else {
            for (int y = 0; y < h; ++y) {
                float *row = tc->fdata + (size_t)y * tw;
                for (int i = 0; i < sw; ++i) tf[2 * i + cx] = row[i];
                for (int i = 0; i < w - sw; ++i) tf[2 * i + 1 - cx] = row[sw + i];
                j2k_lift97(tf, w, cx);
                memcpy(row, tf, (size_t)w * sizeof(float));
            }
            for (int x = 0; x < w; ++x) {
                float *col = tc->fdata + x;
                for (int i = 0; i < sh; ++i) tf[2 * i + cy] = col[(size_t)i * tw];
                for (int i = 0; i < h - sh; ++i) tf[2 * i + 1 - cy] = col[(size_t)(sh + i) * tw];
                j2k_lift97(tf, h, cy);
                for (int i = 0; i < h; ++i) col[(size_t)i * tw] = tf[i];
            }
        }
    }
    free(ti);
    free(tf);
    return true;
}

/* ---- tile decoding -------------------------------------------------------------------------------- */

static inline uint8_t j2k_to8(int64_t v, int prec)
{
    int64_t max = ((int64_t)1 << prec) - 1;
    if (v < 0) v = 0;
    if (v > max) v = max;
    if (prec > 8) return (uint8_t)(v >> (prec - 8));
    if (prec == 8) return (uint8_t)v;
    return (uint8_t)((v * 255 + max / 2) / max);
}

static inline uint8_t j2k_clamp8(int v) { return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v); }

/* The column of channel plane k that covers the reference grid column x. */
static inline size_t j2k_plane_x(const j2k_dec *J, int k, uint32_t x)
{
    int64_t sx = (int64_t)(x / J->comp[J->chan[k].comp].dx) - J->cpx0[k];
    if (sx < 0) sx = 0;
    if (sx >= J->cpw[k]) sx = (int64_t)J->cpw[k] - 1;
    return (size_t)sx;
}

/* Stores the decoded tile: every shown channel goes, reduced to 8 bits, into a plane that covers the whole image
 * at the resolution of its component. */
static xx_image_status j2k_output_tile(j2k_dec *J)
{
    for (int k = 0; k < J->nchan; ++k) {
        const j2k_channel *ch = &J->chan[k];
        const j2k_tcomp *tc;
        uint32_t cw, chh;
        int prec;
        int32_t off;
        uint8_t lut8[256];
        bool use_lut = false;
        if (ch->role < 0 || !J->cplane[k]) continue;
        tc = &J->tc[ch->comp];
        if (tc->x1 <= tc->x0 || tc->y1 <= tc->y0) continue;
        cw = (uint32_t)(tc->x1 - tc->x0);
        chh = (uint32_t)(tc->y1 - tc->y0);
        if (tc->x0 < J->cpx0[k] || tc->y0 < J->cpy0[k] || (uint32_t)(tc->x0 - J->cpx0[k]) + cw > J->cpw[k] || (uint32_t)(tc->y0 - J->cpy0[k]) + chh > J->cph[k])
            return XX_IMAGE_ERR_CORRUPT;
        prec = J->comp[ch->comp].prec;
        off = (int32_t)1 << (prec - 1);
        if (ch->pcol >= 0 && J->pal && prec <= 8) {
            int bits = J->pal_bits[ch->pcol];
            for (int i = 0; i < 256; ++i) {
                uint32_t idx = (uint32_t)i < J->pal_n ? (uint32_t)i : J->pal_n - 1;
                lut8[i] = j2k_to8(J->pal[idx * J->pal_cols + (uint32_t)ch->pcol], bits);
            }
            use_lut = true;
        }
        for (uint32_t y = 0; y < chh; ++y) {
            uint8_t *dst = J->cplane[k] + (size_t)((uint32_t)(tc->y0 - J->cpy0[k]) + y) * J->cpw[k] + (uint32_t)(tc->x0 - J->cpx0[k]);
            for (uint32_t x = 0; x < cw; ++x) {
                int64_t v;
                if (tc->idata) v = tc->idata[(size_t)y * cw + x];
                else {
                    float fv = tc->fdata[(size_t)y * cw + x];
                    v = (int64_t)floor((double)fv + 0.5);
                }
                v += off;
                if (use_lut) {
                    if (v < 0) v = 0;
                    if (v > 255) v = 255;
                    dst[x] = lut8[v];
                } else if (ch->pcol >= 0 && J->pal) {
                    uint32_t idx = v < 0 ? 0 : (uint64_t)v >= J->pal_n ? J->pal_n - 1 : (uint32_t)v;
                    dst[x] = j2k_to8(J->pal[idx * J->pal_cols + (uint32_t)ch->pcol], J->pal_bits[ch->pcol]);
                } else dst[x] = j2k_to8(v, prec);
            }
        }
    }
    return XX_IMAGE_OK;
}

/* Writes the area [x0, x1) x [y0, y1) of the reference grid into the frame.  The sample of a subsampled component
 * that covers a position is the one at or before it (as OpenJPEG shows such pictures), also across tile borders;
 * positions before the first sample take the first one. */
static xx_image_status j2k_compose(j2k_dec *J, uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1)
{
    int color[4] = {-1, -1, -1, -1}, alpha = -1, ncolor = 0, cs = J->colorspace;
    bool premult = false;
    for (int k = 0; k < J->nchan; ++k) {
        const j2k_channel *ch = &J->chan[k];
        if (ch->role < 0 || !J->cplane[k]) continue;
        if (ch->role < 4) {
            color[ch->role] = k;
            if (ch->role + 1 > ncolor) ncolor = ch->role + 1;
        } else {
            alpha = k;
            premult = ch->role == 9;
        }
    }
    if (cs == J2K_CS_UNKNOWN) cs = ncolor >= 3 ? J2K_CS_RGB : J2K_CS_GRAY;
    if ((cs == J2K_CS_RGB || cs == J2K_CS_SYCC) && (color[0] < 0 || color[1] < 0 || color[2] < 0)) cs = J2K_CS_GRAY;
    if (cs == J2K_CS_CMYK && (color[0] < 0 || color[1] < 0 || color[2] < 0 || color[3] < 0)) cs = J2K_CS_GRAY;
    if (color[0] < 0) return XX_IMAGE_ERR_CORRUPT;
    for (uint32_t y = y0; y < y1; ++y) {
        uint8_t *dst = J->frame->rgba + ((size_t)(y - J->y0) * J->frame->width + (x0 - J->x0)) * 4;
        const uint8_t *rowp[8] = {0};
        for (int k = 0; k < J->nchan && k < 8; ++k) {
            int64_t sy;
            if (!J->cplane[k] || J->chan[k].role < 0) continue;
            sy = (int64_t)(y / J->comp[J->chan[k].comp].dy) - J->cpy0[k];
            if (sy < 0) sy = 0;
            if (sy >= J->cph[k]) sy = (int64_t)J->cph[k] - 1;
            rowp[k] = J->cplane[k] + (size_t)sy * J->cpw[k];
        }
#define J2K_AT(k) rowp[k][j2k_plane_x(J, (k), x)]
        for (uint32_t x = x0; x < x1; ++x, dst += 4) {
            int a = alpha >= 0 ? J2K_AT(alpha) : 255;
            int r, g, b;
            if (cs == J2K_CS_GRAY) r = g = b = J2K_AT(color[0]);
            else if (cs == J2K_CS_RGB) {
                r = J2K_AT(color[0]);
                g = J2K_AT(color[1]);
                b = J2K_AT(color[2]);
            } else if (cs == J2K_CS_SYCC) {
                double yy = J2K_AT(color[0]), cb = J2K_AT(color[1]) - 128.0, cr = J2K_AT(color[2]) - 128.0;
                r = j2k_clamp8((int)floor(yy + 1.402 * cr + 0.5));
                g = j2k_clamp8((int)floor(yy - 0.344136 * cb - 0.714136 * cr + 0.5));
                b = j2k_clamp8((int)floor(yy + 1.772 * cb + 0.5));
            } else {
                int kk = 255 - J2K_AT(color[3]);
                r = ((255 - J2K_AT(color[0])) * kk + 127) / 255;
                g = ((255 - J2K_AT(color[1])) * kk + 127) / 255;
                b = ((255 - J2K_AT(color[2])) * kk + 127) / 255;
            }
            if (premult && a > 0 && a < 255) {
                r = j2k_clamp8((r * 255 + a / 2) / a);
                g = j2k_clamp8((g * 255 + a / 2) / a);
                b = j2k_clamp8((b * 255 + a / 2) / a);
            }
            dst[0] = (uint8_t)r;
            dst[1] = (uint8_t)g;
            dst[2] = (uint8_t)b;
            dst[3] = (uint8_t)a;
        }
#undef J2K_AT
    }
    return XX_IMAGE_OK;
}

static xx_image_status j2k_decode_tile(j2k_dec *J, uint32_t tileno)
{
    xx_image_status st = XX_IMAGE_OK;
    uint8_t *joined = NULL;
    const uint8_t *data = NULL;
    size_t size = 0, nparts = 0;
    j2k_tcp *tcp = J->tcp;

    memcpy(tcp, J->main_tcp, sizeof(*tcp));
    memset(tcp->coc_set, 0, sizeof(tcp->coc_set));
    memset(tcp->qcc_set, 0, sizeof(tcp->qcc_set));
    tcp->poc_local = 0;
    J->in_tile = true;
    J->pph_size = 0;
    J->use_pph = false;
    J->have_ppt = false;
    memset(J->ppt_seg, 0, sizeof(J->ppt_seg));
    if (J->ppm && !J->ppm_flat) {
        /* this tile's share of the main header's packed packet headers: one length-prefixed run per tile-part, in file order */
        size_t at = 0;
        for (size_t i = 0; i < J->nparts; ++i) {
            size_t len;
            uint8_t *grown;
            if (J->ppm_size - at < 4) break;
            len = xx_image_rd_u32be(J->ppm + at);
            at += 4;
            if (len > J->ppm_size - at) len = J->ppm_size - at;
            if (J->parts[i].tile == tileno && len) {
                grown = (uint8_t *)realloc(J->pph, J->pph_size + len);
                if (!grown) return XX_IMAGE_ERR_MEMORY;
                J->pph = grown;
                memcpy(J->pph + J->pph_size, J->ppm + at, len);
                J->pph_size += len;
            }
            at += len;
        }
        J->use_pph = true;
    }
    for (int32_t i = J->first_part[tileno]; i >= 0; i = J->parts[i].next) {
        const j2k_part *pt = &J->parts[i];
        size_t p = pt->hdr;
        while (p + 4 <= pt->data - 2) {
            uint16_t marker = xx_image_rd_u16be(J->d + p);
            size_t len = xx_image_rd_u16be(J->d + p + 2);
            if (marker >= 0xFF30 && marker <= 0xFF3F) {
                p += 2;
                continue;
            }
            if (len < 2 || p + 2 + len > pt->data - 2) break;
            st = j2k_apply_marker(J, tcp, marker, J->d + p + 4, len - 2);
            if (st != XX_IMAGE_OK) return st;
            p += 2 + len;
        }
        size += pt->end - pt->data;
        ++nparts;
    }
    if (nparts == 0) return XX_IMAGE_ERR_CORRUPT;
    if (J->have_ppt) {
        size_t total = 0, at = 0;
        uint8_t *grown;
        for (int z = 0; z < 256; ++z) total += J->ppt_seg[z].len;
        grown = (uint8_t *)realloc(J->pph, total ? total : 1);
        if (!grown) return XX_IMAGE_ERR_MEMORY;
        J->pph = grown;
        for (int z = 0; z < 256; ++z) {
            if (J->ppt_seg[z].len) memcpy(J->pph + at, J->ppt_seg[z].p, J->ppt_seg[z].len);
            at += J->ppt_seg[z].len;
        }
        J->pph_size = total;
        J->use_pph = true;
    }
    J->ph = J->pph;
    J->ph_size = J->pph_size;
    J->ph_pos = 0;
    if (J->ppm_flat && !J->have_ppt) {
        /* one stream for all tiles, read on from where the tile before stopped */
        J->ph = J->ppm;
        J->ph_size = J->ppm_size;
        J->ph_pos = J->ppm_pos;
        J->use_pph = true;
    }
    if (nparts == 1) data = J->d + J->parts[J->first_part[tileno]].data;
    else {
        size_t at = 0;
        joined = (uint8_t *)malloc(size ? size : 1);
        if (!joined) return XX_IMAGE_ERR_MEMORY;
        for (int32_t i = J->first_part[tileno]; i >= 0; i = J->parts[i].next) {
            memcpy(joined + at, J->d + J->parts[i].data, J->parts[i].end - J->parts[i].data);
            at += J->parts[i].end - J->parts[i].data;
        }
        data = joined;
    }
    if (tcp->mct && J->ncomp >= 3) {
        /* the component transform needs three equal components */
        if (J->comp[0].dx != J->comp[1].dx || J->comp[0].dx != J->comp[2].dx || J->comp[0].dy != J->comp[1].dy || J->comp[0].dy != J->comp[2].dy ||
            tcp->cod[0].reversible != tcp->cod[1].reversible || tcp->cod[0].reversible != tcp->cod[2].reversible) {
            st = XX_IMAGE_ERR_CORRUPT;
            goto done;
        }
    }
    st = j2k_init_tile(J, tileno);
    if (st != XX_IMAGE_OK) goto done;
    j2k_read_packets(J, data, size);
    if (J->ppm_flat && J->ph == J->ppm) J->ppm_pos = J->ph_pos;
    if (J->arena.failed) {
        st = XX_IMAGE_ERR_MEMORY;
        goto done;
    }
    /* which components are shown (the first three always travel together under the component transform) */
    for (int k = 0; k < J->nchan; ++k)
        if (J->chan[k].role >= 0) J->tc[J->chan[k].comp].used = true;
    if (tcp->mct && J->ncomp >= 3 && (J->tc[0].used || J->tc[1].used || J->tc[2].used)) J->tc[0].used = J->tc[1].used = J->tc[2].used = true;
    for (uint32_t c = 0; c < J->ncomp; ++c) {
        j2k_tcomp *tc = &J->tc[c];
        size_t count = (size_t)(tc->x1 - tc->x0) * (size_t)(tc->y1 - tc->y0);
        if (!tc->used) continue;
        if (tcp->cod[c].reversible) tc->idata = (int32_t *)calloc(count ? count : 1, sizeof(int32_t));
        else tc->fdata = (float *)calloc(count ? count : 1, sizeof(float));
        if (!tc->idata && !tc->fdata) {
            st = XX_IMAGE_ERR_MEMORY;
            goto done;
        }
        j2k_decode_blocks(J, c);
        if (!j2k_idwt(tc)) {
            st = XX_IMAGE_ERR_MEMORY;
            goto done;
        }
    }
    if (tcp->mct && J->ncomp >= 3 && J->tc[0].used) {
        size_t count = (size_t)(J->tc[0].x1 - J->tc[0].x0) * (size_t)(J->tc[0].y1 - J->tc[0].y0);
        size_t c1 = (size_t)(J->tc[1].x1 - J->tc[1].x0) * (size_t)(J->tc[1].y1 - J->tc[1].y0);
        size_t c2 = (size_t)(J->tc[2].x1 - J->tc[2].x0) * (size_t)(J->tc[2].y1 - J->tc[2].y0);
        if (c1 == count && c2 == count) {
            if (J->tc[0].idata) {
                int32_t *y0 = J->tc[0].idata, *y1 = J->tc[1].idata, *y2 = J->tc[2].idata;
                for (size_t i = 0; i < count; ++i) {
                    int32_t g = y0[i] - ((y1[i] + y2[i]) >> 2);
                    int32_t r = y2[i] + g, b = y1[i] + g;
                    y0[i] = r;
                    y1[i] = g;
                    y2[i] = b;
                }
            } else {
                float *y0 = J->tc[0].fdata, *y1 = J->tc[1].fdata, *y2 = J->tc[2].fdata;
                for (size_t i = 0; i < count; ++i) {
                    float y = y0[i], cb = y1[i], cr = y2[i];
                    y0[i] = y + 1.402f * cr;
                    y1[i] = y - 0.34413f * cb - 0.71414f * cr;
                    y2[i] = y + 1.772f * cb;
                }
            }
        }
    }
    st = j2k_output_tile(J);
done:
    for (uint32_t c = 0; J->tc && c < J->ncomp; ++c) {
        free(J->tc[c].idata);
        free(J->tc[c].fdata);
    }
    J->tc = NULL;
    j2k_arena_free(&J->arena);
    free(joined);
    return st;
}

/* ---- codestream ------------------------------------------------------------------------------------- */

static xx_image_status j2k_decode(j2k_dec *J, const xx_image_load_options *o, xx_image *img)
{
    const uint8_t *d = J->d;
    size_t n = J->n, p;
    bool have_siz = false, have_cod = false, have_qcd = false;
    xx_image_status st;
    uint32_t w, h, good = 0, ntiles;
    uint8_t *tile_ok;
    xx_image_status tile_err = XX_IMAGE_ERR_CORRUPT;

    if (n < 4 || d[0] != 0xFF || d[1] != 0x4F) return XX_IMAGE_ERR_FORMAT;
    p = 2;
    /* main header */
    for (;;) {
        uint16_t marker;
        size_t len;
        if (p + 4 > n) return XX_IMAGE_ERR_CORRUPT;
        marker = xx_image_rd_u16be(d + p);
        if (marker == 0xFF90) break; /* SOT */
        if (marker < 0xFF00) return XX_IMAGE_ERR_CORRUPT;
        if (marker >= 0xFF30 && marker <= 0xFF3F) {
            p += 2; /* reserved markers without a segment */
            continue;
        }
        len = xx_image_rd_u16be(d + p + 2);
        if (len < 2 || p + 2 + len > n) return XX_IMAGE_ERR_CORRUPT;
        if (marker == 0xFF51) { /* SIZ */
            const uint8_t *s = d + p + 4;
            uint32_t rsiz;
            if (have_siz || len < 41) return XX_IMAGE_ERR_CORRUPT;
            rsiz = xx_image_rd_u16be(s);
            if (rsiz & 0x4000) return XX_IMAGE_ERR_UNSUPPORTED; /* HTJ2K */
            J->x1 = xx_image_rd_u32be(s + 2);
            J->y1 = xx_image_rd_u32be(s + 6);
            J->x0 = xx_image_rd_u32be(s + 10);
            J->y0 = xx_image_rd_u32be(s + 14);
            J->tw = xx_image_rd_u32be(s + 18);
            J->th = xx_image_rd_u32be(s + 22);
            J->tx0 = xx_image_rd_u32be(s + 26);
            J->ty0 = xx_image_rd_u32be(s + 30);
            J->ncomp = xx_image_rd_u16be(s + 34);
            if (J->ncomp == 0 || len < 38 + 3 * (size_t)J->ncomp) return XX_IMAGE_ERR_CORRUPT;
            if (J->ncomp > J2K_MAX_COMPS) return XX_IMAGE_ERR_UNSUPPORTED;
            if (J->x1 > 0x7fffffffU || J->y1 > 0x7fffffffU || J->x0 >= J->x1 || J->y0 >= J->y1 || !J->tw || !J->th) return XX_IMAGE_ERR_CORRUPT;
            if (J->tx0 > J->x0 || J->ty0 > J->y0 || (uint64_t)J->tx0 + J->tw <= J->x0 || (uint64_t)J->ty0 + J->th <= J->y0) return XX_IMAGE_ERR_CORRUPT;
            /* a tile larger than the image is one tile: keep the numbers small */
            if ((uint64_t)J->tx0 + J->tw >= J->x1) J->tw = J->x1 - J->tx0;
            if ((uint64_t)J->ty0 + J->th >= J->y1) J->th = J->y1 - J->ty0;
            for (uint32_t c = 0; c < J->ncomp; ++c) {
                const uint8_t *q = s + 36 + 3 * c;
                J->comp[c].prec = (uint8_t)((q[0] & 0x7f) + 1);
                J->comp[c].is_signed = (q[0] & 0x80) != 0;
                J->comp[c].dx = q[1];
                J->comp[c].dy = q[2];
                if (!q[1] || !q[2]) return XX_IMAGE_ERR_CORRUPT;
                if (J->comp[c].prec > 24) return XX_IMAGE_ERR_UNSUPPORTED;
            }
            have_siz = true;
        } else if (marker == 0xFF52 || marker == 0xFF53 || marker == 0xFF5C || marker == 0xFF5D || marker == 0xFF5E || marker == 0xFF5F || marker == 0xFF60 ||
                   marker == 0xFF61) {
            if (!have_siz) return XX_IMAGE_ERR_CORRUPT;
            st = j2k_apply_marker(J, J->main_tcp, marker, d + p + 4, len - 2);
            if (st != XX_IMAGE_OK) return st;
            if (marker == 0xFF52) have_cod = true;
            if (marker == 0xFF5C) have_qcd = true;
        }
        p += 2 + len;
    }
    if (!have_siz || !have_cod || !have_qcd) return XX_IMAGE_ERR_CORRUPT;
    w = J->x1 - J->x0;
    h = J->y1 - J->y0;
    st = xx_image_check_dimensions(w, h, o);
    if (st != XX_IMAGE_OK) return st;
    {
        uint64_t ntx = ((uint64_t)J->x1 - J->tx0 + J->tw - 1) / J->tw, nty = ((uint64_t)J->y1 - J->ty0 + J->th - 1) / J->th;
        if (ntx * nty > 65535) return XX_IMAGE_ERR_CORRUPT;
        J->ntx = (uint32_t)ntx;
        J->nty = (uint32_t)nty;
        ntiles = (uint32_t)(ntx * nty);
    }
    /* channel mapping checks against the real component count */
    for (int k = 0; k < J->nchan; ++k)
        if (J->chan[k].comp >= J->ncomp) return XX_IMAGE_ERR_CORRUPT;

    /* tile-part index */
    J->first_part = (int32_t *)malloc((size_t)ntiles * sizeof(int32_t));
    if (!J->first_part) return XX_IMAGE_ERR_MEMORY;
    for (uint32_t i = 0; i < ntiles; ++i) J->first_part[i] = -1;
    {
        int32_t *last = (int32_t *)malloc((size_t)ntiles * sizeof(int32_t));
        if (!last) return XX_IMAGE_ERR_MEMORY;
        while (p + 12 <= n && d[p] == 0xFF && d[p + 1] == 0x90) {
            uint32_t tile = xx_image_rd_u16be(d + p + 4), psot = xx_image_rd_u32be(d + p + 6);
            size_t end = n, q = p + 12, sod = 0;
            if (xx_image_rd_u16be(d + p + 2) != 10) break;
            if (psot) {
                if (psot < 14) break;
                if (psot < n - p) end = p + psot;
            } else if (n >= 2 && d[n - 2] == 0xFF && d[n - 1] == 0xD9) end = n - 2;
            while (q + 2 <= end) {
                uint16_t marker = xx_image_rd_u16be(d + q);
                size_t len;
                if (marker == 0xFF93) {
                    sod = q + 2;
                    break;
                }
                if (marker >= 0xFF30 && marker <= 0xFF3F) {
                    q += 2;
                    continue;
                }
                if (q + 4 > end) break;
                len = xx_image_rd_u16be(d + q + 2);
                if (marker < 0xFF00 || len < 2 || q + 2 + len > end) break;
                q += 2 + len;
            }
            if (!sod) break;
            if (tile < ntiles) {
                j2k_part *pt;
                if (J->nparts == J->part_cap) {
                    size_t cap = J->part_cap ? J->part_cap * 2 : 16;
                    j2k_part *np = (j2k_part *)realloc(J->parts, cap * sizeof(j2k_part));
                    if (!np) {
                        free(last);
                        return XX_IMAGE_ERR_MEMORY;
                    }
                    J->parts = np;
                    J->part_cap = cap;
                }
                pt = &J->parts[J->nparts];
                pt->tile = tile;
                pt->hdr = p + 12;
                pt->data = sod;
                pt->end = end;
                pt->next = -1;
                if (J->first_part[tile] < 0) J->first_part[tile] = (int32_t)J->nparts;
                else J->parts[last[tile]].next = (int32_t)J->nparts;
                last[tile] = (int32_t)J->nparts;
                ++J->nparts;
            }
            p = end;
        }
        free(last);
    }
    if (J->nparts == 0) return XX_IMAGE_ERR_CORRUPT;

    /* default channels for a raw codestream or a JP2 without cmap / cdef */
    if (J->nchan == 0) {
        int ncolor;
        J->nchan = J->ncomp > 4 ? 4 : (int)J->ncomp;
        if (J->colorspace == J2K_CS_GRAY) ncolor = 1;
        else if (J->colorspace == J2K_CS_CMYK) ncolor = 4;
        else if ((J->colorspace == J2K_CS_RGB || J->colorspace == J2K_CS_SYCC) && J->nchan >= 3) ncolor = 3;
        else ncolor = J->nchan <= 2 ? 1 : 3; /* also a colour box that claims RGB for one or two components */
        if (ncolor > J->nchan) ncolor = J->nchan;
        for (int k = 0; k < J->nchan; ++k) {
            J->chan[k].comp = (uint16_t)k;
            J->chan[k].pcol = -1;
            J->chan[k].role = (int8_t)(k < ncolor ? k : k == ncolor ? 8 : -1);
        }
    }
    if (J->colorspace == J2K_CS_UNKNOWN && J->ncomp >= 3 && J->comp[0].dx == 1 && J->comp[0].dy == 1 &&
        (J->comp[1].dx > 1 || J->comp[1].dy > 1) && J->comp[1].dx == J->comp[2].dx && J->comp[1].dy == J->comp[2].dy)
        J->colorspace = J2K_CS_SYCC; /* subsampled chroma without a colour box: YCbCr */
    J->has_alpha = false;
    for (int k = 0; k < J->nchan; ++k)
        if (J->chan[k].role >= 8) J->has_alpha = true;

    J->frame = xx_image_add_frame(img, w, h);
    if (!J->frame) return XX_IMAGE_ERR_MEMORY;
    j2k_t1_luts(J);
    for (int k = 0; k < J->nchan && k < 8; ++k) {
        const j2k_comp_info *ci = &J->comp[J->chan[k].comp];
        if (J->chan[k].role < 0) continue;
        J->cpx0[k] = (int32_t)j2k_ceildiv(J->x0, ci->dx);
        J->cpy0[k] = (int32_t)j2k_ceildiv(J->y0, ci->dy);
        J->cpw[k] = (uint32_t)(j2k_ceildiv(J->x1, ci->dx) - J->cpx0[k]);
        J->cph[k] = (uint32_t)(j2k_ceildiv(J->y1, ci->dy) - J->cpy0[k]);
        if (j2k_ceildiv(J->x1, ci->dx) <= J->cpx0[k] || j2k_ceildiv(J->y1, ci->dy) <= J->cpy0[k]) continue; /* a component without one sample */
        J->cplane[k] = (uint8_t *)calloc((size_t)J->cpw[k] * J->cph[k], 1);
        if (!J->cplane[k]) return XX_IMAGE_ERR_MEMORY;
    }
    if (J->have_ppm) {
        size_t total = 0, at = 0;
        for (int z = 0; z < 256; ++z) total += J->ppm_seg[z].len;
        J->ppm = (uint8_t *)malloc(total ? total : 1);
        if (!J->ppm) return XX_IMAGE_ERR_MEMORY;
        for (int z = 0; z < 256; ++z) {
            if (J->ppm_seg[z].len) memcpy(J->ppm + at, J->ppm_seg[z].p, J->ppm_seg[z].len);
            at += J->ppm_seg[z].len;
        }
        J->ppm_size = total;
    }
    if (J->ppm) {
        /* PPM: the standard has one length-prefixed run of packet headers per tile-part.  Old writers (the class
         * files g3 / g4) prefix other units; then the runs are joined into one stream that the tiles read in order. */
        size_t at = 0, runs = 0, out = 0;
        while (J->ppm_size - at >= 4) {
            size_t len = xx_image_rd_u32be(J->ppm + at);
            at += 4;
            at += len > J->ppm_size - at ? J->ppm_size - at : len;
            ++runs;
        }
        if (runs != J->nparts) {
            at = 0;
            while (J->ppm_size - at >= 4) {
                size_t len = xx_image_rd_u32be(J->ppm + at);
                at += 4;
                if (len > J->ppm_size - at) len = J->ppm_size - at;
                memmove(J->ppm + out, J->ppm + at, len);
                out += len;
                at += len;
            }
            J->ppm_size = out;
            J->ppm_flat = true;
        }
    }
    tile_ok = (uint8_t *)calloc(ntiles, 1);
    if (!tile_ok) return XX_IMAGE_ERR_MEMORY;
    for (uint32_t t = 0; t < ntiles; ++t) {
        if (J->first_part[t] < 0) continue;
        st = j2k_decode_tile(J, t);
        if (st == XX_IMAGE_OK) {
            ++good;
            tile_ok[t] = 1;
        } else if (st == XX_IMAGE_ERR_MEMORY) {
            free(tile_ok);
            return st;
        } else if (tile_err == XX_IMAGE_ERR_CORRUPT) tile_err = st;
    }
    st = good ? XX_IMAGE_OK : tile_err;
    /* the tiles that were not decoded stay transparent */
    for (uint32_t t = 0; t < ntiles && st == XX_IMAGE_OK; ++t) {
        uint64_t tx0 = (uint64_t)J->tx0 + (uint64_t)(t % J->ntx) * J->tw, ty0 = (uint64_t)J->ty0 + (uint64_t)(t / J->ntx) * J->th;
        uint64_t tx1 = tx0 + J->tw, ty1 = ty0 + J->th;
        if (tx0 < J->x0) tx0 = J->x0;
        if (ty0 < J->y0) ty0 = J->y0;
        if (tx1 > J->x1) tx1 = J->x1;
        if (ty1 > J->y1) ty1 = J->y1;
        if (!tile_ok[t] && J->first_part[t] < 0) {
            /* a tile without data is complete when no shown component has a sample in it: it shows its neighbours' */
            bool empty = true;
            for (int k = 0; k < J->nchan && k < 8; ++k) {
                const j2k_comp_info *ci = &J->comp[J->chan[k].comp];
                if (J->chan[k].role < 0) continue;
                if (j2k_ceildiv((int64_t)tx0, ci->dx) < j2k_ceildiv((int64_t)tx1, ci->dx) && j2k_ceildiv((int64_t)ty0, ci->dy) < j2k_ceildiv((int64_t)ty1, ci->dy)) empty = false;
            }
            if (empty) tile_ok[t] = 1;
        }
        if (!tile_ok[t]) continue;
        if (tx0 < tx1 && ty0 < ty1) st = j2k_compose(J, (uint32_t)tx0, (uint32_t)ty0, (uint32_t)tx1, (uint32_t)ty1);
    }
    free(tile_ok);
    if (st != XX_IMAGE_OK) return st;

    {
        const j2k_tcp *t = J->main_tcp;
        static const char *const prog[5] = {"LRCP", "RLCP", "RPCL", "PCRL", "CPRL"};
        img->info.channels = J->ncomp;
        img->info.bits_per_sample = J->comp[0].prec;
        img->info.bits_per_pixel = 0;
        for (uint32_t c = 0; c < J->ncomp; ++c) img->info.bits_per_pixel += J->comp[c].prec;
        img->info.has_alpha = J->has_alpha;
        img->info.is_compressed = true;
        img->info.is_lossy = !t->cod[0].reversible;
        img->info.palette_entries = J->pal_n;
        if (J->pal) img->info.color_model = XX_IMAGE_COLOR_INDEXED;
        else if (J->colorspace == J2K_CS_CMYK) img->info.color_model = XX_IMAGE_COLOR_CMYK;
        else if (J->colorspace == J2K_CS_SYCC) img->info.color_model = XX_IMAGE_COLOR_YCBCR;
        else if (J->colorspace == J2K_CS_GRAY || J->ncomp <= 2) img->info.color_model = J->has_alpha ? XX_IMAGE_COLOR_GRAY_ALPHA : XX_IMAGE_COLOR_GRAY;
        else img->info.color_model = J->has_alpha ? XX_IMAGE_COLOR_RGBA : XX_IMAGE_COLOR_RGB;
        XX_IMAGE_SET_STR(img->info.compression, t->cod[0].reversible ? "JPEG 2000 5/3 reversible" : "JPEG 2000 9/7 irreversible");
        if (!o->skip_metadata) {
            xx_image_add_prop_uint(img, "J2K", "components", J->ncomp);
            xx_image_add_prop_uint(img, "J2K", "precision", J->comp[0].prec);
            xx_image_add_prop_bool(img, "J2K", "signed", J->comp[0].is_signed);
            xx_image_add_prop_uint(img, "J2K", "tiles", ntiles);
            xx_image_add_prop_uint(img, "J2K", "tile width", J->tw);
            xx_image_add_prop_uint(img, "J2K", "tile height", J->th);
            xx_image_add_prop_uint(img, "J2K", "decomposition levels", t->cod[0].nlevels);
            xx_image_add_prop_uint(img, "J2K", "quality layers", t->layers);
            xx_image_add_prop_text(img, "J2K", "progression", prog[t->prog]);
            xx_image_add_prop_text(img, "J2K", "wavelet", t->cod[0].reversible ? "5/3 reversible" : "9/7 irreversible");
            xx_image_add_prop_bool(img, "J2K", "component transform", t->mct != 0);
            xx_image_add_prop_uint(img, "J2K", "code-block style", t->cod[0].cbstyle);
        }
    }
    return XX_IMAGE_OK;
}

/* ---- JP2 boxes ------------------------------------------------------------------------------------- */

static const uint8_t jp2_signature[12] = {0, 0, 0, 12, 'j', 'P', ' ', ' ', 0x0D, 0x0A, 0x87, 0x0A};

static int jp2_probe(const uint8_t *d, size_t n)
{
    if (n >= 12 && memcmp(d, jp2_signature, 12) == 0) return 100;
    if (n >= 6 && d[0] == 0xFF && d[1] == 0x4F && d[2] == 0xFF && d[3] == 0x51) return 90;
    return 0;
}

/* Reads a box header at p (inside [p, end)); false when malformed. */
static bool jp2_box(const uint8_t *d, size_t end, size_t p, uint32_t *type, size_t *body, size_t *next)
{
    uint64_t len;
    size_t head = 8;
    if (end - p < 8 || p > end) return false;
    len = xx_image_rd_u32be(d + p);
    *type = xx_image_rd_u32be(d + p + 4);
    if (len == 1) {
        if (end - p < 16) return false;
        len = ((uint64_t)xx_image_rd_u32be(d + p + 8) << 32) | xx_image_rd_u32be(d + p + 12);
        head = 16;
    } else if (len == 0) len = end - p;
    if (len < head || len > end - p) return false;
    *body = p + head;
    *next = p + (size_t)len;
    return true;
}

static xx_image_status jp2_parse_header(j2k_dec *J, const uint8_t *d, size_t p, size_t end, xx_image *img, bool props)
{
    bool have_colr = false, have_cmap = false;
    uint16_t cdef_n = 0;
    const uint8_t *cdef = NULL, *cmap = NULL;
    size_t cmap_n = 0;
    while (p < end) {
        uint32_t type;
        size_t body, next, len;
        if (!jp2_box(d, end, p, &type, &body, &next)) break;
        len = next - body;
        if (type == 0x636F6C72 && !have_colr && len >= 3) { /* colr */
            if (d[body] == 1 && len >= 7) {
                uint32_t cs = xx_image_rd_u32be(d + body + 3);
                J->colorspace = cs == 16 ? J2K_CS_RGB : cs == 17 ? J2K_CS_GRAY : cs == 18 ? J2K_CS_SYCC : cs == 12 ? J2K_CS_CMYK : J2K_CS_UNKNOWN;
                if (props) xx_image_add_prop_uint(img, "JP2", "enumerated colour space", cs);
            } else if (d[body] == 2 && props) xx_image_add_prop_bytes(img, "JP2", "ICC profile", d + body + 3, len - 3);
            have_colr = true;
        } else if (type == 0x70636C72 && !J->pal && len >= 3) { /* pclr */
            uint32_t ne = xx_image_rd_u16be(d + body), npc = d[body + 2];
            size_t q = body + 3 + npc;
            if (ne == 0 || ne > 1024 || npc == 0 || npc > 8 || len < 3 + (size_t)npc) return XX_IMAGE_ERR_CORRUPT;
            J->pal = (uint32_t *)calloc((size_t)ne * npc, sizeof(uint32_t));
            if (!J->pal) return XX_IMAGE_ERR_MEMORY;
            J->pal_n = ne;
            J->pal_cols = npc;
            for (uint32_t i = 0; i < npc; ++i) {
                J->pal_bits[i] = (uint8_t)((d[body + 3 + i] & 0x7f) + 1);
                if (J->pal_bits[i] > 32) return XX_IMAGE_ERR_CORRUPT;
            }
            for (uint32_t e = 0; e < ne; ++e) {
                for (uint32_t i = 0; i < npc; ++i) {
                    uint32_t bytes = (uint32_t)(J->pal_bits[i] + 7) / 8, v = 0;
                    if (q + bytes > next) return XX_IMAGE_ERR_CORRUPT;
                    for (uint32_t k = 0; k < bytes; ++k) v = (v << 8) | d[q++];
                    J->pal[e * npc + i] = v;
                }
            }
        } else if (type == 0x636D6170 && !have_cmap) { /* cmap */
            cmap = d + body;
            cmap_n = len / 4;
            have_cmap = true;
        } else if (type == 0x63646566 && !cdef && len >= 2) { /* cdef */
            cdef_n = xx_image_rd_u16be(d + body);
            if ((size_t)cdef_n * 6 + 2 > len) return XX_IMAGE_ERR_CORRUPT;
            cdef = d + body + 2;
        }
        p = next;
    }
    if (J->pal && !have_cmap) {
        free(J->pal);
        J->pal = NULL;
        J->pal_n = 0;
    }
    if (have_cmap && J->pal) {
        J->nchan = cmap_n > 8 ? 8 : (int)cmap_n;
        for (int k = 0; k < J->nchan; ++k) {
            J->chan[k].comp = xx_image_rd_u16be(cmap + k * 4);
            J->chan[k].pcol = cmap[k * 4 + 2] == 1 ? (int16_t)cmap[k * 4 + 3] : -1;
            if (J->chan[k].pcol >= (int)J->pal_cols) return XX_IMAGE_ERR_CORRUPT;
            J->chan[k].role = -1;
        }
    }
    if (cdef || J->nchan) {
        int ncolor;
        int free_color = 0;
        if (!J->nchan) {
            /* channels are the components; the count is checked later against SIZ */
            uint32_t maxc = 0;
            for (uint16_t i = 0; i < cdef_n; ++i) {
                uint32_t cn = xx_image_rd_u16be(cdef + i * 6);
                if (cn > maxc) maxc = cn;
            }
            if (maxc >= 8) return XX_IMAGE_ERR_UNSUPPORTED;
            J->nchan = (int)maxc + 1;
            for (int k = 0; k < J->nchan; ++k) {
                J->chan[k].comp = (uint16_t)k;
                J->chan[k].pcol = -1;
                J->chan[k].role = -1;
            }
        }
        if (cdef) {
            for (uint16_t i = 0; i < cdef_n; ++i) {
                uint32_t cn = xx_image_rd_u16be(cdef + i * 6), typ = xx_image_rd_u16be(cdef + i * 6 + 2), asoc = xx_image_rd_u16be(cdef + i * 6 + 4);
                if (cn >= (uint32_t)J->nchan) continue;
                if (typ == 0 && asoc >= 1 && asoc <= 4) J->chan[cn].role = (int8_t)(asoc - 1);
                else if (typ == 0 && asoc == 0 && free_color < 4) J->chan[cn].role = (int8_t)free_color; /* "the whole image": files use it for gray */
                else if ((typ == 1 || typ == 2) && asoc <= 4) J->chan[cn].role = (int8_t)(typ == 1 ? 8 : 9);
                if (typ == 0) ++free_color;
            }
            {
                bool any = false;
                for (int k = 0; k < J->nchan; ++k)
                    if (J->chan[k].role == 0) any = true;
                if (!any && !J->pal) J->nchan = 0; /* an unusable channel definition: the defaults apply */
            }
        } else {
            ncolor = J->colorspace == J2K_CS_GRAY ? 1 : J->colorspace == J2K_CS_CMYK ? 4 : J->nchan <= 2 ? 1 : 3;
            if (ncolor > J->nchan) ncolor = J->nchan;
            for (int k = 0; k < J->nchan; ++k) J->chan[k].role = (int8_t)(k < ncolor ? k : k == ncolor ? 8 : -1);
        }
    }
    return XX_IMAGE_OK;
}

static xx_image_status jp2_load(const uint8_t *d, size_t n, const xx_image_load_options *o, xx_image *img)
{
    j2k_dec *J;
    xx_image_status st = XX_IMAGE_ERR_FORMAT;
    int kind = jp2_probe(d, n);
    if (!kind) return XX_IMAGE_ERR_FORMAT;
    J = (j2k_dec *)calloc(1, sizeof(j2k_dec));
    if (!J) return XX_IMAGE_ERR_MEMORY;
    J->main_tcp = (j2k_tcp *)calloc(1, sizeof(j2k_tcp));
    J->tcp = (j2k_tcp *)calloc(1, sizeof(j2k_tcp));
    if (!J->main_tcp || !J->tcp) {
        st = XX_IMAGE_ERR_MEMORY;
        goto done;
    }
    if (kind == 100) {
        size_t p = 0;
        bool found = false;
        while (p < n) {
            uint32_t type;
            size_t body, next;
            if (!jp2_box(d, n, p, &type, &body, &next)) {
                /* a truncated last box: still try a code-stream box */
                if (n - p >= 8 && xx_image_rd_u32be(d + p + 4) == 0x6A703263) {
                    J->d = d + p + 8;
                    J->n = n - p - 8;
                    found = true;
                }
                break;
            }
            if (type == 0x6A703268) { /* jp2h */
                st = jp2_parse_header(J, d, body, next, img, !o->skip_metadata);
                if (st != XX_IMAGE_OK) goto done;
            } else if (type == 0x6A703263) { /* jp2c */
                J->d = d + body;
                J->n = next - body;
                found = true;
                break;
            }
            p = next;
        }
        if (!found) {
            st = XX_IMAGE_ERR_CORRUPT;
            goto done;
        }
    } else {
        J->d = d;
        J->n = n;
    }
    st = j2k_decode(J, o, img);
done:
    j2k_arena_free(&J->arena);
    free(J->parts);
    free(J->first_part);
    free(J->pal);
    free(J->pending);
    free(J->ppm);
    for (int k = 0; k < 8; ++k) free(J->cplane[k]);
    free(J->pph);
    free(J->cbdata);
    free(J->main_tcp);
    free(J->tcp);
    free(J);
    return st;
}

const xx_image_codec xx_image_codec_jp2 = {"jp2", "JPEG 2000", "jp2;j2k;j2c;jpc;jpf;jpx", "image/jp2", XX_IMAGE_CODEC_LOAD | XX_IMAGE_CODEC_INFO,
                                           595 /* XX_FILE_TYPE_JPEG2000_JP2 */, jp2_probe, jp2_load, NULL};
