/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * WebP lossless (VP8L) bitstream decoder, written from the "WebP Lossless
 * Bitstream Specification" (RFC 9649 section 3): prefix codes with meta
 * prefix images, LZ77 with the 2-D distance map, the colour cache, and the
 * four transforms (predictor, cross-colour, subtract-green, colour indexing).
 * Bit-exact.
 */

#include "xx_webp_internal.h"

#include <stdlib.h>
#include <string.h>

#define VL_MAX_CODE_LEN 15
#define VL_NUM_LITERAL 256
#define VL_NUM_LENGTH 24
#define VL_NUM_DISTANCE 40
#define VL_ROOT_BITS 8

typedef struct vl_bits {
    const uint8_t *p, *end;
    uint64_t acc;
    int count;
    int64_t pad; /* zero bits appended after the end of the data */
    bool bad;
} vl_bits;

/* True once a read has consumed bits past the end of the data. */
#define VL_EOS(b) ((b)->bad || (b)->pad > (b)->count)

static inline void vl_fill(vl_bits *b)
{
    while (b->count <= 56) {
        if (b->p < b->end) b->acc |= (uint64_t)(*b->p++) << b->count;
        else if (b->count < 32) b->pad += 8; /* nothing left: zeros are served, see VL_EOS */
        else break;
        b->count += 8;
    }
}

static inline uint32_t vl_read(vl_bits *b, int n)
{
    uint32_t v;
    if (n == 0) return 0;
    if (b->count < n) vl_fill(b);
    v = (uint32_t)(b->acc & (((uint64_t)1 << n) - 1));
    b->acc >>= n;
    b->count -= n;
    return v;
}

/* A canonical prefix code: an 8-bit root table for short codes, bit-by-bit
 * canonical decoding for the longer ones. */
typedef struct vl_code {
    uint16_t root[1 << VL_ROOT_BITS]; /* (symbol << 4) | length, 0 = long code */
    uint16_t count[VL_MAX_CODE_LEN + 1];
    uint16_t *sorted; /* symbols ordered by (length, symbol) */
    uint16_t single;  /* the only symbol of a zero-length code */
    bool is_single;
} vl_code;

typedef struct vl_group {
    vl_code code[5]; /* green + length + cache, red, blue, alpha, distance */
} vl_group;

static inline uint32_t vl_symbol(vl_bits *b, const vl_code *c)
{
    uint32_t e;
    int code, first, index, len;
    if (c->is_single) return c->single;
    if (b->count < 16) vl_fill(b);
    e = c->root[b->acc & ((1 << VL_ROOT_BITS) - 1)];
    if (e) {
        b->acc >>= (e & 15);
        b->count -= (int)(e & 15);
        return e >> 4;
    }
    code = first = index = 0;
    for (len = 1; len <= VL_MAX_CODE_LEN; ++len) {
        int cnt = c->count[len];
        code |= (int)(b->acc & 1);
        b->acc >>= 1;
        --b->count;
        if (code - cnt < first) return c->sorted[index + (code - first)];
        index += cnt;
        first += cnt;
        first <<= 1;
        code <<= 1;
    }
    b->bad = true; /* cannot happen for a complete code */
    return 0;
}

/* Builds the decoding tables from code lengths; false when the code is
 * neither complete nor a single symbol. */
