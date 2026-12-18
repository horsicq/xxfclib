/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * ImageMagick MIFF codec, load only.
 *
 * Text header of key=value pairs ("id=ImageMagick" first; values may be
 * quoted with {}, '' or ""; a top-level {...} is a comment) ended by ':' and
 * Ctrl-Z, then the raw profiles named by profile:<name>=<length> keys, then
 * for PseudoClass the colormap (colors x 3 samples of depth/8 bytes), then the
 * pixels.  Several images may follow each other: each is a frame.
 *  - class DirectClass: colorspace sRGB/RGB (R,G,B), Gray (one sample) or CMYK
 *    (C,M,Y,K, shown as R = (1-C)(1-K) ...), plus alpha when alpha-trait=Blend
 *    (ImageMagick 7) or matte=True (ImageMagick 6).
 *  - class PseudoClass: depth/8-byte indices into the colormap (+ alpha).
 *  - depth 8, 16 or 32 (integer samples; the high byte is kept), endian=MSB
 *    (default) or LSB.  Floating-point quanta are not supported.
 *  - compression None, RLE (each pixel packet followed by a repeat count - 1
 *    byte), Zip and BZip (one zlib / bzip2 stream, written by ImageMagick as
 *    chunks with a 32-bit big-endian length before each when the header has
 *    version=; without it, one plain stream).  LZMA and others: unsupported.
 */

#include "xxfclib/formats/image/xx_image_codec.h"
#include "xxfclib/algo/bzip2/xx_bzip2.h"

#include <stdlib.h>
#include <string.h>

#define MIFF_CLASS_DIRECT 0
#define MIFF_CLASS_PSEUDO 1
#define MIFF_CS_RGB 0
#define MIFF_CS_GRAY 1
#define MIFF_CS_CMYK 2
#define MIFF_COMP_NONE 0
#define MIFF_COMP_RLE 1
#define MIFF_COMP_ZIP 2
#define MIFF_COMP_BZIP 3
#define MIFF_COMP_OTHER 4

typedef struct miff_header {
    uint32_t columns, rows, depth, colors;
    int klass, colorspace, compression;
    bool alpha, lsb, has_version, floating;
    uint64_t profiles; /* bytes of profiles after the header */
    char compression_name[32];
} miff_header;

static int miff_lower(int c)
{
    return (c >= 'A' && c <= 'Z') ? c + 32 : c;
}

static bool miff_eq(const uint8_t *a, size_t an, const char *b)
{
    size_t bn = strlen(b);
    if (an != bn) return false;
    for (size_t i = 0; i < an; ++i)
        if (miff_lower(a[i]) != miff_lower((unsigned char)b[i])) return false;
    return true;
}

static bool miff_prefix(const uint8_t *a, size_t an, const char *b)
{
    size_t bn = strlen(b);
    if (an < bn) return false;
    for (size_t i = 0; i < bn; ++i)
        if (miff_lower(a[i]) != miff_lower((unsigned char)b[i])) return false;
    return true;
}

static uint64_t miff_uint(const uint8_t *v, size_t vn)
{
    uint64_t x = 0;
    for (size_t i = 0; i < vn && v[i] >= '0' && v[i] <= '9'; ++i)
        if (x < 0xFFFFFFFFFFULL) x = x * 10 + (uint64_t)(v[i] - '0');
    return x;
}

static bool miff_space(uint8_t c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f' || c == '\v';
}

static bool miff_starts(const uint8_t *d, size_t n, size_t at)
{
    static const char id[] = "id=imagemagick";
    if (!xx_image_in_range(n, at, sizeof(id) - 1)) return false;
    return miff_prefix(d + at, sizeof(id) - 1, id);
}

static int miff_probe(const uint8_t *d, size_t n)
{
    return miff_starts(d, n, 0) ? 100 : 0;
}

