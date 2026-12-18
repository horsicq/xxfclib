/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * JBIG2 (ITU-T T.88 | ISO/IEC 14492) bi-level image codec, written from the
 * standard.  Load only.
 *
 * Supported: the standalone file format (sequential and random-access
 * organisation), page information (also striped pages of unknown height),
 * immediate generic regions (arithmetic coding with templates 0..3, adaptive
 * template pixels, typical prediction; MMR, also with an unknown data
 * length), generic refinement regions over the page (templates 0 and 1,
 * typical prediction), arithmetic-coded symbol dictionaries (also with
 * refinement / aggregation) and arithmetic-coded text regions (also with
 * refinement), the five combination operators.  Every page becomes a frame:
 * 1 bits are black, 0 bits white, opaque.
 *
 * Not supported (the region is skipped; the load fails with "unsupported"
 * when a page has nothing else): Huffman-coded symbol dictionaries and text
 * regions, pattern dictionaries and halftone regions, intermediate regions,
 * the 12-pixel extended generic template, custom code tables, and streams
 * embedded in other formats (no file header).
 *
 * The arithmetic decoder is shared with JPEG 2000 (xx_image_mqdec.h).
 */

#include "xxfclib/formats/image/xx_image_codec.h"

#include <stdlib.h>
#include <string.h>

#include "../xx_image_mqdec.h"

#define JB_MAX_SEGMENTS 65536
#define JB_MAX_PAGES 4096
#define JB_MAX_SYMBOLS (1u << 20)
#define JB_PIXEL_BUDGET ((uint64_t)1 << 30) /* all bitmaps a file may allocate */
#define JB_PAST_END_PIXELS (1u << 22)       /* decisions decoded after the data ran out before a region gives up */
#define JB_DECODE_BUDGET 100000000u         /* arithmetic-decoded pixels of one file: bounds the time of a crafted stream */
#define JB_DRAW_BUDGET ((uint64_t)1 << 29)  /* pixels of symbol instances drawn by the text regions of one file */

typedef struct jb_bm {
    uint32_t w, h;
    uint8_t *p; /* one byte per pixel, 0 or 1 */
} jb_bm;

typedef struct jb_seg {
    uint32_t num, page, nref;
    int type;
    uint32_t *refs;
    const uint8_t *data;
    size_t len;
    bool unknown_len;
    jb_bm *syms; /* exported symbols of a decoded symbol dictionary */
    uint32_t nsyms;
    bool decoded;
} jb_seg;

typedef struct jb_dec {
    jb_seg *segs;
    uint32_t nsegs;
    uint64_t budget;
    xx_mqdec mq;
    uint32_t past_end;
    uint64_t decode_left, draw_left;
    bool unsupported, drew;
} jb_dec;

/* ---- bitmaps ---------------------------------------------------------------- */

static bool jb_bm_alloc(jb_dec *D, jb_bm *b, uint32_t w, uint32_t h)
{
    uint64_t n = (uint64_t)w * h;
    b->w = b->h = 0;
    b->p = NULL;
    if (n > D->budget || n > ((uint64_t)1 << 28)) return false;
    b->p = (uint8_t *)calloc(n ? (size_t)n : 1, 1);
    if (!b->p) return false;
    D->budget -= n;
    b->w = w;
    b->h = h;
    return true;
}

static inline int jb_px(const jb_bm *b, int64_t x, int64_t y)
{
    return (x < 0 || y < 0 || x >= (int64_t)b->w || y >= (int64_t)b->h) ? 0 : b->p[(size_t)y * b->w + (size_t)x];
}

/* Draws src onto dst at (x, y) with a combination operator: 0 OR, 1 AND, 2 XOR, 3 XNOR, 4 REPLACE. */
static void jb_compose(jb_bm *dst, const jb_bm *src, int64_t x, int64_t y, int op)
{
    for (uint32_t sy = 0; sy < src->h; ++sy) {
        int64_t dy = y + sy;
        const uint8_t *s = src->p + (size_t)sy * src->w;
        uint8_t *d;
        int64_t x0 = x < 0 ? -x : 0, x1 = src->w;
        if (dy < 0 || dy >= (int64_t)dst->h) continue;
        if (x + x1 > (int64_t)dst->w) x1 = (int64_t)dst->w - x;
        d = dst->p + (size_t)dy * dst->w;
        for (int64_t sx = x0; sx < x1; ++sx) {
            uint8_t *q = d + (size_t)(x + sx);
            switch (op) {
            case 0: *q |= s[sx]; break;
            case 1: *q &= s[sx]; break;
            case 2: *q ^= s[sx]; break;
            case 3: *q = (uint8_t)!(*q ^ s[sx]); break;
            default: *q = s[sx]; break;
            }
        }
    }
}

/* ---- arithmetic decoding helpers ------------------------------------------------ */

static inline int jb_bit(jb_dec *D, uint8_t *cx) { return xx_mq_decode(&D->mq, cx); }

/* The arithmetic decoder has used up its data: it is at the end or stays on a marker (FF followed by more than 8F). */
static inline bool jb_at_end(const jb_dec *D)
{
    const uint8_t *bp = D->mq.bp, *end = D->mq.end;
    return bp >= end || (bp[0] == 0xFF && (end - bp < 2 || bp[1] > 0x8F));
}

/* Annex A.2: an integer; false for the out-of-band value. */
static bool jb_int(jb_dec *D, uint8_t *cx, int32_t *out)
{
    uint32_t prev = 1;
    int s, d, bits;
    int64_t v = 0, off;
#define JB_IBIT() (d = jb_bit(D, cx + prev), prev = prev < 256 ? ((prev << 1) | (uint32_t)d) : ((((prev << 1) | (uint32_t)d) & 511) | 256), d)
    s = JB_IBIT();
    if (!JB_IBIT()) {
        bits = 2;
        off = 0;
    } else if (!JB_IBIT()) {
        bits = 4;
        off = 4;
    } else if (!JB_IBIT()) {
        bits = 6;
        off = 20;
    } else if (!JB_IBIT()) {
        bits = 8;
        off = 84;
    } else if (!JB_IBIT()) {
        bits = 12;
        off = 340;
    } else {
        bits = 32;
        off = 4436;
    }
    for (int i = 0; i < bits; ++i) v = (v << 1) | JB_IBIT();
#undef JB_IBIT
    v += off;
    if (v > 0x7fffffff) v = 0x7fffffff;
    if (s) {
        if (v == 0) return false;
        *out = (int32_t)-v;
    } else *out = (int32_t)v;
    return true;
}

/* Annex A.3: a symbol ID of len bits; cx has 1 << len entries. */
static uint32_t jb_iaid(jb_dec *D, uint8_t *cx, int len)
{
    uint32_t prev = 1;
    for (int i = 0; i < len; ++i) prev = (prev << 1) | (uint32_t)jb_bit(D, cx + prev);
    return prev - ((uint32_t)1 << len);
}

/* ---- generic region, arithmetic (6.2.5) ------------------------------------------- */

static const uint16_t jb_gb_sltp[4] = {0x9B25, 0x0795, 0x00E5, 0x0195};