static bool vl_build(vl_code *c, const uint8_t *lengths, int n)
{
    int offs[VL_MAX_CODE_LEN + 2], used = 0, left = 1, last = 0;
    uint32_t next[VL_MAX_CODE_LEN + 1], codeval = 0;
    memset(c->count, 0, sizeof(c->count));
    memset(c->root, 0, sizeof(c->root));
    c->is_single = false;
    c->single = 0;
    for (int i = 0; i < n; ++i) {
        if (lengths[i] > VL_MAX_CODE_LEN) return false;
        if (lengths[i]) {
            ++c->count[lengths[i]];
            ++used;
            last = i;
        }
    }
    if (used == 0) {
        /* no symbol at all: decodes as symbol 0 without reading bits */
        c->is_single = true;
        return true;
    }
    if (used == 1) {
        c->is_single = true;
        c->single = (uint16_t)last;
        return true;
    }
    for (int len = 1; len <= VL_MAX_CODE_LEN; ++len) {
        left <<= 1;
        left -= c->count[len];
        if (left < 0) return false; /* over-subscribed */
    }
    if (left != 0) return false; /* incomplete */
    c->sorted = (uint16_t *)malloc((size_t)used * sizeof(uint16_t));
    if (!c->sorted) return false;
    offs[1] = 0;
    for (int len = 1; len <= VL_MAX_CODE_LEN; ++len) offs[len + 1] = offs[len] + c->count[len];
    for (int len = 1; len <= VL_MAX_CODE_LEN; ++len) {
        next[len] = codeval;
        codeval = (codeval + c->count[len]) << 1;
    }
    for (int i = 0; i < n; ++i) {
        int len = lengths[i];
        if (!len) continue;
        c->sorted[offs[len]++] = (uint16_t)i;
        if (len <= VL_ROOT_BITS) {
            /* the stream carries the code most significant bit first */
            uint32_t code = next[len], rev = 0;
            for (int k = 0; k < len; ++k) rev |= ((code >> k) & 1) << (len - 1 - k);
            for (uint32_t v = rev; v < (1 << VL_ROOT_BITS); v += (uint32_t)1 << len) c->root[v] = (uint16_t)((i << 4) | len);
        }
        ++next[len];
    }
    return true;
}

static void vl_code_free(vl_code *c)
{
    free(c->sorted);
    c->sorted = NULL;
}

static const uint8_t vl_code_length_order[19] = {17, 18, 0, 1, 2, 3, 4, 5, 16, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};

static bool vl_read_code(vl_bits *b, vl_code *c, int alphabet, uint8_t *lengths)
{
    memset(lengths, 0, (size_t)alphabet);
    if (vl_read(b, 1)) {
        int nsym = (int)vl_read(b, 1) + 1;
        int first8 = (int)vl_read(b, 1);
        int s0 = (int)vl_read(b, first8 ? 8 : 1);
        if (s0 >= alphabet) return false;
        lengths[s0] = 1;
        if (nsym == 2) {
            int s1 = (int)vl_read(b, 8);
            if (s1 >= alphabet) return false;
            lengths[s1] = 1;
        }
    } else {
        uint8_t cl[19] = {0};
        vl_code clc;
        int ncl = 4 + (int)vl_read(b, 4), max_symbol, symbol = 0, prev = 8;
        bool ok = true;
        for (int i = 0; i < ncl; ++i) cl[vl_code_length_order[i]] = (uint8_t)vl_read(b, 3);
        memset(&clc, 0, sizeof(clc));
        if (!vl_build(&clc, cl, 19)) return false;
        if (vl_read(b, 1)) {
            int nbits = 2 + 2 * (int)vl_read(b, 3);
            max_symbol = 2 + (int)vl_read(b, nbits);
            if (max_symbol > alphabet) ok = false;
        } else max_symbol = alphabet;
        while (ok && symbol < alphabet) {
            int len;
            if (max_symbol-- == 0) break;
            if (VL_EOS(b)) ok = false;
            len = (int)vl_symbol(b, &clc);
            if (len < 16) {
                lengths[symbol++] = (uint8_t)len;
                if (len) prev = len;
            } else {
                int rep, val = 0;
                if (len == 16) {
                    rep = 3 + (int)vl_read(b, 2);
                    val = prev;
                } else if (len == 17) rep = 3 + (int)vl_read(b, 3);
                else rep = 11 + (int)vl_read(b, 7);
                if (symbol + rep > alphabet) ok = false;
                else
                    while (rep-- > 0) lengths[symbol++] = (uint8_t)val;
            }
        }
        vl_code_free(&clc);
        if (!ok) return false;
    }
    if (VL_EOS(b)) return false;
    return vl_build(c, lengths, alphabet);
}