/* Parses the header at @p at; returns the offset after it (0 on error). */
static size_t miff_parse(const uint8_t *d, size_t n, size_t at, miff_header *h)
{
    size_t i = at;
    memset(h, 0, sizeof(*h));
    h->depth = 8;
    while (i < n) {
        size_t ks, kn, vs, vn;
        uint8_t c = d[i];
        if (miff_space(c)) {
            ++i;
            continue;
        }
        if (c == ':') {
            ++i;
            /* ImageMagick writes ":\032"; tolerate missing or spaced Ctrl-Z */
            while (i < n && (d[i] == '\r' || d[i] == '\n')) ++i;
            if (i < n && d[i] == 0x1A) ++i;
            return i;
        }
        if (c == '{') { /* comment */
            while (i < n && d[i] != '}') ++i;
            ++i;
            continue;
        }
        ks = i;
        while (i < n && d[i] != '=' && !miff_space(d[i])) ++i; /* keys may hold ':' (profile:icc) */
        kn = i - ks;
        if (i >= n || d[i] != '=') {
            if (kn == 0) return 0;
            continue; /* a bare word: ignore */
        }
        ++i;
        if (i < n && (d[i] == '{' || d[i] == '\'' || d[i] == '"')) {
            uint8_t close = d[i] == '{' ? '}' : d[i];
            vs = ++i;
            while (i < n && d[i] != close) ++i;
            vn = i - vs;
            if (i < n) ++i;
        } else {
            vs = i;
            while (i < n && !miff_space(d[i])) ++i;
            vn = i - vs;
        }
        {
            const uint8_t *k = d + ks, *v = d + vs;
            if (miff_eq(k, kn, "columns")) h->columns = (uint32_t)(miff_uint(v, vn) > 0xFFFFFFFFU ? 0 : miff_uint(v, vn));
            else if (miff_eq(k, kn, "rows")) h->rows = (uint32_t)(miff_uint(v, vn) > 0xFFFFFFFFU ? 0 : miff_uint(v, vn));
            else if (miff_eq(k, kn, "depth")) h->depth = (uint32_t)miff_uint(v, vn);
            else if (miff_eq(k, kn, "colors")) h->colors = (uint32_t)(miff_uint(v, vn) > 65536 ? 65537 : miff_uint(v, vn));
            else if (miff_eq(k, kn, "class")) h->klass = miff_eq(v, vn, "PseudoClass") ? MIFF_CLASS_PSEUDO : MIFF_CLASS_DIRECT;
            else if (miff_eq(k, kn, "colorspace")) h->colorspace = miff_prefix(v, vn, "gray") ? MIFF_CS_GRAY : miff_eq(v, vn, "CMYK") ? MIFF_CS_CMYK : MIFF_CS_RGB;
            else if (miff_eq(k, kn, "alpha-trait")) h->alpha = !miff_eq(v, vn, "Undefined");
            else if (miff_eq(k, kn, "matte")) h->alpha = miff_eq(v, vn, "True");
            else if (miff_eq(k, kn, "endian")) h->lsb = miff_eq(v, vn, "LSB");
            else if (miff_eq(k, kn, "version")) h->has_version = true;
            else if (miff_eq(k, kn, "quantum:format")) h->floating = miff_prefix(v, vn, "floating");
            else if (miff_prefix(k, kn, "profile:") || miff_prefix(k, kn, "profile-")) h->profiles += miff_uint(v, vn);
            else if (miff_eq(k, kn, "compression")) {
                size_t cn = vn < sizeof(h->compression_name) - 1 ? vn : sizeof(h->compression_name) - 1;
                memcpy(h->compression_name, v, cn);
                h->compression_name[cn] = 0;
                if (miff_eq(v, vn, "None") || miff_eq(v, vn, "Undefined")) h->compression = MIFF_COMP_NONE;
                else if (miff_eq(v, vn, "RLE") || miff_eq(v, vn, "RunlengthEncoded")) h->compression = MIFF_COMP_RLE;
                else if (miff_eq(v, vn, "Zip")) h->compression = MIFF_COMP_ZIP;
                else if (miff_eq(v, vn, "BZip")) h->compression = MIFF_COMP_BZIP;
                else h->compression = MIFF_COMP_OTHER;
            }
        }
    }
    return 0;
}