/* Decodes into bm (already allocated, zeroed).  gb: 65536 contexts. */
static void jb_generic(jb_dec *D, uint8_t *gb, int templ, bool tpgdon, const int8_t *at, jb_bm *bm)
{
    int ltp = 0;
    uint32_t w = bm->w, h = bm->h;
    for (uint32_t y = 0; y < h; ++y) {
        uint8_t *row = bm->p + (size_t)y * w;
        bool ended = jb_at_end(D);
        if (ended && D->past_end > JB_PAST_END_PIXELS) return; /* the data ran out long ago: the rest stays blank */
        if (D->decode_left < w) return;
        if (tpgdon) {
            ltp ^= jb_bit(D, gb + jb_gb_sltp[templ]);
            if (ltp) {
                /* a typical row is one decision */
                if (ended) ++D->past_end;
                D->decode_left -= 1 + w / 64;
                if (y) memcpy(row, row - w, w);
                continue;
            }
        }
        if (ended) D->past_end += w;
        D->decode_left -= w;
        for (uint32_t xx = 0; xx < w; ++xx) {
            int64_t x = xx, yy = y;
            uint32_t c;
            switch (templ) {
            case 0:
                c = (uint32_t)(jb_px(bm, x - 1, yy) | (jb_px(bm, x - 2, yy) << 1) | (jb_px(bm, x - 3, yy) << 2) | (jb_px(bm, x - 4, yy) << 3) |
                               (jb_px(bm, x + at[0], yy + at[1]) << 4) | (jb_px(bm, x + 2, yy - 1) << 5) | (jb_px(bm, x + 1, yy - 1) << 6) | (jb_px(bm, x, yy - 1) << 7) |
                               (jb_px(bm, x - 1, yy - 1) << 8) | (jb_px(bm, x - 2, yy - 1) << 9) | (jb_px(bm, x + at[2], yy + at[3]) << 10) |
                               (jb_px(bm, x + at[4], yy + at[5]) << 11) | (jb_px(bm, x + 1, yy - 2) << 12) | (jb_px(bm, x, yy - 2) << 13) | (jb_px(bm, x - 1, yy - 2) << 14) |
                               (jb_px(bm, x + at[6], yy + at[7]) << 15));
                break;
            case 1:
                c = (uint32_t)(jb_px(bm, x - 1, yy) | (jb_px(bm, x - 2, yy) << 1) | (jb_px(bm, x - 3, yy) << 2) | (jb_px(bm, x + at[0], yy + at[1]) << 3) |
                               (jb_px(bm, x + 2, yy - 1) << 4) | (jb_px(bm, x + 1, yy - 1) << 5) | (jb_px(bm, x, yy - 1) << 6) | (jb_px(bm, x - 1, yy - 1) << 7) |
                               (jb_px(bm, x - 2, yy - 1) << 8) | (jb_px(bm, x + 2, yy - 2) << 9) | (jb_px(bm, x + 1, yy - 2) << 10) | (jb_px(bm, x, yy - 2) << 11) |
                               (jb_px(bm, x - 1, yy - 2) << 12));
                break;
            case 2:
                c = (uint32_t)(jb_px(bm, x - 1, yy) | (jb_px(bm, x - 2, yy) << 1) | (jb_px(bm, x + at[0], yy + at[1]) << 2) | (jb_px(bm, x + 1, yy - 1) << 3) |
                               (jb_px(bm, x, yy - 1) << 4) | (jb_px(bm, x - 1, yy - 1) << 5) | (jb_px(bm, x - 2, yy - 1) << 6) | (jb_px(bm, x + 1, yy - 2) << 7) |
                               (jb_px(bm, x, yy - 2) << 8) | (jb_px(bm, x - 1, yy - 2) << 9));
                break;
            default:
                c = (uint32_t)(jb_px(bm, x - 1, yy) | (jb_px(bm, x - 2, yy) << 1) | (jb_px(bm, x - 3, yy) << 2) | (jb_px(bm, x - 4, yy) << 3) |
                               (jb_px(bm, x + at[0], yy + at[1]) << 4) | (jb_px(bm, x + 1, yy - 1) << 5) | (jb_px(bm, x, yy - 1) << 6) | (jb_px(bm, x - 1, yy - 1) << 7) |
                               (jb_px(bm, x - 2, yy - 1) << 8) | (jb_px(bm, x - 3, yy - 1) << 9));
                break;
            }
            row[xx] = (uint8_t)jb_bit(D, gb + c);
        }
    }
}

/* An adaptive template pixel must lie in the already decoded area. */
static bool jb_at_ok(const int8_t *at, int n)
{
    for (int i = 0; i < n; ++i) {
        int x = at[i * 2], y = at[i * 2 + 1];
        if (y > 0 || (y == 0 && x >= 0)) return false;
    }
    return true;
}

/* ---- generic refinement region (6.3) -------------------------------------------- */

/* out: allocated, zeroed.  ref is placed at (dx, dy) relative to out.  gr: 8192 contexts. */
static void jb_refine(jb_dec *D, uint8_t *gr, int templ, bool tpgron, const int8_t *at, const jb_bm *ref, int32_t dx, int32_t dy, jb_bm *out)
{
    int ltp = 0;
    for (uint32_t yy = 0; yy < out->h; ++yy) {
        uint8_t *row = out->p + (size_t)yy * out->w;
        int64_t y = yy, ry = (int64_t)yy - dy;
        if (jb_at_end(D)) {
            if (D->past_end > JB_PAST_END_PIXELS) return;
            D->past_end += out->w;
        }
        if (D->decode_left < out->w) return;
        D->decode_left -= out->w;
        if (tpgron) ltp ^= jb_bit(D, gr + (templ ? 0x80 : 0x100));
        for (uint32_t xx = 0; xx < out->w; ++xx) {
            int64_t x = xx, rx = (int64_t)xx - dx;
            uint32_t c;
            if (ltp) {
                /* typical: when the 3 x 3 reference neighbourhood is uniform the pixel takes its value */
                int v = jb_px(ref, rx, ry);
                if (jb_px(ref, rx - 1, ry - 1) == v && jb_px(ref, rx, ry - 1) == v && jb_px(ref, rx + 1, ry - 1) == v && jb_px(ref, rx - 1, ry) == v &&
                    jb_px(ref, rx + 1, ry) == v && jb_px(ref, rx - 1, ry + 1) == v && jb_px(ref, rx, ry + 1) == v && jb_px(ref, rx + 1, ry + 1) == v) {
                    row[xx] = (uint8_t)v;
                    continue;
                }
            }
            if (!templ)
                c = (uint32_t)(jb_px(out, x - 1, y) | (jb_px(out, x + 1, y - 1) << 1) | (jb_px(out, x, y - 1) << 2) | (jb_px(out, x + at[0], y + at[1]) << 3) |
                               (jb_px(ref, rx + 1, ry + 1) << 4) | (jb_px(ref, rx, ry + 1) << 5) | (jb_px(ref, rx - 1, ry + 1) << 6) | (jb_px(ref, rx + 1, ry) << 7) |
                               (jb_px(ref, rx, ry) << 8) | (jb_px(ref, rx - 1, ry) << 9) | (jb_px(ref, rx + 1, ry - 1) << 10) | (jb_px(ref, rx, ry - 1) << 11) |
                               (jb_px(ref, rx + at[2], ry + at[3]) << 12));
            else
                c = (uint32_t)(jb_px(out, x - 1, y) | (jb_px(out, x + 1, y - 1) << 1) | (jb_px(out, x, y - 1) << 2) | (jb_px(out, x - 1, y - 1) << 3) |
                               (jb_px(ref, rx + 1, ry + 1) << 4) | (jb_px(ref, rx, ry + 1) << 5) | (jb_px(ref, rx + 1, ry) << 6) | (jb_px(ref, rx, ry) << 7) |
                               (jb_px(ref, rx - 1, ry) << 8) | (jb_px(ref, rx, ry - 1) << 9));
            row[xx] = (uint8_t)jb_bit(D, gr + c);
        }
    }
}