static const uint8_t vl_code_to_plane[120] = {
    0x18, 0x07, 0x17, 0x19, 0x28, 0x06, 0x27, 0x29, 0x16, 0x1a, 0x26, 0x2a, 0x38, 0x05, 0x37, 0x39, 0x15, 0x1b, 0x36, 0x3a, 0x25, 0x2b, 0x48, 0x04,
    0x47, 0x49, 0x14, 0x1c, 0x35, 0x3b, 0x46, 0x4a, 0x24, 0x2c, 0x58, 0x45, 0x4b, 0x34, 0x3c, 0x03, 0x57, 0x59, 0x13, 0x1d, 0x56, 0x5a, 0x23, 0x2d,
    0x44, 0x4c, 0x55, 0x5b, 0x33, 0x3d, 0x68, 0x02, 0x67, 0x69, 0x12, 0x1e, 0x66, 0x6a, 0x22, 0x2e, 0x54, 0x5c, 0x43, 0x4d, 0x65, 0x6b, 0x32, 0x3e,
    0x78, 0x01, 0x77, 0x79, 0x53, 0x5d, 0x11, 0x1f, 0x64, 0x6c, 0x42, 0x4e, 0x76, 0x7a, 0x21, 0x2f, 0x75, 0x7b, 0x31, 0x3f, 0x63, 0x6d, 0x52, 0x5e,
    0x00, 0x74, 0x7c, 0x41, 0x4f, 0x10, 0x20, 0x62, 0x6e, 0x30, 0x73, 0x7d, 0x51, 0x5f, 0x40, 0x72, 0x7e, 0x61, 0x6f, 0x50, 0x71, 0x7f, 0x60, 0x70};

static inline uint32_t vl_prefix_value(vl_bits *b, uint32_t sym)
{
    uint32_t extra, offset;
    if (sym < 4) return sym + 1;
    extra = (sym - 2) >> 1;
    offset = (2 + (sym & 1)) << extra;
    return offset + vl_read(b, (int)extra) + 1;
}

static inline uint32_t vl_subsample(uint32_t size, int bits) { return (size + ((uint32_t)1 << bits) - 1) >> bits; }

/* Decodes one entropy-coded image of w * h pixels.  is_main: the level-0
 * ARGB image, which may have a meta prefix image.  *done receives the number
 * of pixels decoded. */