static uint8_t miff_sample(const uint8_t *p, uint32_t bytes, bool lsb)
{
    return lsb ? p[bytes - 1] : p[0]; /* the most significant byte */
}

static uint32_t miff_index(const uint8_t *p, uint32_t bytes, bool lsb)
{
    uint32_t v = 0;
    for (uint32_t k = 0; k < bytes; ++k) v = (v << 8) | p[lsb ? bytes - 1 - k : k];
    return v;
}

/* Gathers a compressed stream starting at @p at into a new buffer: either the
 * rest of the file, or the length-prefixed chunks.  *end receives the offset
 * after the consumed input. */
static uint8_t *miff_gather(const uint8_t *d, size_t n, size_t at, bool chunks, size_t *out_n, size_t *end)
{
    uint8_t *buf;
    size_t len = 0, p = at;
    if (!chunks) {
        buf = (uint8_t *)malloc(n - at ? n - at : 1);
        if (!buf) return NULL;
        memcpy(buf, d + at, n - at);
        *out_n = n - at;
        *end = n;
        return buf;
    }
    buf = (uint8_t *)malloc(n - at ? n - at : 1);
    if (!buf) return NULL;
    while (p + 4 <= n) {
        uint32_t l = xx_image_rd_u32be(d + p);
        if (l == 0 || l > n - p - 4) break;
        memcpy(buf + len, d + p + 4, l);
        len += l;
        p += 4 + (size_t)l;
    }
    *out_n = len;
    *end = p;
    return buf;
}