/* ---- MMR (T.6) ------------------------------------------------------------------- */

typedef struct jb_code {
    const char *bits;
    int value;
} jb_code;

static const jb_code jb_white[] = {
    {"00110101", 0},    {"000111", 1},      {"0111", 2},        {"1000", 3},        {"1011", 4},        {"1100", 5},        {"1110", 6},        {"1111", 7},
    {"10011", 8},       {"10100", 9},       {"00111", 10},      {"01000", 11},      {"001000", 12},     {"000011", 13},     {"110100", 14},     {"110101", 15},
    {"101010", 16},     {"101011", 17},     {"0100111", 18},    {"0001100", 19},    {"0001000", 20},    {"0010111", 21},    {"0000011", 22},    {"0000100", 23},
    {"0101000", 24},    {"0101011", 25},    {"0010011", 26},    {"0100100", 27},    {"0011000", 28},    {"00000010", 29},   {"00000011", 30},   {"00011010", 31},
    {"00011011", 32},   {"00010010", 33},   {"00010011", 34},   {"00010100", 35},   {"00010101", 36},   {"00010110", 37},   {"00010111", 38},   {"00101000", 39},
    {"00101001", 40},   {"00101010", 41},   {"00101011", 42},   {"00101100", 43},   {"00101101", 44},   {"00000100", 45},   {"00000101", 46},   {"00001010", 47},
    {"00001011", 48},   {"01010010", 49},   {"01010011", 50},   {"01010100", 51},   {"01010101", 52},   {"00100100", 53},   {"00100101", 54},   {"01011000", 55},
    {"01011001", 56},   {"01011010", 57},   {"01011011", 58},   {"01001010", 59},   {"01001011", 60},   {"00110010", 61},   {"00110011", 62},   {"00110100", 63},
    {"11011", 64},      {"10010", 128},     {"010111", 192},    {"0110111", 256},   {"00110110", 320},  {"00110111", 384},  {"01100100", 448},  {"01100101", 512},
    {"01101000", 576},  {"01100111", 640},  {"011001100", 704}, {"011001101", 768}, {"011010010", 832}, {"011010011", 896}, {"011010100", 960}, {"011010101", 1024},
    {"011010110", 1088}, {"011010111", 1152}, {"011011000", 1216}, {"011011001", 1280}, {"011011010", 1344}, {"011011011", 1408}, {"010011000", 1472}, {"010011001", 1536},
    {"010011010", 1600}, {"011000", 1664},  {"010011011", 1728}, {NULL, 0}};

static const jb_code jb_black[] = {
    {"0000110111", 0},     {"010", 1},            {"11", 2},             {"10", 3},             {"011", 4},            {"0011", 5},           {"0010", 6},
    {"00011", 7},          {"000101", 8},         {"000100", 9},         {"0000100", 10},       {"0000101", 11},       {"0000111", 12},       {"00000100", 13},
    {"00000111", 14},      {"000011000", 15},     {"0000010111", 16},    {"0000011000", 17},    {"0000001000", 18},    {"00001100111", 19},   {"00001101000", 20},
    {"00001101100", 21},   {"00000110111", 22},   {"00000101000", 23},   {"00000010111", 24},   {"00000011000", 25},   {"000011001010", 26},  {"000011001011", 27},
    {"000011001100", 28},  {"000011001101", 29},  {"000001101000", 30},  {"000001101001", 31},  {"000001101010", 32},  {"000001101011", 33},  {"000011010010", 34},
    {"000011010011", 35},  {"000011010100", 36},  {"000011010101", 37},  {"000011010110", 38},  {"000011010111", 39},  {"000001101100", 40},  {"000001101101", 41},
    {"000011011010", 42},  {"000011011011", 43},  {"000001010100", 44},  {"000001010101", 45},  {"000001010110", 46},  {"000001010111", 47},  {"000001100100", 48},
    {"000001100101", 49},  {"000001010010", 50},  {"000001010011", 51},  {"000000100100", 52},  {"000000110111", 53},  {"000000111000", 54},  {"000000100111", 55},
    {"000000101000", 56},  {"000001011000", 57},  {"000001011001", 58},  {"000000101011", 59},  {"000000101100", 60},  {"000001011010", 61},  {"000001100110", 62},
    {"000001100111", 63},  {"0000001111", 64},    {"000011001000", 128}, {"000011001001", 192}, {"000001011011", 256}, {"000000110011", 320}, {"000000110100", 384},
    {"000000110101", 448}, {"0000001101100", 512}, {"0000001101101", 576}, {"0000001001010", 640}, {"0000001001011", 704}, {"0000001001100", 768}, {"0000001001101", 832},
    {"0000001110010", 896}, {"0000001110011", 960}, {"0000001110100", 1024}, {"0000001110101", 1088}, {"0000001110110", 1152}, {"0000001110111", 1216}, {"0000001010010", 1280},
    {"0000001010011", 1344}, {"0000001010100", 1408}, {"0000001010101", 1472}, {"0000001011010", 1536}, {"0000001011011", 1600}, {"0000001100100", 1664}, {"0000001100101", 1728},
    {NULL, 0}};

/* make-up codes shared by both colours */
static const jb_code jb_extended[] = {{"00000001000", 1792},  {"00000001100", 1856},  {"00000001101", 1920},  {"000000010010", 1984}, {"000000010011", 2048},
                                      {"000000010100", 2112}, {"000000010101", 2176}, {"000000010110", 2240}, {"000000010111", 2304}, {"000000011100", 2368},
                                      {"000000011101", 2432}, {"000000011110", 2496}, {"000000011111", 2560}, {NULL, 0}};

enum { JB_M_PASS = 0, JB_M_HORIZ, JB_M_V0, JB_M_VR1, JB_M_VR2, JB_M_VR3, JB_M_VL1, JB_M_VL2, JB_M_VL3 };
static const jb_code jb_modes[] = {{"0001", JB_M_PASS}, {"001", JB_M_HORIZ}, {"1", JB_M_V0},        {"011", JB_M_VR1},     {"000011", JB_M_VR2},
                                   {"0000011", JB_M_VR3}, {"010", JB_M_VL1},  {"000010", JB_M_VL2}, {"0000010", JB_M_VL3}, {NULL, 0}};

#define JB_TRIE_NODES 1024
typedef struct jb_trie {
    int16_t child[JB_TRIE_NODES][2];
    int16_t value[JB_TRIE_NODES]; /* -1 inner */
    int count;
} jb_trie;

static void jb_trie_add(jb_trie *t, const jb_code *codes)
{
    for (; codes->bits; ++codes) {
        int node = 0;
        for (const char *b = codes->bits; *b; ++b) {
            int k = *b - '0';
            if (!t->child[node][k]) {
                if (t->count >= JB_TRIE_NODES) return;
                t->value[t->count] = -1;
                t->child[node][k] = (int16_t)t->count++;
            }
            node = t->child[node][k];
        }
        t->value[node] = (int16_t)codes->value;
    }
}

typedef struct jb_bits {
    const uint8_t *d;
    size_t n, pos; /* pos in bits */
} jb_bits;

static inline int jb_getbit(jb_bits *b)
{
    int v = (b->pos >> 3) < b->n ? (b->d[b->pos >> 3] >> (7 - (b->pos & 7))) & 1 : 0;
    ++b->pos;
    return v;
}