static xx_image_status vl_decode_image(vl_bits *b, uint32_t w, uint32_t h, bool is_main, uint32_t *out, size_t *done)
{
    xx_image_status st = XX_IMAGE_ERR_CORRUPT;
    int cache_bits = 0, prefix_bits = 0;
    uint32_t *cache = NULL, *meta = NULL;
    uint32_t meta_w = 0, ngroups = 1;
    vl_group *groups = NULL;
    uint8_t *lengths = NULL;
    size_t total = (size_t)w * h, pos = 0;
    uint32_t x = 0, y = 0;
    const vl_group *g;
    uint32_t mask;

    *done = 0;
    if (vl_read(b, 1)) {
        cache_bits = (int)vl_read(b, 4);
        if (cache_bits < 1 || cache_bits > 11) return XX_IMAGE_ERR_CORRUPT;
    }
    if (is_main && vl_read(b, 1)) {
        uint32_t mh;
        size_t mdone;
        prefix_bits = (int)vl_read(b, 3) + 2;
        meta_w = vl_subsample(w, prefix_bits);
        mh = vl_subsample(h, prefix_bits);
        meta = (uint32_t *)malloc((size_t)meta_w * mh * sizeof(uint32_t));
        if (!meta) return XX_IMAGE_ERR_MEMORY;
        st = vl_decode_image(b, meta_w, mh, false, meta, &mdone);
        if (st != XX_IMAGE_OK || mdone != (size_t)meta_w * mh) {
            free(meta);
            return st != XX_IMAGE_OK ? st : XX_IMAGE_ERR_CORRUPT;
        }
        for (size_t i = 0; i < (size_t)meta_w * mh; ++i) {
            meta[i] = (meta[i] >> 8) & 0xffff;
            if (meta[i] >= ngroups) ngroups = meta[i] + 1;
        }
        st = XX_IMAGE_ERR_CORRUPT;
    }
    if (VL_EOS(b)) goto done;
    groups = (vl_group *)calloc(ngroups, sizeof(vl_group));
    lengths = (uint8_t *)malloc(VL_NUM_LITERAL + VL_NUM_LENGTH + 2048);
    if (!groups || !lengths) {
        st = XX_IMAGE_ERR_MEMORY;
        goto done;
    }
    for (uint32_t i = 0; i < ngroups; ++i) {
        static const int sizes[5] = {VL_NUM_LITERAL + VL_NUM_LENGTH, 256, 256, 256, VL_NUM_DISTANCE};
        for (int k = 0; k < 5; ++k) {
            int alphabet = sizes[k] + (k == 0 && cache_bits ? (1 << cache_bits) : 0);
            if (!vl_read_code(b, &groups[i].code[k], alphabet, lengths)) goto done;
        }
    }
    if (cache_bits) {
        cache = (uint32_t *)calloc((size_t)1 << cache_bits, sizeof(uint32_t));
        if (!cache) {
            st = XX_IMAGE_ERR_MEMORY;
            goto done;
        }
    }
    mask = prefix_bits ? ((uint32_t)1 << prefix_bits) - 1 : 0xffffffffU;
    g = &groups[meta ? meta[0] : 0];
    st = XX_IMAGE_OK;
    while (pos < total) {
        uint32_t sym;
        if (meta && (x & mask) == 0) g = &groups[meta[(size_t)(y >> prefix_bits) * meta_w + (x >> prefix_bits)]];
        sym = vl_symbol(b, &g->code[0]);
        if (VL_EOS(b)) break;
        if (sym < VL_NUM_LITERAL) {
            uint32_t r = vl_symbol(b, &g->code[1]);
            uint32_t bl = vl_symbol(b, &g->code[2]);
            uint32_t a = vl_symbol(b, &g->code[3]);
            uint32_t px = (a << 24) | (r << 16) | (sym << 8) | bl;
            if (VL_EOS(b)) break;
            out[pos++] = px;
            if (cache) cache[(0x1e35a7bdU * px) >> (32 - cache_bits)] = px;
            if (++x == w) {
                x = 0;
                ++y;
            }
        } else if (sym < VL_NUM_LITERAL + VL_NUM_LENGTH) {
            uint32_t length = vl_prefix_value(b, sym - VL_NUM_LITERAL);
            uint32_t dsym = vl_symbol(b, &g->code[4]);
            uint32_t dcode = vl_prefix_value(b, dsym), dist;
            if (VL_EOS(b)) break;
            if (dcode > 120) dist = dcode - 120;
            else {
                int v = vl_code_to_plane[dcode - 1];
                int64_t dd = (int64_t)(v >> 4) * w + (8 - (v & 15));
                dist = dd < 1 ? 1 : (uint32_t)dd;
            }
            if (dist > pos || length > total - pos) {
                st = pos ? XX_IMAGE_OK : XX_IMAGE_ERR_CORRUPT;
                break;
            }
            for (uint32_t k = 0; k < length; ++k) {
                uint32_t px = out[pos - dist];
                out[pos++] = px;
                if (cache) cache[(0x1e35a7bdU * px) >> (32 - cache_bits)] = px;
            }
            x += length;
            while (x >= w) {
                x -= w;
                ++y;
            }
            if (meta && pos < total) g = &groups[meta[(size_t)(y >> prefix_bits) * meta_w + (x >> prefix_bits)]];
        } else {
            uint32_t idx = sym - (VL_NUM_LITERAL + VL_NUM_LENGTH), px;
            if (!cache || idx >= ((uint32_t)1 << cache_bits)) break;
            px = cache[idx];
            out[pos++] = px;
            cache[(0x1e35a7bdU * px) >> (32 - cache_bits)] = px;
            if (++x == w) {
                x = 0;
                ++y;
            }
        }
    }
    *done = pos;
done:
    if (groups) {
        for (uint32_t i = 0; i < ngroups; ++i)
            for (int k = 0; k < 5; ++k) vl_code_free(&groups[i].code[k]);
    }
    free(groups);
    free(lengths);
    free(cache);
    free(meta);
    return st;
}

