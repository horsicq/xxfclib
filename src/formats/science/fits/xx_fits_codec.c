/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * FITS (Flexible Image Transport System) primary-array images.  The header is
 * 2880-byte blocks of 80-character cards ("KEYWORD = value / comment") up to
 * END; the data follows at the next block.  Read cards: SIMPLE (T), BITPIX
 * (8, 16, 32, 64 big-endian two's complement except 8 unsigned; -32, -64 IEEE
 * big endian), NAXIS, NAXIS1 (width), NAXIS2 (height), NAXIS3 (planes),
 * BSCALE, BZERO, DATAMIN, DATAMAX.  physical = BZERO + BSCALE * stored.
 *
 * Output: NAXIS3 == 3 gives RGB from the three planes, otherwise plane 0 is
 * grey (further planes become frames).  BITPIX 8 without BSCALE/BZERO keeps
 * the stored bytes; everything else is tone-mapped linearly to 0..255 over
 * DATAMIN..DATAMAX when both are given, else over the data's min..max (one
 * range for all planes of the image).  The first stored row is the bottom row
 * (FITS convention), so rows are flipped.
 *
 * Tile-compressed images: a primary header without data (NAXIS 0) followed
 * by a BINTABLE extension with ZIMAGE = T, ZCMPTYPE GZIP_1 or GZIP_2, ZBITPIX,
 * ZNAXIS 2 (or 1), ZNAXISn, ZTILEn, a single COMPRESSED_DATA column of 'P' or
 * 'Q' array descriptors (count, heap offset) and the tiles in the heap: each
 * a gzip stream of the tile's big-endian values (GZIP_2: bytes shuffled, all
 * most significant bytes first).  CFITSIO stores 8- and 16-bit integer tiles
 * as 32-bit values (the low bytes are the pixel, as PIL reads them); both
 * widths are accepted.  Other compressions (RICE_1, PLIO_1,
 * HCOMPRESS_1), quantised float tiles (ZSCALE/ZZERO columns) and extra
 * columns return XX_IMAGE_ERR_UNSUPPORTED.  Load only.
 */

#include "xxfclib/formats/image/xx_image_codec.h"
#include "../../image/xx_image_tonemap.h"

#include <stdlib.h>
#include <string.h>

typedef struct fits_hdr {
    int bitpix;
    unsigned naxis;
    uint64_t axes[3];
    double bscale, bzero, dmin, dmax;
    bool has_scale, has_minmax;
    size_t data_at;
    /* extension / tile compression */
    bool xtension, bintable, zimage;
    int zbitpix;
    unsigned znaxis;
    uint64_t zaxes[3], ztile[3], pcount, gcount, theap;
    char zcmp[16], tform1[24], ttype1[24];
    unsigned tfields;
} fits_hdr;

static bool fits_value(const uint8_t *card, char *buf, size_t cap)
{
    size_t i = 10, k = 0;
    if (card[8] != '=') return false;
    while (i < 80 && card[i] == ' ') ++i;
    while (i < 80 && card[i] != '/' && card[i] != ' ' && k + 1 < cap) buf[k++] = (char)card[i++];
    buf[k] = 0;
    return k > 0;
}

static bool fits_number(const uint8_t *card, double *out)
{
    char buf[48], *end;
    size_t i;
    if (!fits_value(card, buf, sizeof(buf))) return false;
    for (i = 0; buf[i]; ++i)
        if (buf[i] == 'D' || buf[i] == 'd') buf[i] = 'E'; /* Fortran exponent */
    *out = strtod(buf, &end);
    return end != buf && *end == 0;
}

/* Quoted string value ('GZIP_1  ' -> GZIP_1). */
static bool fits_string(const uint8_t *card, char *buf, size_t cap)
{
    size_t i = 10, k = 0;
    if (card[8] != '=') return false;
    while (i < 80 && card[i] == ' ') ++i;
    if (i >= 80 || card[i] != '\'') return false;
    for (++i; i < 80 && card[i] != '\'' && k + 1 < cap; ++i) buf[k++] = (char)card[i];
    while (k && buf[k - 1] == ' ') --k;
    buf[k] = 0;
    return true;
}

static bool fits_key(const uint8_t *card, const char *key)
{
    size_t k = strlen(key), i;
    if (memcmp(card, key, k) != 0) return false;
    for (i = k; i < 8; ++i)
        if (card[i] != ' ') return false;
    return true;
}