/* -1: no code (damaged data or the end of the data) */
static int jb_trie_read(const jb_trie *t, jb_bits *b)
{
    int node = 0;
    for (int i = 0; i < 14; ++i) {
        if ((b->pos >> 3) >= b->n) return -1;
        node = t->child[node][jb_getbit(b)];
        if (!node) return -1;
        if (t->value[node] >= 0) return t->value[node];
    }
    return -1;
}

static int jb_mmr_run(const jb_trie *t, jb_bits *b)
{
    int total = 0;
    for (int i = 0; i < 4096; ++i) {
        int v = jb_trie_read(t, b);
        if (v < 0) return -1;
        total += v;
        if (v < 64) return total;
    }
    return -1;
}

/* Decodes h rows of T.6 data into bm (allocated, zeroed: white).  Returns the bytes consumed. */
static size_t jb_mmr(const uint8_t *d, size_t n, jb_bm *bm)
{
    jb_trie *tw = (jb_trie *)calloc(3, sizeof(jb_trie)), *tb, *tm;
    jb_bits b;
    uint32_t w = bm->w;
    uint8_t *blank;
    b.d = d;
    b.n = n;
    b.pos = 0;
    if (!tw) return 0;
    blank = (uint8_t *)calloc(w ? w : 1, 1);
    if (!blank) {
        free(tw);
        return 0;
    }
    tb = tw + 1;
    tm = tw + 2;
    tw->count = tb->count = tm->count = 1;
    tw->value[0] = tb->value[0] = tm->value[0] = -1;
    jb_trie_add(tw, jb_white);
    jb_trie_add(tw, jb_extended);
    jb_trie_add(tb, jb_black);
    jb_trie_add(tb, jb_extended);
    jb_trie_add(tm, jb_modes);
    for (uint32_t y = 0; y < bm->h; ++y) {
        uint8_t *row = bm->p + (size_t)y * w;
        const uint8_t *ref = y ? row - w : blank;
        int64_t a0 = -1;
        int color = 0;
        bool bad = false;
        while (a0 < (int64_t)w) {
            int64_t i = a0 < 0 ? 0 : a0 + 1, b1, b2, a1;
            int mode = jb_trie_read(tm, &b);
            if (mode < 0) {
                bad = true;
                break;
            }
            /* b1: the first changing element right of a0 whose colour is opposite to the current one */
            while (i < (int64_t)w && !(ref[i] != color && (i ? ref[i - 1] : 0) == color)) ++i;
            b1 = i;
            b2 = b1 < (int64_t)w ? b1 + 1 : b1;
            while (b2 < (int64_t)w && ref[b2] == ref[b1]) ++b2;
            if (mode == JB_M_PASS) {
                if (color)
                    for (int64_t k = a0 < 0 ? 0 : a0; k < b2; ++k) row[k] = 1;
                a0 = b2;
            } else if (mode == JB_M_HORIZ) {
                int r1 = jb_mmr_run(color ? tb : tw, &b), r2 = jb_mmr_run(color ? tw : tb, &b);
                int64_t p = a0 < 0 ? 0 : a0;
                if (r1 < 0 || r2 < 0) {
                    bad = true;
                    break;
                }
                for (int64_t k = p; k < p + r1 && k < (int64_t)w; ++k) row[k] = (uint8_t)color;
                p += r1;
                for (int64_t k = p; k < p + r2 && k < (int64_t)w; ++k) row[k] = (uint8_t)!color;
                a0 = p + r2;
            } else {
                static const int delta[9] = {0, 0, 0, 1, 2, 3, -1, -2, -3};
                a1 = b1 + delta[mode];
                if (a1 < (a0 < 0 ? 0 : a0)) {
                    bad = true;
                    break;
                }
                if (a1 > (int64_t)w) a1 = w;
                if (color)
                    for (int64_t k = a0 < 0 ? 0 : a0; k < a1; ++k) row[k] = 1;
                a0 = a1;
                color = !color;
            }
        }
        if (bad) break; /* the rows decoded so far are kept */
    }
    /* the optional end-of-facsimile-block: two EOL codes */
    {
        size_t save = b.pos;
        uint32_t v = 0;
        for (int i = 0; i < 24; ++i) v = (v << 1) | (uint32_t)jb_getbit(&b);
        if (v != 0x001001) b.pos = save;
    }
    free(blank);
    free(tw);
    return (b.pos + 7) / 8 > n ? n : (b.pos + 7) / 8;
}

/* ---- text region (6.4), arithmetic ------------------------------------------------ */

typedef struct jb_ia {
    uint8_t dt[512], fs[512], ds[512], it[512], ri[512], rdw[512], rdh[512], rdx[512], rdy[512];
    uint8_t dh[512], dw[512], ex[512], ai[512];
    uint8_t *id; /* 1 << idlen */
    int idlen;
    uint8_t gr[8192];
} jb_ia;

typedef struct jb_text {
    bool refine, transposed;
    uint32_t ninst, strips;
    int refcorner, combop, dsoffset, rtemplate;
    int8_t rat[4];
} jb_text;

/* Draws the instances into out (allocated, set to the default pixel). */
static xx_image_status jb_text_decode(jb_dec *D, jb_ia *ia, const jb_text *t, const jb_bm *const *syms, uint32_t nsyms, jb_bm *out)
{
    int32_t v;
    int64_t stript, firsts = 0;
    uint32_t done = 0, over = 0;
    if (!jb_int(D, ia->dt, &v)) return XX_IMAGE_ERR_CORRUPT;
    stript = -(int64_t)v * t->strips;
    while (done < t->ninst) {
        int64_t curs = 0;
        bool first = true;
        if (!jb_int(D, ia->dt, &v)) return XX_IMAGE_ERR_CORRUPT;
        stript += (int64_t)v * t->strips;
        for (;;) {
            int64_t ti, wi, hi, px, py;
            int32_t curt = 0, ri = 0;
            uint32_t id;
            const jb_bm *ib;
            jb_bm refined;
            refined.p = NULL;
            refined.w = refined.h = 0;
            if (first) {
                if (!jb_int(D, ia->fs, &v)) return XX_IMAGE_ERR_CORRUPT;
                firsts += v;
                curs = firsts;
                first = false;
            } else {
                if (!jb_int(D, ia->ds, &v)) break; /* out of band: the strip ends */
                curs += (int64_t)v + t->dsoffset;
            }
            if (jb_at_end(D) && ++over > 65536) return XX_IMAGE_OK; /* the data ran out: keep what is drawn */
            if (t->strips > 1 && !jb_int(D, ia->it, &curt)) return XX_IMAGE_ERR_CORRUPT;
            ti = stript + curt;
            id = jb_iaid(D, ia->id, ia->idlen);
            if (t->refine && !jb_int(D, ia->ri, &ri)) return XX_IMAGE_ERR_CORRUPT;
            if (id >= nsyms) return XX_IMAGE_ERR_CORRUPT;
            ib = syms[id];
            if (ri) {
                int32_t rdw, rdh, rdx, rdy;
                int64_t nw, nh;
                if (!jb_int(D, ia->rdw, &rdw) || !jb_int(D, ia->rdh, &rdh) || !jb_int(D, ia->rdx, &rdx) || !jb_int(D, ia->rdy, &rdy)) return XX_IMAGE_ERR_CORRUPT;
                nw = (int64_t)ib->w + rdw;
                nh = (int64_t)ib->h + rdh;
                if (nw < 0 || nh < 0 || nw > 65535 || nh > 65535 || rdx > 65535 || rdx < -65535 || rdy > 65535 || rdy < -65535) return XX_IMAGE_ERR_CORRUPT;
                if (!jb_bm_alloc(D, &refined, (uint32_t)nw, (uint32_t)nh)) return XX_IMAGE_ERR_LIMIT;
                /* floor(rdw / 2) + rdx */
                jb_refine(D, ia->gr, t->rtemplate, false, t->rat, ib, (rdw >> 1) + rdx, (rdh >> 1) + rdy, &refined);
                ib = &refined;
            }
            wi = ib->w;
            hi = ib->h;
            {
                /* the drawing work of all instances is bounded, whatever the instance count says */
                uint64_t cost = (uint64_t)ib->w * ib->h, area = (uint64_t)out->w * out->h;
                if (cost > area) cost = area;
                cost += 16;
                if (cost > D->draw_left) {
                    if (refined.p) {
                        D->budget += (uint64_t)refined.w * refined.h;
                        free(refined.p);
                    }
                    return XX_IMAGE_OK;
                }
                D->draw_left -= cost;
            }
            if (!t->transposed && (t->refcorner == 2 || t->refcorner == 3)) curs += wi - 1;
            else if (t->transposed && (t->refcorner == 0 || t->refcorner == 2)) curs += hi - 1;
            if (!t->transposed) {
                px = (t->refcorner == 2 || t->refcorner == 3) ? curs - wi + 1 : curs;
                py = (t->refcorner == 0 || t->refcorner == 2) ? ti - hi + 1 : ti;
            } else {
                px = (t->refcorner == 2 || t->refcorner == 3) ? ti - wi + 1 : ti;
                py = (t->refcorner == 0 || t->refcorner == 2) ? curs - hi + 1 : curs;
            }
            if (px > -((int64_t)1 << 31) && px < ((int64_t)1 << 31) && py > -((int64_t)1 << 31) && py < ((int64_t)1 << 31)) jb_compose(out, ib, px, py, t->combop);
            if (refined.p) {
                D->budget += (uint64_t)refined.w * refined.h;
                free(refined.p);
            }
            if (!t->transposed && (t->refcorner == 0 || t->refcorner == 1)) curs += wi - 1;
            else if (t->transposed && (t->refcorner == 1 || t->refcorner == 3)) curs += hi - 1;
            if (++done >= t->ninst) break;
        }
    }
    return XX_IMAGE_OK;
}