/* ---- inverse transforms ------------------------------------------------------- */

typedef struct vl_transform {
    int type; /* 0 predictor, 1 cross-colour, 2 subtract green, 3 colour indexing */
    int bits;
    uint32_t width; /* image width this transform produces */
    uint32_t *data;
    uint32_t data_w, data_h, table_size;
} vl_transform;

static inline uint32_t vl_add(uint32_t a, uint32_t b)
{
    uint32_t ag = (a & 0xff00ff00U) + (b & 0xff00ff00U), rb = (a & 0x00ff00ffU) + (b & 0x00ff00ffU);
    return (ag & 0xff00ff00U) | (rb & 0x00ff00ffU);
}

static inline uint32_t vl_avg2(uint32_t a, uint32_t b) { return (((a ^ b) & 0xfefefefeU) >> 1) + (a & b); }

static inline int vl_abs(int v) { return v < 0 ? -v : v; }

static inline uint32_t vl_select(uint32_t l, uint32_t t, uint32_t tl)
{
    int pl = 0, pt = 0;
    for (int s = 0; s < 32; s += 8) {
        int cl = (int)((l >> s) & 0xff), ct = (int)((t >> s) & 0xff), ctl = (int)((tl >> s) & 0xff);
        pl += vl_abs(ct - ctl); /* |p - L| with p = L + T - TL */
        pt += vl_abs(cl - ctl);
    }
    return pl < pt ? l : t;
}

static inline uint32_t vl_clip255(int v) { return v < 0 ? 0 : v > 255 ? 255 : (uint32_t)v; }

static inline uint32_t vl_clamp_add_sub_full(uint32_t a, uint32_t b, uint32_t c)
{
    uint32_t r = 0;
    for (int s = 0; s < 32; s += 8) r |= vl_clip255((int)((a >> s) & 0xff) + (int)((b >> s) & 0xff) - (int)((c >> s) & 0xff)) << s;
    return r;
}

static inline uint32_t vl_clamp_add_sub_half(uint32_t a, uint32_t b)
{
    uint32_t r = 0;
    for (int s = 0; s < 32; s += 8) {
        int ca = (int)((a >> s) & 0xff), cb = (int)((b >> s) & 0xff);
        r |= vl_clip255(ca + (ca - cb) / 2) << s;
    }
    return r;
}

static void vl_inverse_predictor(const vl_transform *t, uint32_t *px, uint32_t w, uint32_t h)
{
    if (!w || !h) return;
    px[0] = vl_add(px[0], 0xff000000U);
    for (uint32_t x = 1; x < w; ++x) px[x] = vl_add(px[x], px[x - 1]);
    for (uint32_t y = 1; y < h; ++y) {
        uint32_t *row = px + (size_t)y * w, *up = row - w;
        const uint32_t *modes = t->data + (size_t)(y >> t->bits) * t->data_w;
        row[0] = vl_add(row[0], up[0]);
        for (uint32_t x = 1; x < w; ++x) {
            uint32_t L = row[x - 1], T = up[x], TL = up[x - 1], TR = up[x + 1], pred; /* up[w] is row[0]: the specified wrap */
            switch ((modes[x >> t->bits] >> 8) & 15) {
            case 0: pred = 0xff000000U; break;
            case 1: pred = L; break;
            case 2: pred = T; break;
            case 3: pred = TR; break;
            case 4: pred = TL; break;
            case 5: pred = vl_avg2(vl_avg2(L, TR), T); break;
            case 6: pred = vl_avg2(L, TL); break;
            case 7: pred = vl_avg2(L, T); break;
            case 8: pred = vl_avg2(TL, T); break;
            case 9: pred = vl_avg2(T, TR); break;
            case 10: pred = vl_avg2(vl_avg2(L, TL), vl_avg2(T, TR)); break;
            case 11: pred = vl_select(L, T, TL); break;
            case 12: pred = vl_clamp_add_sub_full(L, T, TL); break;
            case 13: pred = vl_clamp_add_sub_half(vl_avg2(L, T), TL); break;
            default: pred = 0xff000000U; break; /* 14, 15: treated as black like the reference */
            }
            row[x] = vl_add(row[x], pred);
        }
    }
}

