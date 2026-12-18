/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * OpenEXR (.exr) image codec, written from the OpenEXR file layout
 * documentation (https://openexr.com/en/latest/OpenEXRFileLayout.html) and
 * the published descriptions of its compression methods.
 *
 * Load: flat scan-line and tiled parts (tiled: level 0 only), single-part and
 * multi-part files (every flat part becomes a frame; deep parts are skipped),
 * compression NONE, RLE, ZIPS, ZIP, PIZ, PXR24, B44 and B44A (DWAA / DWAB
 * return XX_IMAGE_ERR_UNSUPPORTED), pixel types HALF, FLOAT and UINT, channel
 * subsampling.  Channels R, G, B, A (or Y, or Y + RY + BY, optionally inside
 * the first layer "layer.R") are picked; the frame is the data window.
 *
 * The xx_image model is RGBA8, so the float samples are tone mapped exactly
 * like the Radiance HDR codec does: clamp(v ^ (1 / 2.2)) * 255.  Alpha is
 * linear; colour is stored premultiplied in EXR and is divided by alpha here
 * (straight alpha) before the tone mapping.
 */

#include "xxfclib/formats/image/xx_image_codec.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define EXR_MAX_CHANNELS 1024
#define EXR_MAX_PARTS 256

enum { EXR_UINT = 0, EXR_HALF = 1, EXR_FLOAT = 2 };
enum { EXR_C_NONE = 0, EXR_C_RLE, EXR_C_ZIPS, EXR_C_ZIP, EXR_C_PIZ, EXR_C_PXR24, EXR_C_B44, EXR_C_B44A, EXR_C_DWAA, EXR_C_DWAB };

typedef struct exr_channel {
    char name[256];
    int type;      /* EXR_UINT / EXR_HALF / EXR_FLOAT */
    int size;      /* bytes per sample */
    int plinear;
    int32_t xs, ys;
    int role;      /* -1 unused, 0 R, 1 G, 2 B, 3 A, 4 Y, 5 RY, 6 BY */
    float *plane;  /* decoded samples of a used channel: pw * ph */
    uint32_t pw, ph;
} exr_channel;

typedef struct exr_part {
    exr_channel *ch;
    int nch;
    int compression;
    int32_t min_x, min_y, max_x, max_y;
    int32_t disp[4];
    bool tiled, deep;
    uint32_t tile_w, tile_h;
    int level_mode;
    int line_order;
    uint32_t chunk_count; /* from the header (multi-part) or computed */
    bool have_chunk_count;
    char name[64];
    char type[32];
    float yw[3]; /* luminance weights of R, G, B (from the chromaticities; Rec. 709 by default) */
} exr_part;

/* ---- small helpers ------------------------------------------------------- */

static int exr_probe(const uint8_t *d, size_t n)
{
    if (n < 8 || d[0] != 0x76 || d[1] != 0x2f || d[2] != 0x31 || d[3] != 0x01) return 0;
    return d[4] == 2 ? 100 : 60;
}

static inline int32_t exr_i32(const uint8_t *p) { return (int32_t)xx_image_rd_u32le(p); }

static inline uint64_t exr_u64(const uint8_t *p) { return (uint64_t)xx_image_rd_u32le(p) | ((uint64_t)xx_image_rd_u32le(p + 4) << 32); }

/* floor(a / b) for b > 0 */
static inline int64_t exr_floordiv(int64_t a, int64_t b) { return a >= 0 ? a / b : -((-a + b - 1) / b); }

/* number of multiples of s in [a, b] */
static inline int64_t exr_samples(int32_t s, int64_t a, int64_t b)
{
    if (b < a) return 0;
    return exr_floordiv(b, s) - exr_floordiv(a - 1, s);
}

static float exr_half_to_float(uint16_t h)
{
    uint32_t sign = (uint32_t)(h >> 15) << 31, e = (h >> 10) & 31, m = h & 1023, u;
    float f;
    if (e == 0) {
        if (m == 0) u = sign;
        else {
            e = 1;
            while (!(m & 1024)) {
                m <<= 1;
                --e;
            }
            m &= 1023;
            u = sign | ((e + 112) << 23) | (m << 13);
        }
    } else if (e == 31) u = sign | 0x7f800000U | (m << 13);
    else u = sign | ((e + 112) << 23) | (m << 13);
    memcpy(&f, &u, 4);
    return f;
}

static uint16_t exr_float_to_half(float f)
{
    uint32_t u, sign, m;
    int e;
    memcpy(&u, &f, 4);
    sign = (u >> 16) & 0x8000U;
    e = (int)((u >> 23) & 255) - 127;
    m = u & 0x7fffffU;
    if (e == 128) return (uint16_t)(sign | 0x7c00U | (m ? 0x200U : 0));
    if (e > 15) return (uint16_t)(sign | 0x7c00U);
    if (e >= -14) {
        uint32_t h = ((uint32_t)(e + 15) << 10) | (m >> 13);
        uint32_t rem = m & 0x1fffU;
        if (rem > 0x1000U || (rem == 0x1000U && (h & 1))) ++h;
        return (uint16_t)(sign | h);
    }
    if (e >= -25) {
        uint32_t shift = (uint32_t)(-14 - e) + 13;
        uint32_t full = m | 0x800000U;
        uint32_t h = full >> shift;
        uint32_t rem = full & ((1U << shift) - 1), half = 1U << (shift - 1);
        if (rem > half || (rem == half && (h & 1))) ++h;
        return (uint16_t)(sign | h);
    }
    return (uint16_t)sign;
}

/* ---- header ---------------------------------------------------------------- */

static void exr_part_free(exr_part *p)
{
    if (p->ch) {
        for (int i = 0; i < p->nch; ++i) free(p->ch[i].plane);
        free(p->ch);
    }
    p->ch = NULL;
    p->nch = 0;
}

/* Reads a NUL-terminated string of at most max-1 bytes; returns false at the
 * end of the data. */
static bool exr_cstr(const uint8_t *d, size_t n, size_t *pos, char *out, size_t max)
{
    size_t p = *pos, k = 0;
    while (p < n && d[p]) {
        if (k + 1 >= max) return false;
        out[k++] = (char)d[p++];
    }
    if (p >= n) return false;
    out[k] = 0;
    *pos = p + 1;
    return true;
}

static xx_image_status exr_parse_chlist(const uint8_t *v, size_t n, exr_part *part)
{
    size_t p = 0;
    int cap = 0;
    while (p < n && v[p]) {
        exr_channel *c;
        if (part->nch >= EXR_MAX_CHANNELS) return XX_IMAGE_ERR_UNSUPPORTED;
        if (part->nch == cap) {
            exr_channel *nc;
            cap = cap ? cap * 2 : 8;
            nc = (exr_channel *)realloc(part->ch, (size_t)cap * sizeof(exr_channel));
            if (!nc) return XX_IMAGE_ERR_MEMORY;
            part->ch = nc;
        }
        c = &part->ch[part->nch];
        memset(c, 0, sizeof(*c));
        if (!exr_cstr(v, n, &p, c->name, sizeof(c->name))) return XX_IMAGE_ERR_CORRUPT;
        if (!xx_image_in_range(n, p, 16)) return XX_IMAGE_ERR_CORRUPT;
        c->type = exr_i32(v + p);
        c->plinear = v[p + 4];
        c->xs = exr_i32(v + p + 8);
        c->ys = exr_i32(v + p + 12);
        p += 16;
        if (c->type < 0 || c->type > 2) return XX_IMAGE_ERR_CORRUPT;
        if (c->xs < 1 || c->ys < 1 || c->xs > 4096 || c->ys > 4096) return XX_IMAGE_ERR_CORRUPT;
        c->size = c->type == EXR_HALF ? 2 : 4;
        c->role = -1;
        ++part->nch;
    }
    return XX_IMAGE_OK;
}

/* Parses one header at *pos.  *empty is set when the header has no attribute
 * (the terminator of a multi-part header list). */
static xx_image_status exr_parse_header(const uint8_t *d, size_t n, size_t *pos, bool long_names, exr_part *part, bool *empty, xx_image *img, bool props)
{
    size_t p = *pos;
    bool have_ch = false, have_comp = false, have_dw = false;
    int attrs = 0;
    memset(part, 0, sizeof(*part));
    part->yw[0] = 0.2126f;
    part->yw[1] = 0.7152f;
    part->yw[2] = 0.0722f;
    *empty = false;
    for (;;) {
        char name[256], type[256];
        size_t max_name = long_names ? 256 : 32;
        uint32_t size;
        const uint8_t *v;
        if (p >= n) return XX_IMAGE_ERR_CORRUPT;
        if (d[p] == 0) {
            ++p;
            break;
        }
        if (!exr_cstr(d, n, &p, name, max_name) || !exr_cstr(d, n, &p, type, max_name)) return XX_IMAGE_ERR_CORRUPT;
        if (!xx_image_in_range(n, p, 4)) return XX_IMAGE_ERR_CORRUPT;
        size = xx_image_rd_u32le(d + p);
        p += 4;
        if (!xx_image_in_range(n, p, size)) return XX_IMAGE_ERR_CORRUPT;
        v = d + p;
        p += size;
        if (++attrs > 65536) return XX_IMAGE_ERR_CORRUPT;
        if (!strcmp(name, "channels") && !strcmp(type, "chlist")) {
            xx_image_status st;
            if (have_ch) return XX_IMAGE_ERR_CORRUPT;
            st = exr_parse_chlist(v, size, part);
            if (st != XX_IMAGE_OK) return st;
            have_ch = true;
        } else if (!strcmp(name, "compression") && size >= 1) {
            part->compression = v[0];
            have_comp = true;
        } else if (!strcmp(name, "dataWindow") && size >= 16) {
            part->min_x = exr_i32(v);
            part->min_y = exr_i32(v + 4);
            part->max_x = exr_i32(v + 8);
            part->max_y = exr_i32(v + 12);
            have_dw = true;
        } else if (!strcmp(name, "displayWindow") && size >= 16) {
            for (int i = 0; i < 4; ++i) part->disp[i] = exr_i32(v + i * 4);
        } else if (!strcmp(name, "lineOrder") && size >= 1) {
            part->line_order = v[0];
        } else if (!strcmp(name, "tiles") && size >= 9) {
            part->tile_w = xx_image_rd_u32le(v);
            part->tile_h = xx_image_rd_u32le(v + 4);
            part->level_mode = v[8] & 15;
            if (!part->type[0]) part->tiled = true;
        } else if (!strcmp(name, "type") && !strcmp(type, "string")) {
            size_t k = size < sizeof(part->type) - 1 ? size : sizeof(part->type) - 1;
            memcpy(part->type, v, k);
            part->type[k] = 0;
            part->tiled = !strcmp(part->type, "tiledimage");
            part->deep = !strcmp(part->type, "deepscanline") || !strcmp(part->type, "deeptile");
        } else if (!strcmp(name, "name") && !strcmp(type, "string")) {
            size_t k = size < sizeof(part->name) - 1 ? size : sizeof(part->name) - 1;
            memcpy(part->name, v, k);
            part->name[k] = 0;
        } else if (!strcmp(name, "chromaticities") && size >= 32) {
            /* the Y row of the RGB -> XYZ matrix for these primaries and white point */
            double c[8], X, Z, dd, sr, sg, sb, sum;
            for (int i = 0; i < 8; ++i) {
                uint32_t u = xx_image_rd_u32le(v + i * 4);
                float f;
                memcpy(&f, &u, 4);
                c[i] = (double)f;
            }
            if (c[7] > 1e-6 || c[7] < -1e-6) {
                X = c[6] / c[7];
                Z = (1.0 - c[6] - c[7]) / c[7];
                dd = c[0] * (c[5] - c[3]) + c[4] * (c[3] - c[1]) + c[2] * (c[1] - c[5]);
                sr = (X * (c[5] - c[3]) - c[2] * ((c[5] - 1.0) + c[5] * (X + Z)) + c[4] * ((c[3] - 1.0) + c[3] * (X + Z)));
                sg = (X * (c[1] - c[5]) + c[0] * ((c[5] - 1.0) + c[5] * (X + Z)) - c[4] * ((c[1] - 1.0) + c[1] * (X + Z)));
                sb = (X * (c[3] - c[1]) - c[0] * ((c[3] - 1.0) + c[3] * (X + Z)) + c[2] * ((c[1] - 1.0) + c[1] * (X + Z)));
                sr *= c[1];
                sg *= c[3];
                sb *= c[5];
                sum = sr + sg + sb; /* dd cancels in the ratios */
                (void)dd;
                if (sum - sum == 0.0 && (sum > 1e-9 || sum < -1e-9) && sg / sum > 1e-4 && sg / sum < 1e4 && sr / sum > -1e4 && sr / sum < 1e4 && sb / sum > -1e4 &&
                    sb / sum < 1e4) {
                    part->yw[0] = (float)(sr / sum);
                    part->yw[1] = (float)(sg / sum);
                    part->yw[2] = (float)(sb / sum);
                }
            }
        } else if (!strcmp(name, "chunkCount") && size >= 4) {
            part->chunk_count = xx_image_rd_u32le(v);
            part->have_chunk_count = true;
        } else if (props && img) {
            if (!strcmp(type, "string") && size < 4096) xx_image_add_prop_textn(img, "EXR", name, (const char *)v, size);
            else if (!strcmp(type, "float") && size == 4) {
                float f;
                memcpy(&f, v, 4);
                xx_image_add_prop_real(img, "EXR", name, (double)f);
            } else if (!strcmp(type, "int") && size == 4) xx_image_add_prop_int(img, "EXR", name, exr_i32(v));
        }
    }
    *pos = p;
    if (attrs == 0) {
        *empty = true;
        return XX_IMAGE_OK;
    }
    if (!have_ch || !have_comp || !have_dw || part->nch == 0) return XX_IMAGE_ERR_CORRUPT;
    if (part->max_x < part->min_x || part->max_y < part->min_y) return XX_IMAGE_ERR_CORRUPT;
    /* keep every coordinate computation far from overflow */
    if (part->min_x < -0x3fffffff || part->min_y < -0x3fffffff || part->max_x > 0x3fffffff || part->max_y > 0x3fffffff) return XX_IMAGE_ERR_CORRUPT;
    if (part->tiled && (part->tile_w == 0 || part->tile_h == 0 || part->tile_w > 0x3fffffffU || part->tile_h > 0x3fffffffU)) return XX_IMAGE_ERR_CORRUPT;
    return XX_IMAGE_OK;
}

/* Assigns roles (R G B A Y RY BY) to channels: the unprefixed ones, else those
 * of the first layer that has any. */
static void exr_pick_channels(exr_part *part)
{
    static const char *const names[7] = {"R", "G", "B", "A", "Y", "RY", "BY"};
    bool any = false;
    const char *prefix = NULL;
    size_t prefix_len = 0;
    for (int pass = 0; pass < 2 && !any; ++pass) {
        for (int i = 0; i < part->nch; ++i) {
            exr_channel *c = &part->ch[i];
            const char *base = c->name;
            const char *dot = strrchr(c->name, '.');
            if (pass == 0) {
                if (dot) continue;
            } else {
                if (!dot) continue;
                if (!prefix) {
                    /* the first layer that holds a recognised channel */
                    bool known = false;
                    for (int r = 0; r < 7; ++r)
                        if (!strcmp(dot + 1, names[r])) known = true;
                    if (!known) continue;
                    prefix = c->name;
                    prefix_len = (size_t)(dot - c->name) + 1;
                } else if (strncmp(c->name, prefix, prefix_len) != 0 || (size_t)(dot - c->name) + 1 != prefix_len) continue;
                base = dot + 1;
            }
            for (int r = 0; r < 7; ++r) {
                if (!strcmp(base, names[r])) {
                    bool dup = false;
                    for (int k = 0; k < i; ++k)
                        if (part->ch[k].role == r) dup = true;
                    if (!dup) {
                        c->role = r;
                        any = true;
                    }
                }
            }
        }
    }
    if (!any) part->ch[0].role = 4; /* unknown names: show the first channel as gray */
}

/* ---- decompression --------------------------------------------------------- */

/* Byte layout of one block (lines y0..y1, columns x0..x1) and helpers. */
typedef struct exr_block {
    int32_t x0, x1, y0, y1;
    size_t raw_size;
} exr_block;

static bool exr_block_size(const exr_part *part, exr_block *b)
{
    uint64_t total = 0;
    for (int i = 0; i < part->nch; ++i) {
        const exr_channel *c = &part->ch[i];
        uint64_t nx = (uint64_t)exr_samples(c->xs, b->x0, b->x1), ny = (uint64_t)exr_samples(c->ys, b->y0, b->y1);
        total += nx * ny * (uint64_t)c->size;
        if (total > ((uint64_t)1 << 31)) return false;
    }
    b->raw_size = (size_t)total;
    return true;
}

/* Undo the byte predictor and the even / odd interleaving of ZIP and RLE. */
static void exr_unpredict(uint8_t *tmp, uint8_t *out, size_t n)
{
    size_t half = (n + 1) / 2;
    for (size_t i = 1; i < n; ++i) tmp[i] = (uint8_t)(tmp[i - 1] + tmp[i] - 128);
    for (size_t i = 0; i < n; ++i) out[i] = (i & 1) ? tmp[half + i / 2] : tmp[i / 2];
}

static bool exr_unrle(const uint8_t *in, size_t in_size, uint8_t *out, size_t out_size)
{
    size_t ip = 0, op = 0;
    while (ip < in_size) {
        int c = (int8_t)in[ip++];
        if (c < 0) {
            size_t k = (size_t)(-c);
            if (k > in_size - ip || k > out_size - op) return false;
            memcpy(out + op, in + ip, k);
            ip += k;
            op += k;
        } else {
            size_t k = (size_t)c + 1;
            if (ip >= in_size || k > out_size - op) return false;
            memset(out + op, in[ip++], k);
            op += k;
        }
    }
    return op == out_size;
}

/* PXR24: zlib stream of byte planes with a per-line, per-channel delta. */
static bool exr_unpxr24(const exr_part *part, const exr_block *b, const uint8_t *in, size_t in_size, uint8_t *out)
{
    uint8_t *tmp = NULL;
    size_t tmp_size = 0, tp = 0, op = 0, limit = 0;
    bool ok = false;
    for (int i = 0; i < part->nch; ++i) {
        const exr_channel *c = &part->ch[i];
        limit += (size_t)exr_samples(c->xs, b->x0, b->x1) * (size_t)exr_samples(c->ys, b->y0, b->y1) * (size_t)(c->type == EXR_FLOAT ? 3 : c->size);
    }
    if (xx_image_zlib_inflate(in, in_size, limit, limit, &tmp, &tmp_size) != XX_IMAGE_OK) return false;
    for (int32_t y = b->y0; y <= b->y1; ++y) {
        for (int i = 0; i < part->nch; ++i) {
            const exr_channel *c = &part->ch[i];
            size_t n;
            uint32_t pixel = 0;
            if (exr_floordiv(y, c->ys) * c->ys != y) continue;
            n = (size_t)exr_samples(c->xs, b->x0, b->x1);
            if (c->type == EXR_HALF) {
                if (n * 2 > tmp_size - tp) goto done;
                for (size_t j = 0; j < n; ++j) {
                    pixel += ((uint32_t)tmp[tp + j] << 8) | tmp[tp + n + j];
                    out[op++] = (uint8_t)pixel;
                    out[op++] = (uint8_t)(pixel >> 8);
                }
                tp += n * 2;
            } else if (c->type == EXR_UINT) {
                if (n * 4 > tmp_size - tp) goto done;
                for (size_t j = 0; j < n; ++j) {
                    pixel += ((uint32_t)tmp[tp + j] << 24) | ((uint32_t)tmp[tp + n + j] << 16) | ((uint32_t)tmp[tp + 2 * n + j] << 8) | tmp[tp + 3 * n + j];
                    out[op++] = (uint8_t)pixel;
                    out[op++] = (uint8_t)(pixel >> 8);
                    out[op++] = (uint8_t)(pixel >> 16);
                    out[op++] = (uint8_t)(pixel >> 24);
                }
                tp += n * 4;
            } else {
                if (n * 3 > tmp_size - tp) goto done;
                for (size_t j = 0; j < n; ++j) {
                    pixel += ((uint32_t)tmp[tp + j] << 24) | ((uint32_t)tmp[tp + n + j] << 16) | ((uint32_t)tmp[tp + 2 * n + j] << 8);
                    out[op++] = (uint8_t)pixel;
                    out[op++] = (uint8_t)(pixel >> 8);
                    out[op++] = (uint8_t)(pixel >> 16);
                    out[op++] = (uint8_t)(pixel >> 24);
                }
                tp += n * 3;
            }
        }
    }
    ok = op == b->raw_size;
done:
    free(tmp);
    return ok;
}

/* ---- PIZ ------------------------------------------------------------------- */

#define PIZ_ENCSIZE 65537
#define PIZ_MAXLEN 58

typedef struct piz_bits {
    const uint8_t *p, *end;
    uint64_t acc;
    int count;
} piz_bits;

static inline uint32_t piz_get(piz_bits *b, int n)
{
    while (b->count < n) {
        b->acc = (b->acc << 8) | (b->p < b->end ? *b->p++ : 0);
        b->count += 8;
    }
    b->count -= n;
    return (uint32_t)((b->acc >> b->count) & ((1U << n) - 1));
}

/* Huffman-decodes n_out 16-bit values; false on a malformed stream. */
static bool piz_huf_uncompress(const uint8_t *in, size_t in_size, uint16_t *out, size_t n_out)
{
    uint32_t im, iM, nbits;
    uint8_t *len = NULL;
    uint32_t *sorted = NULL;
    uint64_t base[PIZ_MAXLEN + 2];
    uint32_t count[PIZ_MAXLEN + 2], first[PIZ_MAXLEN + 2];
    piz_bits bs;
    bool ok = false;
    size_t op = 0;
    uint64_t total_bits, used = 0;
    uint32_t nsym = 0;
    int min_len = PIZ_MAXLEN + 1;

    if (n_out == 0) return true;
    if (in_size < 20) return false;
    im = xx_image_rd_u32le(in);
    iM = xx_image_rd_u32le(in + 4);
    nbits = xx_image_rd_u32le(in + 12);
    if (im >= PIZ_ENCSIZE || iM >= PIZ_ENCSIZE || im > iM) return false;
    len = (uint8_t *)calloc(PIZ_ENCSIZE, 1);
    sorted = (uint32_t *)malloc(PIZ_ENCSIZE * sizeof(uint32_t));
    if (!len || !sorted) goto done;

    /* packed code lengths, 6 bits each, with zero runs */
    bs.p = in + 20;
    bs.end = in + in_size;
    bs.acc = 0;
    bs.count = 0;
    for (uint32_t i = im; i <= iM;) {
        uint32_t l;
        if (bs.p >= bs.end && bs.count < 6) goto done;
        l = piz_get(&bs, 6);
        if (l == 63) {
            uint32_t run = piz_get(&bs, 8) + 6;
            if (run > iM - i + 1) goto done;
            i += run;
        } else if (l >= 59) {
            uint32_t run = l - 59 + 2;
            if (run > iM - i + 1) goto done;
            i += run;
        } else len[i++] = (uint8_t)l;
    }
    /* the code data starts at the next byte */
    {
        const uint8_t *data = bs.p - bs.count / 8;
        if (nbits > (uint64_t)(in + in_size - data) * 8) goto done;
        total_bits = nbits;
        bs.p = data;
        bs.acc = 0;
        bs.count = 0;
    }
    /* canonical codes: the longest codes take the smallest values */
    memset(count, 0, sizeof(count));
    for (uint32_t i = im; i <= iM; ++i) ++count[len[i]];
    count[0] = 0;
    {
        uint64_t c = 0;
        for (int l = PIZ_MAXLEN; l > 0; --l) {
            uint64_t nc = (c + count[l]) >> 1;
            base[l] = c;
            c = nc;
        }
    }
    {
        uint32_t at = 0;
        uint32_t fill[PIZ_MAXLEN + 2];
        for (int l = 1; l <= PIZ_MAXLEN; ++l) {
            first[l] = at;
            fill[l] = at;
            at += count[l];
            if (count[l] && l < min_len) min_len = l;
        }
        nsym = at;
        for (uint32_t i = im; i <= iM; ++i)
            if (len[i]) sorted[fill[len[i]]++] = i;
    }
    if (nsym == 0) goto done;

    while (op < n_out) {
        uint64_t code = 0;
        int l = 0;
        uint32_t sym = 0;
        bool found = false;
        while (l < PIZ_MAXLEN) {
            if (used >= total_bits) goto done;
            code = (code << 1) | piz_get(&bs, 1);
            ++used;
            ++l;
            if (l >= min_len && count[l] && code >= base[l] && code - base[l] < count[l]) {
                sym = sorted[first[l] + (uint32_t)(code - base[l])];
                found = true;
                break;
            }
        }
        if (!found) goto done;
        if (sym == iM) {
            /* run: repeat the previous value */
            uint32_t run;
            if (used + 8 > total_bits || op == 0) goto done;
            run = piz_get(&bs, 8);
            used += 8;
            if (run > n_out - op) goto done;
            for (uint32_t k = 0; k < run; ++k, ++op) out[op] = out[op - 1];
        } else out[op++] = (uint16_t)sym;
    }
    ok = true;
done:
    free(len);
    free(sorted);
    return ok;
}

static inline void piz_wdec14(uint16_t l, uint16_t h, uint16_t *a, uint16_t *b)
{
    int ls = (int16_t)l, hs = (int16_t)h;
    int ai = ls + (hs & 1) + (hs >> 1);
    *a = (uint16_t)ai;
    *b = (uint16_t)(ai - hs);
}

static inline void piz_wdec16(uint16_t l, uint16_t h, uint16_t *a, uint16_t *b)
{
    int m = l, d = h;
    int bb = (m - (d >> 1)) & 0xffff;
    int aa = (d + bb - 0x8000) & 0xffff;
    *b = (uint16_t)bb;
    *a = (uint16_t)aa;
}

static void piz_wav2_decode(uint16_t *in, int64_t nx, int64_t ox, int64_t ny, int64_t oy, uint16_t mx)
{
    bool w14 = mx < (1 << 14);
    int64_t n = nx > ny ? ny : nx, p = 1, p2;
    while (p <= n) p <<= 1;
    p >>= 1;
    p2 = p;
    p >>= 1;
    while (p >= 1) {
        int64_t py = 0, ey = oy * (ny - p2), oy1 = oy * p, oy2 = oy * p2, ox1 = ox * p, ox2 = ox * p2, px, ex;
        uint16_t i00, i01, i10, i11;
        for (; py <= ey; py += oy2) {
            px = py;
            ex = py + ox * (nx - p2);
            for (; px <= ex; px += ox2) {
                uint16_t *q = in + px, *p01 = q + ox1, *p10 = q + oy1, *p11 = p10 + ox1;
                if (w14) {
                    piz_wdec14(*q, *p10, &i00, &i10);
                    piz_wdec14(*p01, *p11, &i01, &i11);
                    piz_wdec14(i00, i01, q, p01);
                    piz_wdec14(i10, i11, p10, p11);
                } else {
                    piz_wdec16(*q, *p10, &i00, &i10);
                    piz_wdec16(*p01, *p11, &i01, &i11);
                    piz_wdec16(i00, i01, q, p01);
                    piz_wdec16(i10, i11, p10, p11);
                }
            }
            if (nx & p) {
                uint16_t *q = in + px, *p10 = q + oy1;
                if (w14) piz_wdec14(*q, *p10, &i00, p10);
                else piz_wdec16(*q, *p10, &i00, p10);
                *q = i00;
            }
        }
        if (ny & p) {
            px = py;
            ex = py + ox * (nx - p2);
            for (; px <= ex; px += ox2) {
                uint16_t *q = in + px, *p01 = q + ox1;
                if (w14) piz_wdec14(*q, *p01, &i00, p01);
                else piz_wdec16(*q, *p01, &i00, p01);
                *q = i00;
            }
        }
        p2 = p;
        p >>= 1;
    }
}

/* Per-channel planes (PIZ, B44) back into the line-interleaved layout. */
static void exr_planes_to_lines(const exr_part *part, const exr_block *b, const uint16_t *tmp, uint8_t *out)
{
    size_t *at = (size_t *)malloc((size_t)part->nch * sizeof(size_t));
    size_t pos = 0, op = 0;
    if (!at) {
        memset(out, 0, b->raw_size);
        return;
    }
    for (int i = 0; i < part->nch; ++i) {
        const exr_channel *c = &part->ch[i];
        at[i] = pos;
        pos += (size_t)exr_samples(c->xs, b->x0, b->x1) * (size_t)exr_samples(c->ys, b->y0, b->y1) * (size_t)(c->size / 2);
    }
    for (int32_t y = b->y0; y <= b->y1; ++y) {
        for (int i = 0; i < part->nch; ++i) {
            const exr_channel *c = &part->ch[i];
            size_t n;
            if (exr_floordiv(y, c->ys) * c->ys != y) continue;
            n = (size_t)exr_samples(c->xs, b->x0, b->x1) * (size_t)(c->size / 2);
            for (size_t j = 0; j < n; ++j) {
                uint16_t v = tmp[at[i] + j];
                out[op++] = (uint8_t)v;
                out[op++] = (uint8_t)(v >> 8);
            }
            at[i] += n;
        }
    }
    free(at);
}

static bool exr_unpiz(const exr_part *part, const exr_block *b, const uint8_t *in, size_t in_size, uint8_t *out)
{
    size_t n16 = b->raw_size / 2, pos;
    uint16_t *tmp = NULL, *lut = NULL;
    uint8_t *bitmap = NULL;
    uint32_t min_nz, max_nz, k = 0, length;
    uint16_t max_value;
    bool ok = false;
    if (in_size < 4) return false;
    min_nz = xx_image_rd_u16le(in);
    max_nz = xx_image_rd_u16le(in + 2);
    pos = 4;
    if (max_nz >= 8192) return false;
    bitmap = (uint8_t *)calloc(8192, 1);
    lut = (uint16_t *)calloc(65536, sizeof(uint16_t));
    tmp = (uint16_t *)calloc(n16 ? n16 : 1, sizeof(uint16_t));
    if (!bitmap || !lut || !tmp) goto done;
    if (min_nz <= max_nz) {
        size_t cnt = (size_t)max_nz - min_nz + 1;
        if (!xx_image_in_range(in_size, pos, cnt)) goto done;
        memcpy(bitmap + min_nz, in + pos, cnt);
        pos += cnt;
    }
    for (uint32_t i = 0; i < 65536; ++i)
        if (i == 0 || (bitmap[i >> 3] & (1 << (i & 7)))) lut[k++] = (uint16_t)i;
    max_value = (uint16_t)(k - 1);
    if (!xx_image_in_range(in_size, pos, 4)) goto done;
    length = xx_image_rd_u32le(in + pos);
    pos += 4;
    if (length > in_size - pos) goto done;
    if (!piz_huf_uncompress(in + pos, length, tmp, n16)) goto done;
    pos = 0;
    for (int i = 0; i < part->nch; ++i) {
        const exr_channel *c = &part->ch[i];
        int64_t nx = exr_samples(c->xs, b->x0, b->x1), ny = exr_samples(c->ys, b->y0, b->y1);
        int size = c->size / 2;
        for (int j = 0; j < size; ++j) piz_wav2_decode(tmp + pos + j, nx, size, ny, nx * size, max_value);
        pos += (size_t)(nx * ny * size);
    }
    for (size_t i = 0; i < n16; ++i) tmp[i] = lut[tmp[i]];
    exr_planes_to_lines(part, b, tmp, out);
    ok = true;
done:
    free(bitmap);
    free(lut);
    free(tmp);
    return ok;
}

/* ---- B44 / B44A -------------------------------------------------------------- */

static void b44_unpack14(const uint8_t *b, uint16_t s[16])
{
    uint32_t shift = b[2] >> 2, bias = 0x20U << shift;
    s[0] = (uint16_t)((b[0] << 8) | b[1]);
    s[4] = (uint16_t)(s[0] + ((((uint32_t)(b[2] << 4) | (b[3] >> 4)) & 0x3fU) << shift) - bias);
    s[8] = (uint16_t)(s[4] + ((((uint32_t)(b[3] << 2) | (b[4] >> 6)) & 0x3fU) << shift) - bias);
    s[12] = (uint16_t)(s[8] + ((uint32_t)(b[4] & 0x3fU) << shift) - bias);
    s[1] = (uint16_t)(s[0] + ((uint32_t)(b[5] >> 2) << shift) - bias);
    s[5] = (uint16_t)(s[4] + ((((uint32_t)(b[5] << 4) | (b[6] >> 4)) & 0x3fU) << shift) - bias);
    s[9] = (uint16_t)(s[8] + ((((uint32_t)(b[6] << 2) | (b[7] >> 6)) & 0x3fU) << shift) - bias);
    s[13] = (uint16_t)(s[12] + ((uint32_t)(b[7] & 0x3fU) << shift) - bias);
    s[2] = (uint16_t)(s[1] + ((uint32_t)(b[8] >> 2) << shift) - bias);
    s[6] = (uint16_t)(s[5] + ((((uint32_t)(b[8] << 4) | (b[9] >> 4)) & 0x3fU) << shift) - bias);
    s[10] = (uint16_t)(s[9] + ((((uint32_t)(b[9] << 2) | (b[10] >> 6)) & 0x3fU) << shift) - bias);
    s[14] = (uint16_t)(s[13] + ((uint32_t)(b[10] & 0x3fU) << shift) - bias);
    s[3] = (uint16_t)(s[2] + ((uint32_t)(b[11] >> 2) << shift) - bias);
    s[7] = (uint16_t)(s[6] + ((((uint32_t)(b[11] << 4) | (b[12] >> 4)) & 0x3fU) << shift) - bias);
    s[11] = (uint16_t)(s[10] + ((((uint32_t)(b[12] << 2) | (b[13] >> 6)) & 0x3fU) << shift) - bias);
    s[15] = (uint16_t)(s[14] + ((uint32_t)(b[13] & 0x3fU) << shift) - bias);
    for (int i = 0; i < 16; ++i) {
        if (s[i] & 0x8000) s[i] &= 0x7fff;
        else s[i] = (uint16_t)~s[i];
    }
}

static bool exr_unb44(const exr_part *part, const exr_block *b, const uint8_t *in, size_t in_size, uint8_t *out)
{
    size_t n16 = b->raw_size / 2, pos = 0, ip = 0;
    uint16_t *tmp = (uint16_t *)calloc(n16 ? n16 : 1, sizeof(uint16_t));
    bool ok = false;
    if (!tmp) return false;
    for (int i = 0; i < part->nch; ++i) {
        const exr_channel *c = &part->ch[i];
        size_t nx = (size_t)exr_samples(c->xs, b->x0, b->x1), ny = (size_t)exr_samples(c->ys, b->y0, b->y1);
        uint16_t *plane = tmp + pos;
        if (c->type != EXR_HALF) {
            size_t n = nx * ny * 2;
            if (n * 2 > in_size - ip) goto done;
            for (size_t j = 0; j < n; ++j) plane[j] = xx_image_rd_u16le(in + ip + j * 2);
            ip += n * 2;
            pos += n;
            continue;
        }
        for (size_t y = 0; y < ny; y += 4) {
            for (size_t x = 0; x < nx; x += 4) {
                uint16_t s[16];
                size_t cols = nx - x < 4 ? nx - x : 4, rows = ny - y < 4 ? ny - y : 4;
                if (in_size - ip < 3) goto done;
                if (in[ip + 2] >= (13 << 2)) {
                    uint16_t v = (uint16_t)((in[ip] << 8) | in[ip + 1]);
                    if (v & 0x8000) v &= 0x7fff;
                    else v = (uint16_t)~v;
                    for (int k = 0; k < 16; ++k) s[k] = v;
                    ip += 3;
                } else {
                    if (in_size - ip < 14) goto done;
                    b44_unpack14(in + ip, s);
                    ip += 14;
                }
                if (c->plinear) {
                    /* stored as exp(v / 8): back to linear with 8 * log(v) */
                    for (int k = 0; k < 16; ++k) {
                        float f = exr_half_to_float(s[k]);
                        if (!(f >= 0.0f) || (s[k] & 0x7c00) == 0x7c00) s[k] = 0;
                        else if (f == 0.0f) s[k] = 0xfc00; /* log(0) = -infinity */
                        else s[k] = exr_float_to_half((float)(8.0 * log((double)f)));
                    }
                }
                for (size_t r = 0; r < rows; ++r)
                    for (size_t q = 0; q < cols; ++q) plane[(y + r) * nx + x + q] = s[r * 4 + q];
            }
        }
        pos += nx * ny;
    }
    exr_planes_to_lines(part, b, tmp, out);
    ok = true;
done:
    free(tmp);
    return ok;
}

/* Decodes one chunk payload into `out` (b->raw_size bytes, line-interleaved,
 * little-endian samples). */
static bool exr_decode_block(const exr_part *part, const exr_block *b, const uint8_t *in, size_t in_size, uint8_t *out, uint8_t *scratch)
{
    if (in_size >= b->raw_size) {
        /* stored: the writer keeps the raw bytes when compression does not help */
        memcpy(out, in, b->raw_size);
        return true;
    }
    switch (part->compression) {
    case EXR_C_NONE: return false;
    case EXR_C_RLE:
        if (!exr_unrle(in, in_size, scratch, b->raw_size)) return false;
        exr_unpredict(scratch, out, b->raw_size);
        return true;
    case EXR_C_ZIPS:
    case EXR_C_ZIP: {
        uint8_t *tmp = NULL;
        size_t got = 0;
        if (xx_image_zlib_inflate(in, in_size, b->raw_size, b->raw_size, &tmp, &got) != XX_IMAGE_OK) return false;
        if (got != b->raw_size) {
            free(tmp);
            return false;
        }
        exr_unpredict(tmp, out, b->raw_size);
        free(tmp);
        return true;
    }
    case EXR_C_PIZ: return exr_unpiz(part, b, in, in_size, out);
    case EXR_C_PXR24: return exr_unpxr24(part, b, in, in_size, out);
    case EXR_C_B44:
    case EXR_C_B44A: return exr_unb44(part, b, in, in_size, out);
    default: return false;
    }
}

/* Copies the used channels of a decoded block into their float planes. */
static void exr_store_block(exr_part *part, const exr_block *b, const uint8_t *raw)
{
    size_t rp = 0;
    for (int32_t y = b->y0; y <= b->y1; ++y) {
        for (int i = 0; i < part->nch; ++i) {
            exr_channel *c = &part->ch[i];
            size_t n;
            if (exr_floordiv(y, c->ys) * c->ys != y) continue;
            n = (size_t)exr_samples(c->xs, b->x0, b->x1);
            if (c->plane && n) {
                /* plane coordinates: sample index relative to the data window */
                int64_t py = exr_floordiv(y, c->ys) - exr_floordiv((int64_t)part->min_y + c->ys - 1, c->ys);
                int64_t px = exr_floordiv((int64_t)b->x0 + c->xs - 1, c->xs) - exr_floordiv((int64_t)part->min_x + c->xs - 1, c->xs);
                if (py >= 0 && py < (int64_t)c->ph && px >= 0 && (uint64_t)px + n <= c->pw) {
                    float *dst = c->plane + (size_t)py * c->pw + (size_t)px;
                    const uint8_t *s = raw + rp;
                    if (c->type == EXR_HALF)
                        for (size_t j = 0; j < n; ++j) dst[j] = exr_half_to_float(xx_image_rd_u16le(s + j * 2));
                    else if (c->type == EXR_FLOAT) memcpy(dst, s, n * 4);
                    else
                        for (size_t j = 0; j < n; ++j) dst[j] = (float)xx_image_rd_u32le(s + j * 4);
                }
            }
            rp += n * (size_t)c->size;
        }
    }
}

static int exr_lines_per_block(int compression)
{
    switch (compression) {
    case EXR_C_ZIP:
    case EXR_C_PXR24: return 16;
    case EXR_C_PIZ:
    case EXR_C_B44:
    case EXR_C_B44A:
    case EXR_C_DWAA: return 32;
    case EXR_C_DWAB: return 256;
    default: return 1;
    }
}

static const char *exr_compression_name(int c)
{
    static const char *const names[] = {"none", "RLE", "ZIPS", "ZIP", "PIZ", "PXR24", "B44", "B44A", "DWAA", "DWAB"};
    return (c >= 0 && c <= 9) ? names[c] : "unknown";
}

static inline uint8_t exr_tone(float v)
{
    double m;
    if (!(v > 0.0f)) return 0; /* also NaN */
    if (v >= 1.0f) return 255;
    m = pow((double)v, 1.0 / 2.2);
    return (uint8_t)(m * 255.0 + 0.5);
}

static inline float exr_plane_at(const exr_channel *c, uint32_t x, uint32_t y, int32_t min_x, int32_t min_y)
{
    /* nearest sample at or before (x, y) for subsampled channels */
    int64_t ax = (int64_t)min_x + x, ay = (int64_t)min_y + y;
    int64_t sx = exr_floordiv(ax, c->xs) - exr_floordiv((int64_t)min_x + c->xs - 1, c->xs);
    int64_t sy = exr_floordiv(ay, c->ys) - exr_floordiv((int64_t)min_y + c->ys - 1, c->ys);
    if (sx < 0) sx = 0;
    if (sy < 0) sy = 0;
    if (sx >= (int64_t)c->pw) sx = (int64_t)c->pw - 1;
    if (sy >= (int64_t)c->ph) sy = (int64_t)c->ph - 1;
    return c->plane[(size_t)sy * c->pw + (size_t)sx];
}

/* ---- luminance / chroma images (Y, RY, BY with 2 x 2 subsampled chroma) -----------
 * Reconstruction as the OpenEXR library's RGBA interface does it: chroma is
 * interpolated horizontally, then vertically, with a 27-tap filter (only the
 * 14 taps that fall on chroma samples are non-zero), converted to RGB with the
 * luminance weights of the file's primaries, and saturation is limited where
 * it exceeds that of the neighbours (which hides ringing of the filter). */

static const float exr_yca_taps[14] = {0.002128f, -0.007540f, 0.019597f, -0.043159f, 0.087929f, -0.186077f, 0.627123f,
                                       0.627123f, -0.186077f, 0.087929f, -0.043159f, 0.019597f, -0.007540f, 0.002128f};

typedef struct exr_yca {
    const exr_channel *y;
    float *hr[2]; /* RY and BY, full width, one row per chroma row */
    uint32_t w, h, ch; /* ch: chroma rows */
    float yw[3];
} exr_yca;

static inline float exr_saturation(const float *rgb)
{
    float mx = rgb[0] > rgb[1] ? rgb[0] : rgb[1], mn = rgb[0] < rgb[1] ? rgb[0] : rgb[1];
    if (rgb[2] > mx) mx = rgb[2];
    if (rgb[2] < mn) mn = rgb[2];
    return mx > 0.0f ? 1.0f - mn / mx : 0.0f;
}

/* RGB of the (possibly virtual: -1 or h) row v into out[w * 3]. */
static void exr_yca_row(const exr_yca *t, int64_t v, float *out)
{
    int64_t cy = v < 0 ? 0 : v >= (int64_t)t->h ? (t->h >= 2 ? (int64_t)t->h - 2 : 0) : v;
    const float *yrow = t->y->plane + (size_t)cy * t->w;
    const float *rows[2][14];
    bool odd = (v & 1) != 0;
    for (int k = 0; k < (odd ? 14 : 1); ++k) {
        int64_t e = odd ? v - 13 + 2 * k : cy;
        int64_t ci;
        if (e < 0) e = 0;
        ci = e / 2;
        if (ci >= (int64_t)t->ch) ci = (int64_t)t->ch - 1;
        rows[0][k] = t->hr[0] + (size_t)ci * t->w;
        rows[1][k] = t->hr[1] + (size_t)ci * t->w;
    }
    for (uint32_t x = 0; x < t->w; ++x) {
        float Y = yrow[x], ry, by;
        if (odd) {
            ry = by = 0.0f;
            for (int k = 0; k < 14; ++k) {
                ry += rows[0][k][x] * exr_yca_taps[k];
                by += rows[1][k][x] * exr_yca_taps[k];
            }
        } else {
            ry = rows[0][0][x];
            by = rows[1][0][x];
        }
        if (ry == 0.0f && by == 0.0f) out[x * 3] = out[x * 3 + 1] = out[x * 3 + 2] = Y;
        else {
            float r = (ry + 1.0f) * Y, b = (by + 1.0f) * Y;
            out[x * 3] = r;
            out[x * 3 + 1] = (Y - r * t->yw[0] - b * t->yw[2]) / t->yw[1];
            out[x * 3 + 2] = b;
        }
    }
}

/* Fills rgb[w * h * 3]; false when out of memory. */
static bool exr_yca_to_rgb(const exr_channel *y, const exr_channel *ry, const exr_channel *by, const float *yw, uint32_t w, uint32_t h, float *rgb)
{
    exr_yca t;
    float *win[3], *buf;
    bool ok = false;
    memset(&t, 0, sizeof(t));
    t.y = y;
    t.w = w;
    t.h = h;
    t.ch = ry->ph < by->ph ? ry->ph : by->ph;
    memcpy(t.yw, yw, sizeof(t.yw));
    t.hr[0] = (float *)malloc((size_t)w * t.ch * sizeof(float));
    t.hr[1] = (float *)malloc((size_t)w * t.ch * sizeof(float));
    buf = (float *)malloc((size_t)w * 9 * sizeof(float));
    if (!t.hr[0] || !t.hr[1] || !buf) goto done;
    for (int c = 0; c < 2; ++c) {
        const exr_channel *src = c ? by : ry;
        int64_t last = w >= 2 ? ((int64_t)w - 2) / 2 : 0; /* the sample the right edge is padded with */
        if (last >= (int64_t)src->pw) last = (int64_t)src->pw - 1;
        for (uint32_t r = 0; r < t.ch; ++r) {
            const float *in = src->plane + (size_t)r * src->pw;
            float *o = t.hr[c] + (size_t)r * w;
            for (uint32_t x = 0; x < w; ++x) {
                if (!(x & 1)) o[x] = in[(x / 2) < src->pw ? x / 2 : src->pw - 1];
                else {
                    float sum = 0.0f;
                    for (int k = 0; k < 14; ++k) {
                        int64_t j = (int64_t)x - 13 + 2 * k; /* an even column */
                        int64_t si = j < 0 ? 0 : j >= (int64_t)w ? last : j / 2;
                        if (si >= (int64_t)src->pw) si = (int64_t)src->pw - 1;
                        sum += in[si] * exr_yca_taps[k];
                    }
                    o[x] = sum;
                }
            }
        }
    }
    win[0] = buf;
    win[1] = buf + (size_t)w * 3;
    win[2] = buf + (size_t)w * 6;
    exr_yca_row(&t, -1, win[0]);
    exr_yca_row(&t, 0, win[1]);
    for (uint32_t yy = 0; yy < h; ++yy) {
        float *o = rgb + (size_t)yy * w * 3, *tmp;
        exr_yca_row(&t, (int64_t)yy + 1, win[2]);
        for (uint32_t x = 0; x < w; ++x) {
            uint32_t xl = x ? x - 1 : 0, xr = x + 1 < w ? x + 1 : x;
            const float *in = win[1] + (size_t)x * 3;
            float mean = 0.25f * (exr_saturation(win[0] + (size_t)xl * 3) + exr_saturation(win[0] + (size_t)xr * 3) + exr_saturation(win[2] + (size_t)xl * 3) +
                                  exr_saturation(win[2] + (size_t)xr * 3));
            float sat = exr_saturation(in);
            if (mean > 1.0f) mean = 1.0f;
            o[x * 3] = in[0];
            o[x * 3 + 1] = in[1];
            o[x * 3 + 2] = in[2];
            if (sat > mean) {
                float smax = 1.0f - (1.0f - mean) * 0.25f;
                if (smax > 1.0f) smax = 1.0f;
                if (sat > smax) {
                    float f = smax / sat, mx = in[0] > in[1] ? in[0] : in[1], yin, yout;
                    if (in[2] > mx) mx = in[2];
                    for (int c = 0; c < 3; ++c) {
                        float d = mx - (mx - in[c]) * f;
                        o[x * 3 + c] = d > 0.0f ? d : 0.0f;
                    }
                    yin = in[0] * t.yw[0] + in[1] * t.yw[1] + in[2] * t.yw[2];
                    yout = o[x * 3] * t.yw[0] + o[x * 3 + 1] * t.yw[1] + o[x * 3 + 2] * t.yw[2];
                    if (yout > 0.0f)
                        for (int c = 0; c < 3; ++c) o[x * 3 + c] *= yin / yout;
                }
            }
        }
        tmp = win[0];
        win[0] = win[1];
        win[1] = win[2];
        win[2] = tmp;
    }
    ok = true;
done:
    free(t.hr[0]);
    free(t.hr[1]);
    free(buf);
    return ok;
}

/* Decodes one flat part whose offset table starts at table_pos into a frame. */
static xx_image_status exr_load_part(const uint8_t *d, size_t n, exr_part *part, size_t table_pos, bool multipart, const xx_image_load_options *o, xx_image *img)
{
    uint32_t w, h;
    uint64_t nchunks;
    exr_channel *role[7] = {0};
    xx_image_frame *f;
    xx_image_status st;
    uint8_t *raw = NULL, *scratch = NULL;
    float *yca = NULL;
    size_t raw_cap = 0;
    int lpb = exr_lines_per_block(part->compression);
    uint32_t tiles_x = 0, tiles_y = 0;
    size_t head = (multipart ? 4 : 0) + (part->tiled ? 20 : 8);
    uint32_t good = 0;

    if (part->compression > EXR_C_B44A) return XX_IMAGE_ERR_UNSUPPORTED;
    {
        int64_t ww = (int64_t)part->max_x - part->min_x + 1, hh = (int64_t)part->max_y - part->min_y + 1;
        if (ww > 0x7fffffff || hh > 0x7fffffff) return XX_IMAGE_ERR_LIMIT;
        w = (uint32_t)ww;
        h = (uint32_t)hh;
    }
    st = xx_image_check_dimensions(w, h, o);
    if (st != XX_IMAGE_OK) return st;
    if (part->tiled) {
        if (part->level_mode > 2) return XX_IMAGE_ERR_CORRUPT;
        tiles_x = (w + part->tile_w - 1) / part->tile_w;
        tiles_y = (h + part->tile_h - 1) / part->tile_h;
        nchunks = (uint64_t)tiles_x * tiles_y;
        for (int i = 0; i < part->nch; ++i)
            if (part->ch[i].xs != 1 || part->ch[i].ys != 1) return XX_IMAGE_ERR_CORRUPT;
    } else nchunks = ((uint64_t)h + (uint32_t)lpb - 1) / (uint32_t)lpb;
    if (nchunks > (n - (table_pos < n ? table_pos : n)) / 8) return XX_IMAGE_ERR_CORRUPT;

    exr_pick_channels(part);
    for (int i = 0; i < part->nch; ++i) {
        exr_channel *c = &part->ch[i];
        if (c->role < 0) continue;
        role[c->role] = c;
        c->pw = (uint32_t)exr_samples(c->xs, part->min_x, part->max_x);
        c->ph = (uint32_t)exr_samples(c->ys, part->min_y, part->max_y);
        if (c->pw == 0 || c->ph == 0) {
            role[c->role] = NULL;
            continue;
        }
        c->plane = (float *)calloc((size_t)c->pw * c->ph, sizeof(float));
        if (!c->plane) return XX_IMAGE_ERR_MEMORY;
    }

    for (uint64_t k = 0; k < nchunks; ++k) {
        uint64_t off = exr_u64(d + table_pos + (size_t)k * 8);
        exr_block b;
        const uint8_t *cp;
        uint32_t size;
        if (off > n || n - off < head) continue;
        cp = d + off;
        if (multipart) cp += 4; /* part number: the offset table is per part */
        if (part->tiled) {
            int32_t tx = exr_i32(cp), ty = exr_i32(cp + 4), lx = exr_i32(cp + 8), ly = exr_i32(cp + 12);
            if (lx != 0 || ly != 0 || tx < 0 || ty < 0 || (uint32_t)tx >= tiles_x || (uint32_t)ty >= tiles_y) continue;
            b.x0 = (int32_t)(part->min_x + (int64_t)tx * part->tile_w);
            b.y0 = (int32_t)(part->min_y + (int64_t)ty * part->tile_h);
            b.x1 = (int32_t)((int64_t)b.x0 + part->tile_w - 1 > part->max_x ? part->max_x : (int64_t)b.x0 + part->tile_w - 1);
            b.y1 = (int32_t)((int64_t)b.y0 + part->tile_h - 1 > part->max_y ? part->max_y : (int64_t)b.y0 + part->tile_h - 1);
            size = xx_image_rd_u32le(cp + 16);
            cp += 20;
        } else {
            int32_t y = exr_i32(cp);
            if (y < part->min_y || y > part->max_y || ((int64_t)y - part->min_y) % lpb != 0) continue;
            b.x0 = part->min_x;
            b.x1 = part->max_x;
            b.y0 = y;
            b.y1 = (int32_t)((int64_t)y + lpb - 1 > part->max_y ? part->max_y : (int64_t)y + lpb - 1);
            size = xx_image_rd_u32le(cp + 4);
            cp += 8;
        }
        if (size > (size_t)(d + n - cp)) size = (uint32_t)(d + n - cp); /* truncated file: try what is there */
        if (!exr_block_size(part, &b)) {
            st = XX_IMAGE_ERR_LIMIT;
            goto done;
        }
        if (b.raw_size == 0) continue;
        if (b.raw_size > raw_cap) {
            free(raw);
            free(scratch);
            raw = (uint8_t *)malloc(b.raw_size);
            scratch = (uint8_t *)malloc(b.raw_size);
            raw_cap = b.raw_size;
            if (!raw || !scratch) {
                st = XX_IMAGE_ERR_MEMORY;
                goto done;
            }
        }
        if (!exr_decode_block(part, &b, cp, size, raw, scratch)) continue; /* damaged block: left black */
        exr_store_block(part, &b, raw);
        ++good;
    }
    if (good == 0) {
        st = XX_IMAGE_ERR_CORRUPT;
        goto done;
    }

    f = xx_image_add_frame(img, w, h);
    if (!f) {
        st = XX_IMAGE_ERR_MEMORY;
        goto done;
    }
    if (!(role[0] || role[1] || role[2]) && role[4] && role[5] && role[6] && role[4]->xs == 1 && role[4]->ys == 1 && role[4]->pw == w && role[4]->ph == h &&
        role[5]->xs == 2 && role[5]->ys == 2 && role[6]->xs == 2 && role[6]->ys == 2 && !(part->min_x & 1) && !(part->min_y & 1) && role[5]->pw && role[5]->ph &&
        role[6]->pw && role[6]->ph) {
        /* the standard luminance / chroma layout; other samplings take the nearest chroma sample below */
        yca = (float *)malloc((size_t)w * h * 3 * sizeof(float));
        if (yca && !exr_yca_to_rgb(role[4], role[5], role[6], part->yw, w, h, yca)) {
            free(yca);
            yca = NULL;
        }
    }
    for (uint32_t y = 0; y < h; ++y) {
        uint8_t *dst = f->rgba + (size_t)y * w * 4;
        for (uint32_t x = 0; x < w; ++x, dst += 4) {
            float r, g, bl, a = 1.0f;
            if (role[3]) a = exr_plane_at(role[3], x, y, part->min_x, part->min_y);
            if (yca) {
                r = yca[((size_t)y * w + x) * 3];
                g = yca[((size_t)y * w + x) * 3 + 1];
                bl = yca[((size_t)y * w + x) * 3 + 2];
            } else if (role[0] || role[1] || role[2]) {
                r = role[0] ? exr_plane_at(role[0], x, y, part->min_x, part->min_y) : 0.0f;
                g = role[1] ? exr_plane_at(role[1], x, y, part->min_x, part->min_y) : 0.0f;
                bl = role[2] ? exr_plane_at(role[2], x, y, part->min_x, part->min_y) : 0.0f;
            } else if (role[4]) {
                float yy = exr_plane_at(role[4], x, y, part->min_x, part->min_y);
                if (role[5] && role[6]) {
                    /* luminance / chroma with an unusual sampling: nearest chroma sample */
                    float ry = exr_plane_at(role[5], x, y, part->min_x, part->min_y), by = exr_plane_at(role[6], x, y, part->min_x, part->min_y);
                    r = (ry + 1.0f) * yy;
                    bl = (by + 1.0f) * yy;
                    g = (yy - r * part->yw[0] - bl * part->yw[2]) / part->yw[1];
                } else r = g = bl = yy;
            } else r = g = bl = 0.0f;
            if (!(a >= 0.0f)) a = 0.0f;
            if (a > 1.0f) a = 1.0f;
            if (role[3] && a > 0.0f && a < 1.0f) {
                r /= a;
                g /= a;
                bl /= a;
            }
            dst[0] = exr_tone(r);
            dst[1] = exr_tone(g);
            dst[2] = exr_tone(bl);
            dst[3] = (uint8_t)(a * 255.0f + 0.5f);
        }
    }
    st = XX_IMAGE_OK;
done:
    free(yca);
    free(raw);
    free(scratch);
    return st;
}

static xx_image_status exr_load(const uint8_t *d, size_t n, const xx_image_load_options *o, xx_image *img)
{
    uint32_t version;
    bool multipart, long_names, single_tiled, non_image;
    exr_part *parts = NULL;
    int nparts = 0;
    size_t pos = 8, table_pos;
    xx_image_status st = XX_IMAGE_OK, first_err = XX_IMAGE_ERR_UNSUPPORTED; /* only deep parts: not supported */
    bool tried = false;
    int shown = -1;

    if (!exr_probe(d, n)) return XX_IMAGE_ERR_FORMAT;
    version = xx_image_rd_u32le(d + 4);
    if ((version & 0xff) != 2) return XX_IMAGE_ERR_UNSUPPORTED;
    single_tiled = (version & 0x200) != 0;
    long_names = (version & 0x400) != 0;
    non_image = (version & 0x800) != 0;
    multipart = (version & 0x1000) != 0;

    parts = (exr_part *)calloc(EXR_MAX_PARTS, sizeof(exr_part));
    if (!parts) return XX_IMAGE_ERR_MEMORY;
    for (;;) {
        bool empty;
        if (nparts >= EXR_MAX_PARTS) {
            st = XX_IMAGE_ERR_UNSUPPORTED;
            goto done;
        }
        st = exr_parse_header(d, n, &pos, long_names, &parts[nparts], &empty, img, nparts == 0 && !o->skip_metadata);
        if (st != XX_IMAGE_OK) {
            exr_part_free(&parts[nparts]);
            goto done;
        }
        if (empty) {
            exr_part_free(&parts[nparts]);
            break;
        }
        if (!multipart) {
            if (single_tiled) parts[nparts].tiled = true;
            if (non_image) parts[nparts].deep = true;
        }
        ++nparts;
        if (!multipart) break;
    }
    if (nparts == 0) {
        st = XX_IMAGE_ERR_CORRUPT;
        goto done;
    }

    table_pos = pos;
    for (int i = 0; i < nparts; ++i) {
        exr_part *p = &parts[i];
        uint64_t chunks;
        if (multipart) {
            if (!p->have_chunk_count) break; /* cannot find the later offset tables */
            chunks = p->chunk_count;
        } else chunks = 0;
        if (!p->deep && (shown < 0 || !o->first_frame_only)) {
            xx_image_status ps = exr_load_part(d, n, p, table_pos, multipart, o, img);
            if (ps == XX_IMAGE_OK) {
                if (shown < 0) shown = i;
            } else if (!tried) first_err = ps;
            tried = true;
        }
        exr_part_free(p);
        if (chunks > (n - table_pos) / 8) break;
        table_pos += (size_t)chunks * 8;
    }
    if (shown < 0) {
        st = first_err;
        goto done;
    }
    {
        const exr_part *p = &parts[shown];
        img->info.color_model = XX_IMAGE_COLOR_HDR;
        img->info.is_compressed = p->compression != EXR_C_NONE;
        img->info.is_lossy = p->compression == EXR_C_PXR24 || p->compression == EXR_C_B44 || p->compression == EXR_C_B44A;
        img->info.layer_count = (uint32_t)nparts;
        XX_IMAGE_SET_STR(img->info.compression, exr_compression_name(p->compression));
        XX_IMAGE_SET_STR(img->info.color_space, "linear");
        XX_IMAGE_SET_STR(img->info.pixel_format, p->tiled ? "tiled" : "scanline");
        if (!o->skip_metadata) {
            xx_image_add_prop_text(img, "EXR", "compression", exr_compression_name(p->compression));
            xx_image_add_prop_bool(img, "EXR", "tiled", p->tiled);
            xx_image_add_prop_uint(img, "EXR", "parts", (uint64_t)nparts);
            xx_image_add_prop_int(img, "EXR", "dataWindow.minX", p->min_x);
            xx_image_add_prop_int(img, "EXR", "dataWindow.minY", p->min_y);
            xx_image_add_prop_int(img, "EXR", "dataWindow.maxX", p->max_x);
            xx_image_add_prop_int(img, "EXR", "dataWindow.maxY", p->max_y);
            xx_image_add_prop_int(img, "EXR", "displayWindow.minX", p->disp[0]);
            xx_image_add_prop_int(img, "EXR", "displayWindow.minY", p->disp[1]);
            xx_image_add_prop_int(img, "EXR", "displayWindow.maxX", p->disp[2]);
            xx_image_add_prop_int(img, "EXR", "displayWindow.maxY", p->disp[3]);
        }
    }
    st = XX_IMAGE_OK;
done:
    for (int i = 0; i < nparts; ++i) exr_part_free(&parts[i]);
    free(parts);
    return st;
}

const xx_image_codec xx_image_codec_exr = {"exr", "OpenEXR", "exr", "image/x-exr", XX_IMAGE_CODEC_LOAD | XX_IMAGE_CODEC_MULTIFRAME | XX_IMAGE_CODEC_INFO,
                                           594 /* XX_FILE_TYPE_OPENEXR */, exr_probe, exr_load, NULL};