static int jb_ceil_log2(uint32_t n)
{
    int len = 0;
    while (((uint32_t)1 << len) < n && len < 31) ++len;
    return len;
}

static bool jb_ia_init(jb_ia *ia, uint32_t nsyms)
{
    memset(ia, 0, sizeof(*ia));
    ia->idlen = jb_ceil_log2(nsyms);
    if (ia->idlen > 20) return false;
    ia->id = (uint8_t *)calloc((size_t)1 << ia->idlen, 1);
    return ia->id != NULL;
}

/* ---- segments ---------------------------------------------------------------------- */

static jb_seg *jb_find(jb_dec *D, uint32_t num)
{
    for (uint32_t i = 0; i < D->nsegs; ++i)
        if (D->segs[i].num == num) return &D->segs[i];
    return NULL;
}

/* Collects the symbols exported by the symbol dictionaries a segment refers to. */
static xx_image_status jb_input_symbols(jb_dec *D, const jb_seg *s, const jb_bm ***out, uint32_t *count, uint32_t extra)
{
    uint64_t n = 0;
    const jb_bm **list;
    uint32_t k = 0;
    for (uint32_t i = 0; i < s->nref; ++i) {
        const jb_seg *r = jb_find(D, s->refs[i]);
        if (r && r->type == 0) n += r->nsyms;
    }
    if (n + extra > JB_MAX_SYMBOLS) return XX_IMAGE_ERR_LIMIT;
    list = (const jb_bm **)calloc((size_t)(n + extra) + 1, sizeof(*list));
    if (!list) return XX_IMAGE_ERR_MEMORY;
    for (uint32_t i = 0; i < s->nref; ++i) {
        const jb_seg *r = jb_find(D, s->refs[i]);
        if (r && r->type == 0)
            for (uint32_t j = 0; j < r->nsyms; ++j) list[k++] = &r->syms[j];
    }
    *out = list;
    *count = (uint32_t)n;
    return XX_IMAGE_OK;
}