/* Parses the header that starts at @p start (SIMPLE or XTENSION card). */
static bool fits_parse_at(const uint8_t *d, size_t n, size_t start, fits_hdr *h)
{
    size_t at;
    unsigned cards = 0;
    bool have_bitpix = false, have_naxis = false;
    memset(h, 0, sizeof(*h));
    h->bscale = 1;
    h->gcount = 1;
    if (start > n || n - start < 2880) return false;
    if (memcmp(d + start, "XTENSION=", 9) == 0) {
        char t[24];
        h->xtension = true;
        if (!fits_string(d + start, t, sizeof(t))) return false;
        h->bintable = strcmp(t, "BINTABLE") == 0;
    } else if (start != 0 || memcmp(d, "SIMPLE  =", 9) != 0 || d[29] != 'T') {
        return false;
    }
    for (at = start + 80; at + 80 <= n; at += 80) {
        const uint8_t *c = d + at;
        double v;
        if (++cards > 100000) return false;
        if (fits_key(c, "END")) {
            h->data_at = (at + 80 + 2879) / 2880 * 2880;
            return have_bitpix && have_naxis;
        }
        if (h->xtension) {
            if (fits_key(c, "ZIMAGE")) {
                char t[8];
                h->zimage = fits_value(c, t, sizeof(t)) && t[0] == 'T';
                continue;
            }
            if (fits_key(c, "ZBITPIX") && fits_number(c, &v)) {
                h->zbitpix = (int)v;
                continue;
            }
            if (fits_key(c, "ZNAXIS") && fits_number(c, &v)) {
                if (v < 0 || v > 999) return false;
                h->znaxis = (unsigned)v;
                continue;
            }
            if ((memcmp(c, "ZNAXIS", 6) == 0 || memcmp(c, "ZTILE", 5) == 0)) {
                unsigned k = c[1] == 'N' ? 6U : 5U;
                if (c[k] >= '1' && c[k] <= '3' && c[k + 1] == ' ' && fits_number(c, &v)) {
                    if (v < 0 || v > 1e9) return false;
                    (k == 6 ? h->zaxes : h->ztile)[c[k] - '1'] = (uint64_t)v;
                    continue;
                }
            }
            if (fits_key(c, "ZCMPTYPE")) {
                fits_string(c, h->zcmp, sizeof(h->zcmp));
                continue;
            }
            if (fits_key(c, "TFORM1")) {
                fits_string(c, h->tform1, sizeof(h->tform1));
                continue;
            }
            if (fits_key(c, "TTYPE1")) {
                fits_string(c, h->ttype1, sizeof(h->ttype1));
                continue;
            }
            if (fits_key(c, "TFIELDS") && fits_number(c, &v)) {
                h->tfields = v < 0 || v > 999 ? 1000U : (unsigned)v;
                continue;
            }
            if (fits_key(c, "PCOUNT") && fits_number(c, &v)) {
                if (v < 0 || v > 1e15) return false;
                h->pcount = (uint64_t)v;
                continue;
            }
            if (fits_key(c, "GCOUNT") && fits_number(c, &v)) {
                if (v < 0 || v > 1e9) return false;
                h->gcount = (uint64_t)v;
                continue;
            }
            if (fits_key(c, "THEAP") && fits_number(c, &v)) {
                if (v < 0 || v > 1e15) return false;
                h->theap = (uint64_t)v;
                continue;
            }
        }
        if (fits_key(c, "BITPIX") && fits_number(c, &v)) {
            h->bitpix = (int)v;
            have_bitpix = true;
        } else if (fits_key(c, "NAXIS") && fits_number(c, &v)) {
            if (v < 0 || v > 999) return false;
            h->naxis = (unsigned)v;
            have_naxis = true;
        } else if (memcmp(c, "NAXIS", 5) == 0 && c[5] >= '1' && c[5] <= '3' && c[6] == ' ' && fits_number(c, &v)) {
            if (v < 0 || v > 1e9) return false;
            h->axes[c[5] - '1'] = (uint64_t)v;
        } else if (fits_key(c, "BSCALE") && fits_number(c, &v)) {
            h->bscale = v;
            h->has_scale = true;
        } else if (fits_key(c, "BZERO") && fits_number(c, &v)) {
            h->bzero = v;
            h->has_scale = true;
        } else if (fits_key(c, "DATAMIN") && fits_number(c, &v)) {
            h->dmin = v;
            h->has_minmax = true;
        } else if (fits_key(c, "DATAMAX") && fits_number(c, &v)) {
            h->dmax = v;
        }
    }
    return false;
}