static xx_image_status miff_image(const uint8_t *d, size_t n, size_t *pos, const xx_image_load_options *o, xx_image *img, uint64_t *used, miff_header *hout)
{
    miff_header h;
    size_t at = miff_parse(d, n, *pos, &h), packet, raw_size, need, pend;
    uint32_t bytes, samples;
    uint32_t *bigpal = NULL;
    uint8_t *raw = NULL;
    const uint8_t *px;
    xx_image_frame *f;
    xx_image_status st = XX_IMAGE_OK;

    if (!at) return XX_IMAGE_ERR_CORRUPT;
    *hout = h;
    if (h.depth != 8 && h.depth != 16 && h.depth != 32) return XX_IMAGE_ERR_UNSUPPORTED;
    if (h.floating) return XX_IMAGE_ERR_UNSUPPORTED;
    if (h.compression == MIFF_COMP_OTHER) return XX_IMAGE_ERR_UNSUPPORTED;
    st = xx_image_check_dimensions(h.columns, h.rows, o);
    if (st != XX_IMAGE_OK) return st;
    if (*used + (uint64_t)h.columns * h.rows > xx_image_codec_max_pixels(o)) return XX_IMAGE_ERR_LIMIT;
    bytes = h.depth / 8;
    if (h.profiles > n - at) return XX_IMAGE_ERR_CORRUPT;
    at += (size_t)h.profiles;

    if (h.klass == MIFF_CLASS_PSEUDO) {
        if (h.colors == 0 || h.colors > 65536 || (h.depth == 8 && h.colors > 256)) return XX_IMAGE_ERR_CORRUPT;
        if (!xx_image_in_range(n, at, (size_t)h.colors * 3 * bytes)) return XX_IMAGE_ERR_CORRUPT;
        bigpal = (uint32_t *)malloc(sizeof(uint32_t) * (h.colors > 256 ? h.colors : 256));
        if (!bigpal) return XX_IMAGE_ERR_MEMORY;
        for (uint32_t k = 0; k < h.colors; ++k) {
            const uint8_t *e = d + at + (size_t)k * 3 * bytes;
            bigpal[k] = ((uint32_t)miff_sample(e, bytes, h.lsb) << 24) | ((uint32_t)miff_sample(e + bytes, bytes, h.lsb) << 16) |
                        ((uint32_t)miff_sample(e + 2 * bytes, bytes, h.lsb) << 8) | 0xFF;
        }
        at += (size_t)h.colors * 3 * bytes;
        samples = 1;
        if (img->palette_count == 0) {
            uint32_t c = h.colors > 256 ? 256 : h.colors;
            memcpy(img->palette, bigpal, c * sizeof(uint32_t));
            img->palette_count = c;
        }
    } else {
        samples = h.colorspace == MIFF_CS_GRAY ? 1 : h.colorspace == MIFF_CS_CMYK ? 4 : 3;
    }
    if (h.alpha) ++samples;
    packet = (size_t)samples * bytes;
    raw_size = packet * h.columns * h.rows;
    need = raw_size;

    if (h.compression == MIFF_COMP_NONE) {
        if (!xx_image_in_range(n, at, raw_size)) {
            free(bigpal);
            return XX_IMAGE_ERR_CORRUPT;
        }
        px = d + at;
        pend = at + raw_size;
    } else if (h.compression == MIFF_COMP_RLE) {
        size_t in = at, out = 0;
        raw = (uint8_t *)malloc(raw_size);
        if (!raw) {
            free(bigpal);
            return XX_IMAGE_ERR_MEMORY;
        }
        while (out < raw_size) {
            uint32_t cnt;
            if (!xx_image_in_range(n, in, packet + 1)) {
                st = XX_IMAGE_ERR_CORRUPT;
                break;
            }
            cnt = (uint32_t)d[in + packet] + 1;
            for (uint32_t k = 0; k < cnt && out < raw_size; ++k) {
                memcpy(raw + out, d + in, packet);
                out += packet;
            }
            in += packet + 1;
        }
        if (st != XX_IMAGE_OK) memset(raw + out, 0, raw_size - out);
        px = raw;
        pend = in;
    } else {
        size_t cn = 0, got = 0;
        uint8_t *cbuf = miff_gather(d, n, at, h.has_version, &cn, &pend);
        if (!cbuf) {
            free(bigpal);
            return XX_IMAGE_ERR_MEMORY;
        }
        if (h.compression == MIFF_COMP_ZIP) {
            st = xx_image_zlib_inflate(cbuf, cn, need, need, &raw, &got);
        } else {
            raw = (uint8_t *)malloc(need ? need : 1);
            if (!raw) st = XX_IMAGE_ERR_MEMORY;
            else if (!xx_bzip2_decompress_memory(cbuf, cn, raw, need, &got)) st = got ? XX_IMAGE_OK : XX_IMAGE_ERR_CORRUPT;
        }
        free(cbuf);
        if (st == XX_IMAGE_OK && got < need) {
            uint8_t *grown = (uint8_t *)realloc(raw, need);
            if (!grown) {
                free(raw);
                free(bigpal);
                return XX_IMAGE_ERR_MEMORY;
            }
            raw = grown;
            memset(raw + got, 0, need - got);
            st = XX_IMAGE_ERR_CORRUPT; /* short stream: rows so far are kept */
        }
        if (!raw) {
            free(bigpal);
            return st != XX_IMAGE_OK ? st : XX_IMAGE_ERR_CORRUPT;
        }
        px = raw;
    }

    f = xx_image_add_frame(img, h.columns, h.rows);
    if (!f) {
        free(raw);
        free(bigpal);
        return XX_IMAGE_ERR_MEMORY;
    }
    *used += (uint64_t)h.columns * h.rows;
    for (size_t i = 0; i < (size_t)h.columns * h.rows; ++i) {
        const uint8_t *s = px + i * packet;
        uint8_t *p = f->rgba + i * 4;
        if (h.klass == MIFF_CLASS_PSEUDO) {
            uint32_t idx = miff_index(s, bytes, h.lsb);
            xx_image_put_rgba(p, idx < h.colors ? bigpal[idx] : 0x000000FFU);
        } else if (h.colorspace == MIFF_CS_GRAY) {
            p[0] = p[1] = p[2] = miff_sample(s, bytes, h.lsb);
            p[3] = 255;
        } else if (h.colorspace == MIFF_CS_CMYK) {
            uint32_t c = miff_sample(s, bytes, h.lsb), m = miff_sample(s + bytes, bytes, h.lsb);
            uint32_t y = miff_sample(s + 2 * bytes, bytes, h.lsb), k = miff_sample(s + 3 * bytes, bytes, h.lsb);
            p[0] = (uint8_t)(((255 - c) * (255 - k) + 127) / 255);
            p[1] = (uint8_t)(((255 - m) * (255 - k) + 127) / 255);
            p[2] = (uint8_t)(((255 - y) * (255 - k) + 127) / 255);
            p[3] = 255;
        } else {
            p[0] = miff_sample(s, bytes, h.lsb);
            p[1] = miff_sample(s + bytes, bytes, h.lsb);
            p[2] = miff_sample(s + 2 * bytes, bytes, h.lsb);
            p[3] = 255;
        }
        if (h.alpha) p[3] = miff_sample(s + (size_t)(samples - 1) * bytes, bytes, h.lsb);
    }
    free(raw);
    free(bigpal);
    *pos = pend;
    return st;
}