/* 7.4.2 + 6.5: a symbol dictionary (arithmetic coding only). */
static xx_image_status jb_symbol_dict(jb_dec *D, jb_seg *s)
{
    const uint8_t *d = s->data;
    size_t n = s->len, p = 2;
    uint32_t flags, nex, nnew, nin = 0, decoded = 0, hcheight = 0, nout = 0;
    bool refagg;
    int templ, rtempl;
    int8_t at[8] = {3, -1, -3, -1, 2, -2, -2, -2}, rat[4] = {-1, -1, -1, -1};
    const jb_bm **in = NULL;
    jb_bm *news = NULL;
    uint8_t *gb = NULL, *exflags = NULL;
    jb_ia *ia = NULL;
    xx_image_status st;
    if (n < 2) return XX_IMAGE_ERR_CORRUPT;
    flags = xx_image_rd_u16be(d);
    if (flags & 1) return XX_IMAGE_ERR_UNSUPPORTED;     /* Huffman coding */
    if (flags & 0x100) return XX_IMAGE_ERR_UNSUPPORTED; /* contexts taken over from another dictionary */
    refagg = (flags & 2) != 0;
    templ = (int)((flags >> 10) & 3);
    rtempl = (int)((flags >> 12) & 1);
    {
        size_t nat = templ == 0 ? 8 : 2;
        if (n - p < nat) return XX_IMAGE_ERR_CORRUPT;
        for (size_t i = 0; i < nat; ++i) at[i] = (int8_t)d[p + i];
        p += nat;
        if (!jb_at_ok(at, templ == 0 ? 4 : 1)) return XX_IMAGE_ERR_CORRUPT;
    }
    if (refagg && !rtempl) {
        if (n - p < 4) return XX_IMAGE_ERR_CORRUPT;
        for (int i = 0; i < 4; ++i) rat[i] = (int8_t)d[p + i];
        p += 4;
    }
    if (n - p < 8) return XX_IMAGE_ERR_CORRUPT;
    nex = xx_image_rd_u32be(d + p);
    nnew = xx_image_rd_u32be(d + p + 4);
    p += 8;
    if (nnew > JB_MAX_SYMBOLS || nex > JB_MAX_SYMBOLS) return XX_IMAGE_ERR_LIMIT;
    st = jb_input_symbols(D, s, &in, &nin, nnew);
    if (st != XX_IMAGE_OK) return st;
    news = (jb_bm *)calloc((size_t)nnew + 1, sizeof(jb_bm));
    gb = (uint8_t *)calloc(65536, 1);
    ia = (jb_ia *)malloc(sizeof(jb_ia));
    exflags = (uint8_t *)calloc((size_t)nin + nnew + 1, 1);
    if (!news || !gb || !ia || !exflags || !jb_ia_init(ia, nin + nnew)) {
        if (ia) ia->id = NULL;
        st = XX_IMAGE_ERR_MEMORY;
        goto done;
    }
    xx_mq_init(&D->mq, d + p, n - p);
    D->past_end = 0;
    st = XX_IMAGE_ERR_CORRUPT;
    while (decoded < nnew) {
        int32_t v;
        uint32_t symwidth = 0;
        if (!jb_int(D, ia->dh, &v)) goto done;
        if ((int64_t)hcheight + v < 0 || (int64_t)hcheight + v > 65535) goto done;
        hcheight = (uint32_t)((int64_t)hcheight + v);
        for (;;) {
            jb_bm *bm;
            if (!jb_int(D, ia->dw, &v)) break; /* out of band: the height class ends */
            if (decoded >= nnew) goto done;
            if ((int64_t)symwidth + v < 0 || (int64_t)symwidth + v > 65535) goto done;
            symwidth = (uint32_t)((int64_t)symwidth + v);
            bm = &news[decoded];
            if (!jb_bm_alloc(D, bm, symwidth, hcheight)) {
                st = XX_IMAGE_ERR_LIMIT;
                goto done;
            }
            if (!refagg) jb_generic(D, gb, templ, false, at, bm);
            else {
                int32_t ninst;
                if (!jb_int(D, ia->ai, &ninst) || ninst < 1) goto done;
                if (ninst == 1) {
                    uint32_t id = jb_iaid(D, ia->id, ia->idlen);
                    int32_t rdx, rdy;
                    if (!jb_int(D, ia->rdx, &rdx) || !jb_int(D, ia->rdy, &rdy)) goto done;
                    if (id >= nin + decoded || rdx > 65535 || rdx < -65535 || rdy > 65535 || rdy < -65535) goto done;
                    jb_refine(D, ia->gr, rtempl, false, rat, in[id], rdx, rdy, bm);
                } else {
                    jb_text t;
                    memset(&t, 0, sizeof(t));
                    t.refine = true;
                    t.ninst = (uint32_t)ninst;
                    t.strips = 1;
                    t.refcorner = 1; /* top left */
                    t.rtemplate = rtempl;
                    memcpy(t.rat, rat, 4);
                    if (jb_text_decode(D, ia, &t, in, nin + decoded, bm) != XX_IMAGE_OK) goto done;
                }
            }
            in[nin + decoded] = bm;
            ++decoded;
            if (jb_at_end(D) && D->past_end > JB_PAST_END_PIXELS) goto done;
            if (jb_at_end(D)) D->past_end += 64;
        }
    }
    /* the export flags: runs of "not exported" / "exported" */
    {
        uint32_t i = 0, total = nin + nnew, turns = 0;
        int cur = 0;
        while (i < total) {
            int32_t run;
            if (!jb_int(D, ia->ex, &run) || run < 0 || (uint32_t)run > total - i) goto done;
            if (++turns > 2 * total + 2) goto done; /* empty runs without end */
            memset(exflags + i, cur, (size_t)run);
            i += (uint32_t)run;
            cur = !cur;
        }
        for (i = 0; i < total; ++i) nout += exflags[i];
    }
    s->syms = (jb_bm *)calloc((size_t)nout + 1, sizeof(jb_bm));
    if (!s->syms) {
        st = XX_IMAGE_ERR_MEMORY;
        goto done;
    }
    for (uint32_t i = 0; i < nin + nnew; ++i) {
        if (!exflags[i]) continue;
        if (i >= nin) {
            /* a new symbol moves into the exported list */
            s->syms[s->nsyms++] = news[i - nin];
            news[i - nin].p = NULL;
        } else {
            jb_bm *c = &s->syms[s->nsyms];
            if (!jb_bm_alloc(D, c, in[i]->w, in[i]->h)) {
                st = XX_IMAGE_ERR_LIMIT;
                goto done;
            }
            memcpy(c->p, in[i]->p, (size_t)c->w * c->h);
            ++s->nsyms;
        }
    }
    (void)nex;
    st = XX_IMAGE_OK;
done:
    if (news)
        for (uint32_t i = 0; i < nnew; ++i) free(news[i].p);
    free(news);
    free(gb);
    if (ia) free(ia->id);
    free(ia);
    free(exflags);
    free((void *)in);
    return st;
}

typedef struct jb_region {
    uint32_t w, h, x, y;
    int combop;
} jb_region;

static bool jb_region_info(const uint8_t *d, size_t n, jb_region *r, const jb_bm *page)
{
    if (n < 17) return false;
    r->w = xx_image_rd_u32be(d);
    r->h = xx_image_rd_u32be(d + 4);
    r->x = xx_image_rd_u32be(d + 8);
    r->y = xx_image_rd_u32be(d + 12);
    r->combop = d[16] & 7;
    if (r->combop > 4) r->combop = 0;
    /* a region far larger than its page is damage: its decoding time would not be bounded by the page */
    if ((uint64_t)r->w * r->h > 4 * (uint64_t)page->w * page->h + 65536) return false;
    return true;
}

/* 7.4.6: an immediate generic region drawn onto the page. */
static xx_image_status jb_generic_region(jb_dec *D, const jb_seg *s, jb_bm *page)
{
    jb_region r;
    const uint8_t *d = s->data;
    size_t n = s->len, p = 18;
    int flags, templ;
    int8_t at[8] = {3, -1, -3, -1, 2, -2, -2, -2};
    jb_bm bm;
    if (!jb_region_info(d, n, &r, page) || n < 18) return XX_IMAGE_ERR_CORRUPT;
    flags = d[17];
    templ = (flags >> 1) & 3;
    if (flags & 0x10) return XX_IMAGE_ERR_UNSUPPORTED; /* the extended template */
    if (!(flags & 1)) {
        size_t nat = templ == 0 ? 8 : 2;
        if (n - p < nat) return XX_IMAGE_ERR_CORRUPT;
        for (size_t i = 0; i < nat; ++i) at[i] = (int8_t)d[p + i];
        p += nat;
        if (!jb_at_ok(at, templ == 0 ? 4 : 1)) return XX_IMAGE_ERR_CORRUPT;
    }
    if (s->unknown_len && n - p >= 4) {
        /* the row count follows the data */
        uint32_t rows = xx_image_rd_u32be(d + n - 4);
        n -= 4;
        if (rows < r.h) r.h = rows;
    }
    if (!jb_bm_alloc(D, &bm, r.w, r.h)) return XX_IMAGE_ERR_LIMIT;
    if (flags & 1) jb_mmr(d + p, n - p, &bm);
    else {
        uint8_t *gb = (uint8_t *)calloc(65536, 1);
        if (!gb) {
            free(bm.p);
            return XX_IMAGE_ERR_MEMORY;
        }
        xx_mq_init(&D->mq, d + p, n - p);
        D->past_end = 0;
        jb_generic(D, gb, templ, (flags & 8) != 0, at, &bm);
        free(gb);
    }
    jb_compose(page, &bm, r.x, r.y, r.combop);
    D->budget += (uint64_t)bm.w * bm.h;
    free(bm.p);
    return XX_IMAGE_OK;
}

/* 7.4.7: an immediate generic refinement region that refines the page itself. */
static xx_image_status jb_refinement_region(jb_dec *D, const jb_seg *s, jb_bm *page)
{
    jb_region r;
    const uint8_t *d = s->data;
    size_t n = s->len, p = 18;
    int flags;
    int8_t at[4] = {-1, -1, -1, -1};
    jb_bm bm, ref;
    uint8_t *gr;
    if (!jb_region_info(d, n, &r, page) || n < 18) return XX_IMAGE_ERR_CORRUPT;
    if (s->nref) return XX_IMAGE_ERR_UNSUPPORTED; /* refines an intermediate region */
    flags = d[17];
    if (!(flags & 1)) {
        if (n - p < 4) return XX_IMAGE_ERR_CORRUPT;
        for (int i = 0; i < 4; ++i) at[i] = (int8_t)d[p + i];
        p += 4;
    }
    if (!jb_bm_alloc(D, &bm, r.w, r.h)) return XX_IMAGE_ERR_LIMIT;
    if (!jb_bm_alloc(D, &ref, r.w, r.h)) {
        free(bm.p);
        return XX_IMAGE_ERR_LIMIT;
    }
    gr = (uint8_t *)calloc(8192, 1);
    if (!gr) {
        free(bm.p);
        free(ref.p);
        return XX_IMAGE_ERR_MEMORY;
    }
    for (uint32_t y = 0; y < r.h; ++y)
        for (uint32_t x = 0; x < r.w; ++x) ref.p[(size_t)y * r.w + x] = (uint8_t)jb_px(page, (int64_t)r.x + x, (int64_t)r.y + y);
    xx_mq_init(&D->mq, d + p, n - p);
    D->past_end = 0;
    jb_refine(D, gr, flags & 1, (flags & 2) != 0, at, &ref, 0, 0, &bm);
    jb_compose(page, &bm, r.x, r.y, 4); /* the refined bitmap replaces what it refined */
    D->budget += 2 * (uint64_t)bm.w * bm.h;
    free(gr);
    free(bm.p);
    free(ref.p);
    return XX_IMAGE_OK;
}