static inline int vl_delta(uint32_t t, uint32_t c) { return ((int)(int8_t)t * (int)(int8_t)c) >> 5; }

static void vl_inverse_cross_color(const vl_transform *t, uint32_t *px, uint32_t w, uint32_t h)
{
    for (uint32_t y = 0; y < h; ++y) {
        uint32_t *row = px + (size_t)y * w;
        const uint32_t *codes = t->data + (size_t)(y >> t->bits) * t->data_w;
        for (uint32_t x = 0; x < w; ++x) {
            uint32_t code = codes[x >> t->bits], argb = row[x];
            uint32_t g2r = code & 0xff, g2b = (code >> 8) & 0xff, r2b = (code >> 16) & 0xff;
            uint32_t green = (argb >> 8) & 0xff, red = (argb >> 16) & 0xff, blue = argb & 0xff;
            red = (red + (uint32_t)vl_delta(g2r, green)) & 0xff;
            blue = (blue + (uint32_t)vl_delta(g2b, green)) & 0xff;
            blue = (blue + (uint32_t)vl_delta(r2b, red)) & 0xff;
            row[x] = (argb & 0xff00ff00U) | (red << 16) | blue;
        }
    }
}

/* Expands packed palette indices (in place, from the end so the narrower
 * packed rows are not overwritten before they are read). */
static void vl_inverse_indexing(const vl_transform *t, const uint32_t *src, uint32_t src_w, uint32_t *dst, uint32_t w, uint32_t h)
{
    int bits_per_pixel = 8 >> t->bits;
    uint32_t mask = ((uint32_t)1 << bits_per_pixel) - 1, per = (uint32_t)1 << t->bits;
    for (uint32_t yy = h; yy-- > 0;) {
        const uint32_t *srow = src + (size_t)yy * src_w;
        uint32_t *drow = dst + (size_t)yy * w;
        for (uint32_t x = w; x-- > 0;) {
            uint32_t packed = (srow[x >> t->bits] >> 8) & 0xff;
            uint32_t idx = t->bits ? (packed >> ((x & (per - 1)) * (uint32_t)bits_per_pixel)) & mask : packed;
            drow[x] = idx < t->table_size ? t->data[idx] : 0;
        }
    }
}

bool xx_webp_vp8l_info(const uint8_t *d, size_t n, uint32_t *w, uint32_t *h, bool *alpha)
{
    uint32_t v;
    if (n < 5 || d[0] != 0x2f) return false;
    v = xx_image_rd_u32le(d + 1);
    if ((v >> 29) != 0) return false; /* version */
    *w = (v & 0x3fff) + 1;
    *h = ((v >> 14) & 0x3fff) + 1;
    *alpha = ((v >> 28) & 1) != 0;
    return true;
}