static xx_image_status miff_load(const uint8_t *d, size_t n, const xx_image_load_options *o, xx_image *img)
{
    size_t pos = 0;
    uint64_t used = 0;
    miff_header first, h;
    xx_image_status st = XX_IMAGE_OK, first_st = XX_IMAGE_OK;
    if (!miff_probe(d, n)) return XX_IMAGE_ERR_FORMAT;
    memset(&first, 0, sizeof(first));
    for (unsigned k = 0; k < 65536; ++k) {
        size_t before = pos;
        st = miff_image(d, n, &pos, o, img, &used, &h);
        if (k == 0) {
            first = h;
            first_st = st;
        }
        if (st != XX_IMAGE_OK || o->first_frame_only || pos <= before) break;
        while (pos < n && (miff_space(d[pos]) || d[pos] == 0)) ++pos;
        if (!miff_starts(d, n, pos)) break;
    }
    if (img->frame_count == 0) return first_st != XX_IMAGE_OK ? first_st : XX_IMAGE_ERR_CORRUPT;
    img->info.color_model = first.klass == MIFF_CLASS_PSEUDO ? XX_IMAGE_COLOR_INDEXED
                            : first.colorspace == MIFF_CS_GRAY ? (first.alpha ? XX_IMAGE_COLOR_GRAY_ALPHA : XX_IMAGE_COLOR_GRAY)
                            : first.colorspace == MIFF_CS_CMYK ? XX_IMAGE_COLOR_CMYK
                                                               : (first.alpha ? XX_IMAGE_COLOR_RGBA : XX_IMAGE_COLOR_RGB);
    img->info.bits_per_sample = first.depth;
    img->info.has_alpha = first.alpha;
    img->info.is_compressed = first.compression != MIFF_COMP_NONE;
    img->info.frame_count = (uint32_t)img->frame_count;
    XX_IMAGE_SET_STR(img->info.compression, first.compression_name[0] ? first.compression_name : "None");
    if (!o->skip_metadata) {
        xx_image_add_prop_uint(img, "MIFF", "columns", first.columns);
        xx_image_add_prop_uint(img, "MIFF", "rows", first.rows);
        xx_image_add_prop_uint(img, "MIFF", "depth", first.depth);
        xx_image_add_prop_text(img, "MIFF", "class", first.klass == MIFF_CLASS_PSEUDO ? "PseudoClass" : "DirectClass");
        if (first.klass == MIFF_CLASS_PSEUDO) xx_image_add_prop_uint(img, "MIFF", "colors", first.colors);
        if (st != XX_IMAGE_OK) xx_image_add_prop_text(img, "MIFF", "warning", "a later image failed to decode");
    }
    return XX_IMAGE_OK;
}

const xx_image_codec xx_image_codec_miff = {"miff", "ImageMagick MIFF", "miff;mif", "image/x-miff",
                                            XX_IMAGE_CODEC_LOAD | XX_IMAGE_CODEC_MULTIFRAME | XX_IMAGE_CODEC_INFO,
                                            XX_FILE_TYPE_IMAGEMAGICK_MIFF, miff_probe, miff_load, NULL};