/* 7.4.3: an immediate text region (arithmetic coding only). */
static xx_image_status jb_text_region(jb_dec *D, const jb_seg *s, jb_bm *page)
{
    jb_region r;
    const uint8_t *d = s->data;
    size_t n = s->len, p = 19;
    uint32_t flags, nsyms = 0;
    jb_text t;
    jb_bm bm;
    const jb_bm **syms = NULL;
    jb_ia *ia;
    xx_image_status st;
    if (!jb_region_info(d, n, &r, page) || n < 19) return XX_IMAGE_ERR_CORRUPT;
    flags = xx_image_rd_u16be(d + 17);
    if (flags & 1) return XX_IMAGE_ERR_UNSUPPORTED; /* Huffman coding */
    memset(&t, 0, sizeof(t));
    t.refine = (flags & 2) != 0;
    t.strips = (uint32_t)1 << ((flags >> 2) & 3);
    t.refcorner = (int)((flags >> 4) & 3);
    t.transposed = (flags & 0x40) != 0;
    t.combop = (int)((flags >> 7) & 3);
    t.dsoffset = (int)((flags >> 10) & 31);
    if (t.dsoffset > 15) t.dsoffset -= 32;
    t.rtemplate = (int)((flags >> 15) & 1);
    t.rat[0] = t.rat[1] = t.rat[2] = t.rat[3] = -1;
    if (t.refine && !t.rtemplate) {
        if (n - p < 4) return XX_IMAGE_ERR_CORRUPT;
        for (int i = 0; i < 4; ++i) t.rat[i] = (int8_t)d[p + i];
        p += 4;
    }
    if (n - p < 4) return XX_IMAGE_ERR_CORRUPT;
    t.ninst = xx_image_rd_u32be(d + p);
    p += 4;
    st = jb_input_symbols(D, s, &syms, &nsyms, 0);
    if (st != XX_IMAGE_OK) return st;
    ia = (jb_ia *)malloc(sizeof(jb_ia));
    if (!ia || !jb_ia_init(ia, nsyms)) {
        free(ia);
        free((void *)syms);
        return XX_IMAGE_ERR_MEMORY;
    }
    if (!jb_bm_alloc(D, &bm, r.w, r.h)) {
        free(ia->id);
        free(ia);
        free((void *)syms);
        return XX_IMAGE_ERR_LIMIT;
    }
    if (flags & 0x200) memset(bm.p, 1, (size_t)bm.w * bm.h); /* the default pixel */
    xx_mq_init(&D->mq, d + p, n - p);
    D->past_end = 0;
    st = jb_text_decode(D, ia, &t, syms, nsyms, &bm);
    jb_compose(page, &bm, r.x, r.y, r.combop); /* also what a damaged region managed to draw */
    D->budget += (uint64_t)bm.w * bm.h;
    free(bm.p);
    free(ia->id);
    free(ia);
    free((void *)syms);
    return XX_IMAGE_OK;
}

/* ---- file ---------------------------------------------------------------------------- */

static const uint8_t jb_magic[8] = {0x97, 0x4A, 0x42, 0x32, 0x0D, 0x0A, 0x1A, 0x0A};

static int jbig2_probe(const uint8_t *d, size_t n) { return (n >= 9 && !memcmp(d, jb_magic, 8)) ? 100 : 0; }

/* Parses one segment header at *pos; false at the end of the data or on damage. */
static bool jb_segment_header(const uint8_t *d, size_t n, size_t *pos, jb_seg *s)
{
    size_t p = *pos;
    uint32_t count, refsize;
    uint8_t flags;
    if (n - p < 6) return false;
    memset(s, 0, sizeof(*s));
    s->num = xx_image_rd_u32be(d + p);
    flags = d[p + 4];
    s->type = flags & 63;
    p += 5;
    count = d[p] >> 5;
    if (count == 7) {
        if (n - p < 4) return false;
        count = xx_image_rd_u32be(d + p) & 0x1fffffff;
        p += 4;
        if (count > 65536 || n - p < (count + 8) / 8) return false;
        p += (count + 8) / 8;
    } else ++p;
    refsize = s->num <= 256 ? 1 : s->num <= 65536 ? 2 : 4;
    if ((n - p) / refsize < count) return false;
    if (count) {
        s->refs = (uint32_t *)calloc(count, sizeof(uint32_t));
        if (!s->refs) return false;
        for (uint32_t i = 0; i < count; ++i, p += refsize) s->refs[i] = refsize == 1 ? d[p] : refsize == 2 ? xx_image_rd_u16be(d + p) : xx_image_rd_u32be(d + p);
        s->nref = count;
    }
    if (flags & 0x40) {
        if (n - p < 4) goto bad;
        s->page = xx_image_rd_u32be(d + p);
        p += 4;
    } else {
        if (n - p < 1) goto bad;
        s->page = d[p++];
    }
    if (n - p < 4) goto bad;
    s->len = xx_image_rd_u32be(d + p);
    p += 4;
    if (s->len == 0xffffffffU) s->unknown_len = true;
    *pos = p;
    return true;
bad:
    free(s->refs);
    s->refs = NULL;
    return false;
}

/* The length of an immediate generic region whose header says "unknown" (7.2.7). */
static size_t jb_unknown_length(const uint8_t *d, size_t n)
{
    bool mmr;
    if (n < 18) return n;
    mmr = (d[17] & 1) != 0;
    for (size_t i = 18; i + 1 < n; ++i) {
        if ((mmr && d[i] == 0x00 && d[i + 1] == 0x00) || (!mmr && d[i] == 0xFF && d[i + 1] == 0xAC)) return i + 2 + 4 <= n ? i + 2 + 4 : n;
    }
    return n;
}

static void jb_free(jb_dec *D)
{
    for (uint32_t i = 0; i < D->nsegs; ++i) {
        jb_seg *s = &D->segs[i];
        for (uint32_t k = 0; k < s->nsyms; ++k) free(s->syms[k].p);
        free(s->syms);
        free(s->refs);
    }
    free(D->segs);
}