static bool fits_parse(const uint8_t *d, size_t n, fits_hdr *h)
{
    return fits_parse_at(d, n, 0, h);
}

/* gzip member (RFC 1952) -> at most @p cap bytes (*got). */
static xx_image_status fits_gunzip(const uint8_t *g, size_t n, size_t cap, uint8_t **out, size_t *got)
{
    size_t at = 10;
    unsigned flags;
    *out = NULL;
    if (n < 18 || g[0] != 0x1F || g[1] != 0x8B || g[2] != 8) return XX_IMAGE_ERR_CORRUPT;
    flags = g[3];
    if (flags & 4U) {
        if (at + 2 > n) return XX_IMAGE_ERR_CORRUPT;
        at += 2U + xx_image_rd_u16le(g + at);
    }
    if (flags & 8U) {
        while (at < n && g[at]) ++at;
        ++at;
    }
    if (flags & 16U) {
        while (at < n && g[at]) ++at;
        ++at;
    }
    if (flags & 2U) at += 2;
    if (at >= n) return XX_IMAGE_ERR_CORRUPT;
    *got = 0;
    return xx_image_raw_inflate(g + at, n - at, cap, cap, out, got);
}

/* Tile-compressed image of extension header @p x (data at x->data_at):
 * returns the big-endian stored values of the whole image in a new buffer. */
static xx_image_status fits_tiles(const uint8_t *d, size_t n, const fits_hdr *x, const xx_image_load_options *o, uint8_t **out)
{
    uint64_t w = x->zaxes[0], ht = x->znaxis >= 2 ? x->zaxes[1] : 1;
    uint64_t tw = x->ztile[0] ? x->ztile[0] : w, th = x->ztile[1] ? x->ztile[1] : 1;
    uint64_t tiles_x, tiles_y, rows, row_bytes, heap;
    size_t bytes, k;
    bool q, shuffle;
    uint8_t *img;
    *out = NULL;
    if (!x->bintable || !x->zimage) return XX_IMAGE_ERR_UNSUPPORTED;
    if (strcmp(x->zcmp, "GZIP_1") != 0 && strcmp(x->zcmp, "GZIP_2") != 0) return XX_IMAGE_ERR_UNSUPPORTED;
    shuffle = x->zcmp[5] == '2';
    if (x->tfields != 1 || strcmp(x->ttype1, "COMPRESSED_DATA") != 0) return XX_IMAGE_ERR_UNSUPPORTED;
    if ((x->tform1[0] != '1' || (x->tform1[1] != 'P' && x->tform1[1] != 'Q') || x->tform1[2] != 'B') &&
        ((x->tform1[0] != 'P' && x->tform1[0] != 'Q') || x->tform1[1] != 'B'))
        return XX_IMAGE_ERR_UNSUPPORTED;
    q = x->tform1[0] == 'Q' || x->tform1[1] == 'Q';
    if (x->zbitpix != 8 && x->zbitpix != 16 && x->zbitpix != 32 && x->zbitpix != 64) return XX_IMAGE_ERR_UNSUPPORTED;
    if (x->znaxis < 1 || x->znaxis > 2 || !w || !ht || !tw || !th) return XX_IMAGE_ERR_CORRUPT;
    if (w * ht > xx_image_codec_max_pixels(o)) return XX_IMAGE_ERR_LIMIT;
    bytes = (size_t)x->zbitpix / 8U;
    tiles_x = (w + tw - 1) / tw;
    tiles_y = (ht + th - 1) / th;
    row_bytes = x->axes[0];
    rows = x->axes[1];
    if (row_bytes != (q ? 16U : 8U) || rows != tiles_x * tiles_y) return XX_IMAGE_ERR_CORRUPT;
    heap = x->data_at + (x->theap ? x->theap : row_bytes * rows);
    if (x->data_at > n || rows * row_bytes > n - x->data_at || heap > n) return XX_IMAGE_ERR_CORRUPT;
    img = (uint8_t *)malloc((size_t)(w * ht) * bytes);
    if (!img) return XX_IMAGE_ERR_MEMORY;
    for (k = 0; k < rows; ++k) {
        const uint8_t *r = d + x->data_at + k * row_bytes;
        uint64_t len = q ? (((uint64_t)xx_image_rd_u32be(r) << 32) | xx_image_rd_u32be(r + 4)) : xx_image_rd_u32be(r);
        uint64_t off = q ? (((uint64_t)xx_image_rd_u32be(r + 8) << 32) | xx_image_rd_u32be(r + 12)) : xx_image_rd_u32be(r + 4);
        uint64_t x0 = (k % tiles_x) * tw, y0 = (k / tiles_x) * th;
        uint64_t cw = w - x0 < tw ? w - x0 : tw, ch = ht - y0 < th ? ht - y0 : th, yy, xx;
        size_t count = (size_t)(cw * ch), got = 0, ew;
        uint8_t *t = NULL;
        xx_image_status st;
        if (off > n - heap || len > n - heap - off) {
            free(img);
            return XX_IMAGE_ERR_CORRUPT;
        }
        st = fits_gunzip(d + heap + off, (size_t)len, count * (bytes < 4 ? 4U : bytes), &t, &got);
        ew = got == count * bytes ? bytes : (bytes < 4 && got == count * 4U ? 4U : 0U);
        if (st != XX_IMAGE_OK || !ew) {
            free(t);
            free(img);
            return st == XX_IMAGE_ERR_MEMORY ? st : XX_IMAGE_ERR_CORRUPT;
        }
        for (yy = 0; yy < ch; ++yy)
            for (xx = 0; xx < cw; ++xx) {
                size_t i = (size_t)(yy * cw + xx), b;
                uint8_t *dst = img + ((size_t)((y0 + yy) * w + x0 + xx)) * bytes;
                for (b = 0; b < bytes; ++b) {
                    size_t k2 = ew - bytes + b; /* the low bytes of a wider value */
                    dst[b] = shuffle ? t[k2 * count + i] : t[i * ew + k2];
                }
            }
        free(t);
    }
    *out = img;
    return XX_IMAGE_OK;
}