xx_image_status xx_webp_vp8l_decode(const uint8_t *d, size_t n, bool headerless, uint32_t *width, uint32_t *height, uint64_t max_pixels, uint32_t **argb, bool *partial)
{
    vl_bits b;
    vl_transform tr[4];
    int ntr = 0;
    uint32_t w, h, cur_w, seen = 0;
    uint32_t *px = NULL;
    size_t done = 0;
    xx_image_status st = XX_IMAGE_ERR_CORRUPT;

    *argb = NULL;
    *partial = false;
    memset(tr, 0, sizeof(tr));
    memset(&b, 0, sizeof(b));
    if (headerless) {
        w = *width;
        h = *height;
        b.p = d;
    } else {
        bool alpha;
        if (!xx_webp_vp8l_info(d, n, &w, &h, &alpha)) return XX_IMAGE_ERR_FORMAT;
        *width = w;
        *height = h;
        b.p = d + 5;
    }
    b.end = d + n;
    if (!w || !h) return XX_IMAGE_ERR_CORRUPT;
    if ((uint64_t)w * h > max_pixels) return XX_IMAGE_ERR_LIMIT;
    cur_w = w;
    while (vl_read(&b, 1)) {
        vl_transform *t;
        int type = (int)vl_read(&b, 2);
        size_t got;
        if (VL_EOS(&b) || (seen & (1U << type)) || ntr >= 4) goto done;
        seen |= 1U << type;
        t = &tr[ntr];
        t->type = type;
        t->width = cur_w;
        if (type == 0 || type == 1) {
            t->bits = (int)vl_read(&b, 3) + 2;
            t->data_w = vl_subsample(cur_w, t->bits);
            t->data_h = vl_subsample(h, t->bits);
            t->data = (uint32_t *)malloc((size_t)t->data_w * t->data_h * sizeof(uint32_t));
            if (!t->data) {
                st = XX_IMAGE_ERR_MEMORY;
                goto done;
            }
            ++ntr;
            st = vl_decode_image(&b, t->data_w, t->data_h, false, t->data, &got);
            if (st != XX_IMAGE_OK) goto done;
            st = XX_IMAGE_ERR_CORRUPT;
            if (got != (size_t)t->data_w * t->data_h) goto done;
        } else if (type == 3) {
            uint32_t size = vl_read(&b, 8) + 1;
            t->table_size = size;
            t->bits = size <= 2 ? 3 : size <= 4 ? 2 : size <= 16 ? 1 : 0;
            t->data = (uint32_t *)malloc(256 * sizeof(uint32_t));
            if (!t->data) {
                st = XX_IMAGE_ERR_MEMORY;
                goto done;
            }
            ++ntr;
            st = vl_decode_image(&b, size, 1, false, t->data, &got);
            if (st != XX_IMAGE_OK) goto done;
            st = XX_IMAGE_ERR_CORRUPT;
            if (got != size) goto done;
            for (uint32_t i = 1; i < size; ++i) t->data[i] = vl_add(t->data[i], t->data[i - 1]);
            cur_w = vl_subsample(cur_w, t->bits);
        } else ++ntr;
    }
    if (VL_EOS(&b)) goto done;
    px = (uint32_t *)calloc((size_t)w * h, sizeof(uint32_t));
    if (!px) {
        st = XX_IMAGE_ERR_MEMORY;
        goto done;
    }
    st = vl_decode_image(&b, cur_w, h, true, px, &done);
    if (st != XX_IMAGE_OK) goto done;
    if (done == 0) {
        st = XX_IMAGE_ERR_CORRUPT;
        goto done;
    }
    if (done < (size_t)cur_w * h) *partial = true;
    for (int i = ntr - 1; i >= 0; --i) {
        const vl_transform *t = &tr[i];
        if (t->type == 0) vl_inverse_predictor(t, px, t->width, h);
        else if (t->type == 1) vl_inverse_cross_color(t, px, t->width, h);
        else if (t->type == 2) {
            size_t count = (size_t)t->width * h;
            for (size_t k = 0; k < count; ++k) {
                uint32_t v = px[k], g = (v >> 8) & 0xff;
                px[k] = (v & 0xff00ff00U) | ((((v >> 16) & 0xff) + g) & 0xff) << 16 | (((v & 0xff) + g) & 0xff);
            }
        } else vl_inverse_indexing(t, px, vl_subsample(t->width, t->bits), px, t->width, h);
    }
    *argb = px;
    px = NULL;
    st = XX_IMAGE_OK;
done:
    for (int i = 0; i < 4; ++i) free(tr[i].data);
    free(px);
    return st;
}