static xx_image_status jbig2_load(const uint8_t *d, size_t n, const xx_image_load_options *o, xx_image *img)
{
    jb_dec D;
    size_t pos = 9;
    bool sequential;
    uint32_t cap = 64, npages = 0;
    uint64_t frame_pixels = 0;
    xx_image_status st = XX_IMAGE_OK, first_err = XX_IMAGE_OK;

    if (!jbig2_probe(d, n)) return XX_IMAGE_ERR_FORMAT;
    memset(&D, 0, sizeof(D));
    D.budget = JB_PIXEL_BUDGET;
    D.decode_left = JB_DECODE_BUDGET;
    D.draw_left = JB_DRAW_BUDGET;
    sequential = (d[8] & 1) != 0;
    if (!(d[8] & 2)) pos += 4; /* the number of pages */
    if (pos > n) return XX_IMAGE_ERR_CORRUPT;
    D.segs = (jb_seg *)calloc(cap, sizeof(jb_seg));
    if (!D.segs) return XX_IMAGE_ERR_MEMORY;

    /* the segment table */
    while (D.nsegs < JB_MAX_SEGMENTS) {
        jb_seg s;
        if (!jb_segment_header(d, n, &pos, &s)) break;
        if (D.nsegs == cap) {
            jb_seg *grown = (jb_seg *)realloc(D.segs, (size_t)cap * 2 * sizeof(jb_seg));
            if (!grown) {
                free(s.refs);
                st = XX_IMAGE_ERR_MEMORY;
                goto done;
            }
            D.segs = grown;
            cap *= 2;
        }
        if (sequential) {
            s.data = d + pos;
            if (s.unknown_len) s.len = jb_unknown_length(d + pos, n - pos);
            if (s.len > n - pos) s.len = n - pos; /* truncated: what is there */
            pos += s.len;
        }
        D.segs[D.nsegs++] = s;
        if (s.type == 51) break; /* end of file */
    }
    if (!sequential) {
        for (uint32_t i = 0; i < D.nsegs; ++i) {
            jb_seg *s = &D.segs[i];
            s->data = d + pos;
            if (s->unknown_len) s->len = jb_unknown_length(d + pos, n - pos);
            if (s->len > n - pos) s->len = n - pos;
            pos += s->len;
        }
    }
    if (!D.nsegs) {
        st = XX_IMAGE_ERR_CORRUPT;
        goto done;
    }

    /* pages in the order of their page information segments */
    for (uint32_t i = 0; i < D.nsegs && npages < JB_MAX_PAGES; ++i) {
        const jb_seg *ps = &D.segs[i];
        uint32_t pw, ph;
        jb_bm page;
        xx_image_frame *f;
        bool drew = false, unsupported = false;
        if (ps->type != 48 || ps->len < 19) continue;
        if (o->first_frame_only && img->frame_count) break;
        pw = xx_image_rd_u32be(ps->data);
        ph = xx_image_rd_u32be(ps->data + 4);
        if (ph == 0xffffffffU) {
            /* striped, height unknown: the last end-of-stripe row + 1 */
            ph = 0;
            for (uint32_t k = i + 1; k < D.nsegs; ++k) {
                const jb_seg *e = &D.segs[k];
                if (e->page == ps->page && e->type == 50 && e->len >= 4 && xx_image_rd_u32be(e->data) < 0xfffffffeU && xx_image_rd_u32be(e->data) + 1 > ph)
                    ph = xx_image_rd_u32be(e->data) + 1;
            }
        }
        st = xx_image_check_dimensions(pw, ph, o);
        if (st != XX_IMAGE_OK || frame_pixels + (uint64_t)pw * ph > ((uint64_t)1 << 28)) {
            if (first_err == XX_IMAGE_OK) first_err = st != XX_IMAGE_OK ? st : XX_IMAGE_ERR_LIMIT;
            st = XX_IMAGE_OK;
            continue;
        }
        if (!jb_bm_alloc(&D, &page, pw, ph)) {
            if (first_err == XX_IMAGE_OK) first_err = XX_IMAGE_ERR_LIMIT;
            continue;
        }
        if (ps->data[16] & 4) memset(page.p, 1, (size_t)pw * ph); /* the default pixel value */
        for (uint32_t k = 0; k < D.nsegs; ++k) {
            jb_seg *s = &D.segs[k];
            xx_image_status rs = XX_IMAGE_OK;
            if (s->type == 0 && !s->decoded && (s->page == ps->page || s->page == 0)) {
                /* dictionaries of this page and global ones, in file order */
                s->decoded = true;
                rs = jb_symbol_dict(&D, s);
                if (rs == XX_IMAGE_ERR_UNSUPPORTED) unsupported = true;
                continue;
            }
            if (s->page != ps->page || k <= i) continue;
            if (s->type == 49) break; /* end of page */
            switch (s->type) {
            case 38:
            case 39: rs = jb_generic_region(&D, s, &page); break;
            case 42:
            case 43: rs = jb_refinement_region(&D, s, &page); break;
            case 6:
            case 7: rs = jb_text_region(&D, s, &page); break;
            case 4:
            case 16:
            case 20:
            case 22:
            case 23:
            case 36:
            case 40:
            case 53: rs = XX_IMAGE_ERR_UNSUPPORTED; break;
            default: continue; /* end of stripe, profiles, extensions, ... */
            }
            if (rs == XX_IMAGE_OK) drew = true;
            else if (rs == XX_IMAGE_ERR_UNSUPPORTED) unsupported = true;
            else if (first_err == XX_IMAGE_OK) first_err = rs;
        }
        if (!drew && unsupported) {
            /* nothing of this page could be decoded */
            if (first_err == XX_IMAGE_OK) first_err = XX_IMAGE_ERR_UNSUPPORTED;
            D.budget += (uint64_t)pw * ph;
            free(page.p);
            continue;
        }
        f = xx_image_add_frame(img, pw, ph);
        if (!f) {
            free(page.p);
            st = XX_IMAGE_ERR_MEMORY;
            goto done;
        }
        for (size_t k = 0, total = (size_t)pw * ph; k < total; ++k) {
            uint8_t v = page.p[k] ? 0 : 255;
            f->rgba[k * 4] = f->rgba[k * 4 + 1] = f->rgba[k * 4 + 2] = v;
            f->rgba[k * 4 + 3] = 255;
        }
        frame_pixels += (uint64_t)pw * ph;
        D.budget += (uint64_t)pw * ph;
        free(page.p);
        ++npages;
        if (npages == 1 && !o->skip_metadata) {
            xx_image_add_prop_uint(img, "JBIG2", "x resolution", xx_image_rd_u32be(ps->data + 8));
            xx_image_add_prop_uint(img, "JBIG2", "y resolution", xx_image_rd_u32be(ps->data + 12));
            xx_image_add_prop_bool(img, "JBIG2", "unsupported segments skipped", unsupported);
        }
    }
    if (!img->frame_count) {
        st = first_err != XX_IMAGE_OK ? first_err : XX_IMAGE_ERR_CORRUPT;
        goto done;
    }
    img->info.color_model = XX_IMAGE_COLOR_GRAY;
    img->info.channels = 1;
    img->info.bits_per_sample = 1;
    img->info.bits_per_pixel = 1;
    img->info.has_alpha = false;
    img->info.is_compressed = true;
    img->info.frame_count = (uint32_t)img->frame_count;
    XX_IMAGE_SET_STR(img->info.compression, "JBIG2");
    if (!o->skip_metadata) {
        xx_image_add_prop_text(img, "JBIG2", "organisation", sequential ? "sequential" : "random access");
        xx_image_add_prop_uint(img, "JBIG2", "segments", D.nsegs);
    }
    st = XX_IMAGE_OK;
done:
    jb_free(&D);
    return st;
}

const xx_image_codec xx_image_codec_jbig2 = {"jbig2", "JBIG2", "jb2;jbig2", "image/x-jbig2", XX_IMAGE_CODEC_LOAD | XX_IMAGE_CODEC_MULTIFRAME | XX_IMAGE_CODEC_INFO,
                                             0, jbig2_probe, jbig2_load, NULL};