static int fits_probe(const uint8_t *d, size_t n)
{
    fits_hdr h;
    if (n < 30 || memcmp(d, "SIMPLE  =", 9) != 0 || d[29] != 'T') return 0;
    if (n >= 2880 && !fits_parse(d, n, &h)) return 0;
    return 95;
}

static double fits_sample(const uint8_t *p, int bitpix)
{
    switch (bitpix) {
    case 8: return p[0];
    case 16: return (double)(int16_t)xx_image_rd_u16be(p);
    case 32: return (double)(int32_t)xx_image_rd_u32be(p);
    case 64: return (double)(int64_t)(((uint64_t)xx_image_rd_u32be(p) << 32) | xx_image_rd_u32be(p + 4));
    case -32: return xx_tm_f32(p, true);
    default: return xx_tm_f64(p, true);
    }
}

static xx_image_status fits_load(const uint8_t *d, size_t n, const xx_image_load_options *o, xx_image *img)
{
    fits_hdr h;
    uint32_t w, ht;
    size_t bytes, plane, planes, total, i, avail;
    double *v, lo = 0, hi = 0;
    bool raw8, rgb, tiled = false;
    xx_image_status st;
    unsigned p;
    uint8_t *unpacked = NULL;
    const uint8_t *pix;
    if (!fits_parse(d, n, &h)) return n < 2880 ? XX_IMAGE_ERR_CORRUPT : XX_IMAGE_ERR_FORMAT;
    if (h.bitpix != 8 && h.bitpix != 16 && h.bitpix != 32 && h.bitpix != 64 && h.bitpix != -32 && h.bitpix != -64) return XX_IMAGE_ERR_CORRUPT;
    if (h.naxis == 0) {
        /* header only: a tile-compressed image in the first extension */
        fits_hdr x;
        if (!fits_parse_at(d, n, h.data_at, &x) || !x.zimage) return XX_IMAGE_ERR_UNSUPPORTED;
        st = fits_tiles(d, n, &x, o, &unpacked);
        if (st != XX_IMAGE_OK) return st;
        tiled = true;
        h.bitpix = x.zbitpix;
        h.naxis = x.znaxis;
        h.axes[0] = x.zaxes[0];
        h.axes[1] = x.znaxis >= 2 ? x.zaxes[1] : 1;
        h.axes[2] = 0;
        /* the extension's BSCALE/BZERO/DATAMIN/DATAMAX describe the image */
        h.bscale = x.bscale;
        h.bzero = x.bzero;
        h.has_scale = x.has_scale;
        h.dmin = x.dmin;
        h.dmax = x.dmax;
        h.has_minmax = x.has_minmax;
    }
    w = (uint32_t)h.axes[0];
    ht = h.naxis >= 2 ? (uint32_t)h.axes[1] : 1;
    if (h.axes[0] > 0xFFFFFFFFU || (h.naxis >= 2 && h.axes[1] > 0xFFFFFFFFU)) {
        free(unpacked);
        return XX_IMAGE_ERR_LIMIT;
    }
    st = xx_image_check_dimensions(w, ht, o);
    if (st != XX_IMAGE_OK) {
        free(unpacked);
        return st;
    }
    planes = h.naxis >= 3 && h.axes[2] ? (size_t)h.axes[2] : 1;
    if (planes > 4096) planes = 4096;
    rgb = h.naxis >= 3 && planes == 3;
    bytes = (size_t)(h.bitpix < 0 ? -h.bitpix : h.bitpix) / 8U;
    plane = (size_t)w * ht;
    if (!rgb && !o->first_frame_only) {
        while (planes > 1 && (uint64_t)planes * plane > xx_image_codec_max_pixels(o)) --planes;
    } else if (!rgb) {
        planes = 1;
    }
    total = plane * planes;
    if (tiled) {
        pix = unpacked;
        avail = plane;
    } else {
        if (h.data_at > n) return XX_IMAGE_ERR_CORRUPT;
        pix = d + h.data_at;
        avail = (n - h.data_at) / bytes;
    }
    if (avail < plane) return XX_IMAGE_ERR_CORRUPT;
    if (avail < total) planes = rgb ? 1 : avail / plane, rgb = false, total = plane * planes;
    v = (double *)malloc(total * sizeof(double));
    if (!v) {
        free(unpacked);
        return XX_IMAGE_ERR_MEMORY;
    }
    for (i = 0; i < total; ++i) v[i] = h.bzero + h.bscale * fits_sample(pix + i * bytes, h.bitpix);
    free(unpacked);
    unpacked = NULL;
    raw8 = h.bitpix == 8 && !h.has_scale;
    if (!raw8) {
        if (h.has_minmax && h.dmax > h.dmin) {
            lo = h.dmin;
            hi = h.dmax;
        } else if (!xx_tm_range(v, total, &lo, &hi)) {
            lo = hi = 0;
        }
    }
    for (p = 0; p < (rgb ? 1U : (unsigned)planes); ++p) {
        xx_image_frame *f = xx_image_add_frame(img, w, ht);
        uint32_t x, y;
        if (!f) {
            free(v);
            return XX_IMAGE_ERR_MEMORY;
        }
        for (y = 0; y < ht; ++y) {
            uint8_t *dst = f->rgba + (size_t)(ht - 1 - y) * w * 4;
            for (x = 0; x < w; ++x) {
                size_t at = (size_t)y * w + x;
                unsigned c;
                for (c = 0; c < 3; ++c) {
                    double s = v[(rgb ? c : p) * plane + at];
                    dst[x * 4 + c] = raw8 ? (uint8_t)s : xx_tm_map(s, lo, hi);
                }
                dst[x * 4 + 3] = 255;
            }
        }
    }
    free(v);
    img->info.color_model = rgb ? XX_IMAGE_COLOR_RGB : XX_IMAGE_COLOR_GRAY;
    img->info.channels = rgb ? 3 : 1;
    img->info.bits_per_sample = (uint32_t)bytes * 8U;
    img->info.bits_per_pixel = (uint32_t)bytes * 8U * (rgb ? 3U : 1U);
    img->info.frame_count = (uint32_t)img->frame_count;
    XX_IMAGE_SET_STR(img->info.compression, tiled ? "tiled GZIP" : "none");
    XX_IMAGE_SET_STR(img->info.pixel_format, h.bitpix < 0 ? "IEEE float (tone-mapped)" : (raw8 ? "8-bit" : "integer (tone-mapped)"));
    if (!o->skip_metadata) {
        xx_image_add_prop_int(img, "FITS", "BITPIX", h.bitpix);
        xx_image_add_prop_uint(img, "FITS", "NAXIS", h.naxis);
        xx_image_add_prop_real(img, "FITS", "BSCALE", h.bscale);
        xx_image_add_prop_real(img, "FITS", "BZERO", h.bzero);
        if (!raw8) {
            xx_image_add_prop_real(img, "FITS", "display min", lo);
            xx_image_add_prop_real(img, "FITS", "display max", hi);
        }
    }
    return XX_IMAGE_OK;
}

const xx_image_codec xx_image_codec_fits = {
    "fits",
    "FITS image",
    "fits;fit;fts",
    "image/fits",
    XX_IMAGE_CODEC_LOAD | XX_IMAGE_CODEC_MULTIFRAME | XX_IMAGE_CODEC_INFO,
    XX_FILE_TYPE_FITS,
    fits_probe,
    fits_load,
    NULL
};
