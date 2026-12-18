/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Apple QuickDraw PICT (version 1 and 2) codec, load only: the bitmap
 * opcodes are rendered, the vector ones are skipped and counted.
 *
 * The optional 512-byte file header is detected.  The canvas is picFrame, or
 * the native source rectangle of an extended version 2 header (opcode 0x0C00
 * version -2), initially opaque white.  Rendered opcodes (srcRect of the pixel map copied
 * to dstRect, nearest-neighbour scaled when the sizes differ, transfer mode
 * treated as srcCopy, the region of *Rgn opcodes treated as its bounding box):
 *  - 0x90 BitsRect, 0x91 BitsRgn, 0x98 PackBitsRect, 0x99 PackBitsRgn: BitMap
 *    (1 bpp, 1 = black) or PixMap 1/2/4/8 bpp with its colour table;
 *  - 0x9A DirectBitsRect, 0x9B DirectBitsRgn: 16 bpp (x555) and 32 bpp
 *    (pack types 1 none, 2 RGB without pad, 3 PackBits words, 4 PackBits per
 *    component plane, alpha ignored);
 *  - 0x8200 CompressedQuickTime with a 'jpeg' image description (decoded by
 *    the jpeg codec) or a 'raw ' one (24-bit RGB / 32-bit ARGB), drawn at its
 *    source rectangle (matrix ignored).
 * Rows of rowBytes < 8 are stored unpacked; otherwise each row has a byte
 * count (a word when rowBytes > 250) and PackBits data.
 */

#include "xxfclib/formats/image/xx_image_codec.h"

#include <stdlib.h>
#include <string.h>

#define PICT_MAX_OPS 1000000U

typedef struct pict_rect {
    int32_t top, left, bottom, right;
} pict_rect;

typedef struct pict_ctx {
    const uint8_t *d;
    size_t n;
    xx_image_frame *f;
    pict_rect frame;
    const xx_image_load_options *o;
    uint32_t bitmaps, vector, failed;
} pict_ctx;

static pict_rect pict_rd_rect(const uint8_t *p)
{
    pict_rect r;
    r.top = (int16_t)xx_image_rd_u16be(p);
    r.left = (int16_t)xx_image_rd_u16be(p + 2);
    r.bottom = (int16_t)xx_image_rd_u16be(p + 4);
    r.right = (int16_t)xx_image_rd_u16be(p + 6);
    return r;
}

/* Offset of the picture (after the optional 512-byte header) or -1. */
static long pict_start(const uint8_t *d, size_t n)
{
    static const size_t starts[2] = {512, 0};
    for (int i = 0; i < 2; ++i) {
        size_t s = starts[i];
        pict_rect r;
        if (!xx_image_in_range(n, s, 14)) continue;
        r = pict_rd_rect(d + s + 2);
        if (r.bottom <= r.top || r.right <= r.left) continue;
        if (d[s + 10] == 0x11 && d[s + 11] == 0x01) return (long)s;
        if (d[s + 10] == 0x00 && d[s + 11] == 0x11 && d[s + 12] == 0x02 && d[s + 13] == 0xFF) return (long)s;
    }
    return -1;
}

static int pict_probe(const uint8_t *d, size_t n)
{
    long s = pict_start(d, n);
    if (s < 0) return 0;
    if (s == 512) {
        /* header present: v2 must continue with the 0x0C00 header opcode */
        return (d[522] == 0x11 || (xx_image_in_range(n, 526, 2) && d[526] == 0x0C && d[527] == 0x00)) ? 80 : 40;
    }
    return d[10] == 0 ? 70 : 40;
}

/* PackBits row decode (units of @p unit bytes) into @p out of @p want bytes. */
static bool pict_unpackbits(const uint8_t *s, size_t n, uint8_t *out, size_t want, unsigned unit)
{
    size_t i = 0, o = 0;
    while (i < n && o < want) {
        int8_t c = (int8_t)s[i++];
        if (c >= 0) {
            size_t cnt = ((size_t)c + 1) * unit;
            if (cnt > n - i) cnt = n - i;
            for (size_t k = 0; k < cnt && o < want; ++k) out[o++] = s[i + k];
            i += cnt;
        } else if (c != -128) {
            size_t cnt = (size_t)(1 - (int)c);
            if (unit > n - i) break;
            for (size_t k = 0; k < cnt; ++k)
                for (unsigned u = 0; u < unit && o < want; ++u) out[o++] = s[i + u];
            i += unit;
        }
    }
    if (o < want) memset(out + o, 0, want - o);
    return true;
}

/* Copies src (w x h RGBA) from srcRect (bounds coordinates) to dstRect. */
static void pict_blit(pict_ctx *c, const uint8_t *src, uint32_t w, uint32_t h, pict_rect bounds, pict_rect sr, pict_rect dr)
{
    int64_t sw = (int64_t)sr.right - sr.left, sh = (int64_t)sr.bottom - sr.top;
    int64_t dw = (int64_t)dr.right - dr.left, dh = (int64_t)dr.bottom - dr.top;
    if (sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0) return;
    for (int64_t y = 0; y < dh; ++y) {
        int64_t cy = (int64_t)dr.top + y - c->frame.top;
        int64_t sy = (int64_t)sr.top + (y * sh) / dh - bounds.top;
        if (cy < 0 || cy >= (int64_t)c->f->height) continue;
        if (sy < 0 || sy >= (int64_t)h) continue;
        for (int64_t x = 0; x < dw; ++x) {
            int64_t cx = (int64_t)dr.left + x - c->frame.left;
            int64_t sx = (int64_t)sr.left + (x * sw) / dw - bounds.left;
            if (cx < 0 || cx >= (int64_t)c->f->width || sx < 0 || sx >= (int64_t)w) continue;
            memcpy(c->f->rgba + ((size_t)cy * c->f->width + (size_t)cx) * 4, src + ((size_t)sy * w + (size_t)sx) * 4, 4);
        }
    }
}

/* Decodes a bitmap opcode body at *pos.  Returns false when it cannot be
 * parsed (the picture stops there). */
static bool pict_bits(pict_ctx *c, size_t *pos, uint32_t op)
{
    const uint8_t *d = c->d;
    size_t p = *pos, n = c->n;
    bool direct = op == 0x9A || op == 0x9B, packed = op != 0x90 && op != 0x91, rgn = op & 1;
    uint32_t row_bytes, pixel_size = 1, pack_type = 0, cmp_count = 1, w, h;
    uint32_t pal[256];
    pict_rect bounds, sr, dr;
    bool pixmap;
    uint8_t *rgba = NULL, *row = NULL;
    size_t want;

    for (int i = 0; i < 256; ++i) pal[i] = 0x000000FFU;
    if (direct) {
        if (!xx_image_in_range(n, p, 4)) return false;
        p += 4; /* baseAddr */
    }
    if (!xx_image_in_range(n, p, 10)) return false;
    row_bytes = xx_image_rd_u16be(d + p);
    pixmap = (row_bytes & 0x8000) != 0;
    row_bytes &= 0x3FFF;
    bounds = pict_rd_rect(d + p + 2);
    p += 10;
    if (pixmap) {
        if (!xx_image_in_range(n, p, 36)) return false;
        pack_type = xx_image_rd_u16be(d + p + 2);
        pixel_size = xx_image_rd_u16be(d + p + 18);
        cmp_count = xx_image_rd_u16be(d + p + 20);
        p += 36;
        if (!direct) {
            uint32_t flags, size;
            if (!xx_image_in_range(n, p, 8)) return false;
            flags = xx_image_rd_u16be(d + p + 4);
            size = (uint32_t)xx_image_rd_u16be(d + p + 6) + 1;
            p += 8;
            if (size > 256 || !xx_image_in_range(n, p, (size_t)size * 8)) return false;
            for (uint32_t i = 0; i < size; ++i) {
                const uint8_t *e = d + p + (size_t)i * 8;
                uint32_t idx = (flags & 0x8000) ? i : (xx_image_rd_u16be(e) & 0xFF);
                pal[idx] = ((uint32_t)e[2] << 24) | ((uint32_t)e[4] << 16) | ((uint32_t)e[6] << 8) | 0xFF;
            }
            p += (size_t)size * 8;
        }
    } else {
        pal[0] = 0xFFFFFFFFU;
        pal[1] = 0x000000FFU;
    }
    if (!xx_image_in_range(n, p, 18)) return false;
    sr = pict_rd_rect(d + p);
    dr = pict_rd_rect(d + p + 8);
    p += 18; /* + mode */
    if (rgn) {
        uint32_t rs;
        if (!xx_image_in_range(n, p, 2)) return false;
        rs = xx_image_rd_u16be(d + p);
        if (rs < 2 || !xx_image_in_range(n, p, rs)) return false;
        p += rs;
    }
    if (bounds.right <= bounds.left || bounds.bottom <= bounds.top) return false;
    w = (uint32_t)(bounds.right - bounds.left);
    h = (uint32_t)(bounds.bottom - bounds.top);
    if (pixel_size != 1 && pixel_size != 2 && pixel_size != 4 && pixel_size != 8 && pixel_size != 16 && pixel_size != 32) return false;
    if (xx_image_check_dimensions(w, h, c->o) != XX_IMAGE_OK) return false;
    if (pixel_size == 32 && pack_type == 0) pack_type = 4;
    if (pixel_size == 16 && pack_type == 0) pack_type = 3;
    if (pixel_size <= 8 && (uint64_t)row_bytes * 8 < (uint64_t)w * pixel_size) return false;
    if (pixel_size == 16 && (uint64_t)row_bytes < (uint64_t)w * 2) return false;
    if (pixel_size == 32 && pack_type != 2 && (uint64_t)row_bytes < (uint64_t)w * 4) return false;
    /* bytes of one unpacked row */
    if (pixel_size == 32 && pack_type == 4) want = (size_t)w * (cmp_count >= 4 ? 4 : 3);
    else if (pixel_size == 32 && pack_type == 2) want = (size_t)w * 3;
    else want = row_bytes;
    rgba = (uint8_t *)malloc((size_t)w * h * 4);
    row = (uint8_t *)malloc(want ? want : 1);
    if (!rgba || !row) {
        free(rgba);
        free(row);
        return false;
    }
    memset(rgba, 0xFF, (size_t)w * h * 4);
    for (uint32_t y = 0; y < h; ++y) {
        uint8_t *dst = rgba + (size_t)y * w * 4;
        bool raw = row_bytes < 8 || pack_type == 1 || pack_type == 2 || !packed;
        if (raw) {
            if (!xx_image_in_range(n, p, want)) {
                memset(row, 0, want);
                p = n;
            } else {
                memcpy(row, d + p, want);
                p += want;
            }
        } else {
            size_t cnt;
            if (row_bytes > 250) {
                if (!xx_image_in_range(n, p, 2)) break;
                cnt = xx_image_rd_u16be(d + p);
                p += 2;
            } else {
                if (!xx_image_in_range(n, p, 1)) break;
                cnt = d[p++];
            }
            if (cnt > n - p) cnt = n - p;
            pict_unpackbits(d + p, cnt, row, want, pixel_size == 16 ? 2 : 1);
            p += cnt;
        }
        for (uint32_t x = 0; x < w; ++x) {
            uint8_t *px = dst + (size_t)x * 4;
            if (pixel_size == 32) {
                if (pack_type == 4) {
                    size_t off = cmp_count >= 4 ? (size_t)w : 0; /* skip the alpha plane */
                    px[0] = row[off + x];
                    px[1] = row[off + w + x];
                    px[2] = row[off + 2 * (size_t)w + x];
                } else if (pack_type == 2) {
                    px[0] = row[x * 3];
                    px[1] = row[x * 3 + 1];
                    px[2] = row[x * 3 + 2];
                } else {
                    px[0] = row[x * 4 + 1];
                    px[1] = row[x * 4 + 2];
                    px[2] = row[x * 4 + 3];
                }
                px[3] = 255;
            } else if (pixel_size == 16) {
                uint32_t v = xx_image_rd_u16be(row + x * 2);
                uint32_t r = (v >> 10) & 31, g = (v >> 5) & 31, b = v & 31;
                px[0] = (uint8_t)((r << 3) | (r >> 2));
                px[1] = (uint8_t)((g << 3) | (g >> 2));
                px[2] = (uint8_t)((b << 3) | (b >> 2));
                px[3] = 255;
            } else {
                size_t bit = (size_t)x * pixel_size;
                uint32_t v = ((uint32_t)row[bit / 8] >> (8 - pixel_size - bit % 8)) & ((1U << pixel_size) - 1);
                xx_image_put_rgba(px, pal[v]);
            }
        }
    }
    pict_blit(c, rgba, w, h, bounds, sr, dr);
    free(rgba);
    free(row);
    ++c->bitmaps;
    *pos = p;
    return true;
}

static void pict_quicktime(pict_ctx *c, const uint8_t *q, size_t len)
{
    /* version(2) matrix(36) matteSize(4) matteRect(8) mode(2) srcRect(8) accuracy(4) maskSize(4) */
    uint32_t matte, mask, idsize;
    size_t p = 68;
    pict_rect sr;
    const xx_image_codec *jpeg = xx_image_codec_find("jpeg");
    xx_image inner;
    xx_image_load_options io;
    if (len < 68 || !jpeg) {
        ++c->failed;
        return;
    }
    matte = xx_image_rd_u32be(q + 38);
    sr = pict_rd_rect(q + 52);
    mask = xx_image_rd_u32be(q + 64);
    if (matte > len - p) goto bad;
    p += matte;
    if (mask > len - p) goto bad;
    p += mask;
    if (!xx_image_in_range(len, p, 86)) goto bad;
    idsize = xx_image_rd_u32be(q + p);
    if (idsize < 86 || idsize > len - p) goto bad;
    if (memcmp(q + p + 4, "raw ", 4) == 0) {
        /* uncompressed: depth 32 = ARGB, 24 = RGB, rows possibly padded */
        uint32_t w = xx_image_rd_u16be(q + p + 32), h = xx_image_rd_u16be(q + p + 34), depth = xx_image_rd_u16be(q + p + 82);
        size_t data = p + idsize, avail = len - data, rb, bpp = depth == 32 ? 4 : depth == 24 ? 3 : 0;
        uint8_t *rgba;
        if (!bpp || xx_image_check_dimensions(w, h, c->o) != XX_IMAGE_OK) goto bad;
        rb = (size_t)w * bpp;
        if (h && avail / h > rb && avail / h < rb + 64) rb = avail / h;
        if (rb * h > avail) goto bad;
        rgba = (uint8_t *)malloc((size_t)w * h * 4);
        if (!rgba) goto bad;
        for (uint32_t y = 0; y < h; ++y)
            for (uint32_t x = 0; x < w; ++x) {
                const uint8_t *s = q + data + (size_t)y * rb + (size_t)x * bpp + (bpp == 4 ? 1 : 0);
                uint8_t *t = rgba + ((size_t)y * w + x) * 4;
                t[0] = s[0];
                t[1] = s[1];
                t[2] = s[2];
                t[3] = 255;
            }
        {
            pict_rect b = {0, 0, (int32_t)h, (int32_t)w};
            pict_rect dr = {sr.top, sr.left, sr.top + (int32_t)h, sr.left + (int32_t)w};
            pict_blit(c, rgba, w, h, b, b, dr);
        }
        free(rgba);
        ++c->bitmaps;
        return;
    }
    if (memcmp(q + p + 4, "jpeg", 4) != 0) goto bad;
    p += idsize;
    io = *c->o;
    io.first_frame_only = true;
    io.skip_metadata = true;
    io.keep_source = false;
    if (xx_image_load_memory(q + p, len - p, jpeg, &io, &inner) == XX_IMAGE_OK) {
        pict_rect b = {0, 0, (int32_t)inner.frames[0].height, (int32_t)inner.frames[0].width};
        pict_rect dr = {sr.top, sr.left, sr.top + b.bottom, sr.left + b.right};
        pict_blit(c, inner.frames[0].rgba, inner.frames[0].width, inner.frames[0].height, b, b, dr);
        ++c->bitmaps;
    } else {
        ++c->failed;
    }
    xx_image_free(&inner);
    return;
bad:
    ++c->failed;
}

/* Bytes of data after opcode @p op (version 2), or -1 when variable and
 * handled by the caller, -2 unknown. */
static long pict_fixed_len(uint32_t op)
{
    static const signed char small[0x30] = {0, -1, 8, 2, 1, 2, 4, 4, 2, 8, 8, 4, 4, 2, 4, 4, 8, 2, -1, -1, -1, 2, 2, 0, 0, 0, 6, 6, 0, 6, 0, 6,
                                            8, 4, 6, 2, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1};
    if (op < 0x30) return small[op];
    if (op <= 0x37) return 8;
    if (op <= 0x3F) return 0;
    if (op <= 0x47) return 8;
    if (op <= 0x4F) return 0;
    if (op <= 0x57) return 8;
    if (op <= 0x5F) return 0;
    if (op <= 0x67) return 12;
    if (op <= 0x6F) return 4;
    if (op <= 0x77) return -1; /* polygon */
    if (op <= 0x7F) return 0;
    if (op <= 0x87) return -1; /* region */
    if (op <= 0x8F) return 0;
    if (op == 0xA0) return 2;
    if (op >= 0xB0 && op <= 0xCF) return 0;
    if (op == 0xFF) return 0;
    if (op == 0x0C00) return 24;
    if (op >= 0x0100 && op <= 0x7FFF) return (long)((op >> 8) * 2);
    if (op >= 0x8000 && op <= 0x80FF) return 0;
    return -1;
}

static xx_image_status pict_load(const uint8_t *d, size_t n, const xx_image_load_options *o, xx_image *img)
{
    long s = pict_start(d, n);
    size_t p;
    bool v2;
    pict_ctx c;
    xx_image_status st;
    uint32_t ops = 0;
    if (s < 0) return XX_IMAGE_ERR_FORMAT;
    memset(&c, 0, sizeof(c));
    c.d = d;
    c.n = n;
    c.o = o;
    c.frame = pict_rd_rect(d + s + 2);
    v2 = d[s + 10] == 0x00;
    /* Extended version 2 header (0x0C00, version -2): the drawing coordinates
     * are those of its source rectangle at the native resolution. */
    if (v2 && xx_image_in_range(n, (size_t)s + 14, 26) && d[s + 14] == 0x0C && d[s + 15] == 0x00 && xx_image_rd_u16be(d + s + 16) == 0xFFFE) {
        pict_rect r = pict_rd_rect(d + s + 28);
        if (r.bottom > r.top && r.right > r.left) c.frame = r;
    }
    {
        uint32_t w = (uint32_t)(c.frame.right - c.frame.left), h = (uint32_t)(c.frame.bottom - c.frame.top);
        st = xx_image_check_dimensions(w, h, o);
        if (st != XX_IMAGE_OK) return st;
        c.f = xx_image_add_frame(img, w, h);
        if (!c.f) return XX_IMAGE_ERR_MEMORY;
        memset(c.f->rgba, 0xFF, (size_t)w * h * 4);
    }
    p = (size_t)s + (v2 ? 14 : 12);
    while (p < n && ops++ < PICT_MAX_OPS) {
        uint32_t op;
        long len;
        if (v2) {
            p = (p + 1) & ~(size_t)1;
            if (!xx_image_in_range(n, p, 2)) break;
            op = xx_image_rd_u16be(d + p);
            p += 2;
        } else {
            op = d[p++];
        }
        if (op == 0xFF) break;
        if (op == 0x90 || op == 0x91 || op == 0x98 || op == 0x99 || (v2 && (op == 0x9A || op == 0x9B))) {
            if (!pict_bits(&c, &p, op)) {
                ++c.failed;
                break;
            }
            continue;
        }
        if (v2 && (op == 0x8200 || op == 0x8201)) {
            uint32_t l;
            if (!xx_image_in_range(n, p, 4)) break;
            l = xx_image_rd_u32be(d + p);
            p += 4;
            if (l > n - p) l = (uint32_t)(n - p);
            if (op == 0x8200) pict_quicktime(&c, d + p, l);
            else ++c.failed;
            p += l;
            continue;
        }
        if (!v2 && op == 0x11) {
            p += 1;
            continue;
        }
        len = pict_fixed_len(op);
        if (len >= 0) {
            if (op >= 0x20 && op != 0xA0 && op != 0x0C00 && op < 0x8000) ++c.vector;
            p += (size_t)len;
            continue;
        }
        /* variable-length data */
        if (op == 0x01 || (op >= 0x70 && op <= 0x87)) { /* region / polygon: size word includes itself */
            uint32_t l;
            if (!xx_image_in_range(n, p, 2)) break;
            l = xx_image_rd_u16be(d + p);
            if (l < 2) break;
            p += l;
            if (op != 0x01) ++c.vector;
        } else if (op >= 0x12 && op <= 0x14) { /* pixel patterns */
            uint32_t type;
            if (!xx_image_in_range(n, p, 2)) break;
            type = xx_image_rd_u16be(d + p);
            if (type == 1) {
                /* PixPat with a PixMap: patType(2) pat1Data(8) then pixmap: skip conservatively */
                ++c.failed;
                break;
            }
            p += 10; /* patType + pat1Data */
            if (type == 2) p += 6; /* RGB */
        } else if (op == 0x28) {
            if (!xx_image_in_range(n, p, 5)) break;
            p += 5 + (size_t)d[p + 4];
            ++c.vector;
        } else if (op == 0x29 || op == 0x2A) {
            if (!xx_image_in_range(n, p, 2)) break;
            p += 2 + (size_t)d[p + 1];
            ++c.vector;
        } else if (op == 0x2B) {
            if (!xx_image_in_range(n, p, 3)) break;
            p += 3 + (size_t)d[p + 2];
            ++c.vector;
        } else if ((op >= 0x24 && op <= 0x27) || (op >= 0x2C && op <= 0x2F) || (op >= 0x92 && op <= 0x9F) || (op >= 0xA2 && op <= 0xAF)) {
            if (!xx_image_in_range(n, p, 2)) break;
            p += 2 + (size_t)xx_image_rd_u16be(d + p);
        } else if (op == 0xA1) {
            if (!xx_image_in_range(n, p, 4)) break;
            p += 4 + (size_t)xx_image_rd_u16be(d + p + 2);
        } else if ((op >= 0xD0 && op <= 0xFE) || op >= 0x8100) {
            uint32_t l;
            if (!xx_image_in_range(n, p, 4)) break;
            l = xx_image_rd_u32be(d + p);
            if (l > n - p - 4) break;
            p += 4 + (size_t)l;
        } else {
            ++c.failed; /* unknown opcode: cannot continue */
            break;
        }
    }
    if (c.bitmaps == 0) return c.vector ? XX_IMAGE_ERR_UNSUPPORTED : XX_IMAGE_ERR_CORRUPT; /* vector-only picture */
    img->info.color_model = XX_IMAGE_COLOR_RGB;
    img->info.channels = 3;
    img->info.frame_count = 1;
    XX_IMAGE_SET_STR(img->info.version, v2 ? "2" : "1");
    XX_IMAGE_SET_STR(img->info.compression, "PackBits");
    if (!o->skip_metadata) {
        xx_image_add_prop_uint(img, "PICT", "version", v2 ? 2 : 1);
        xx_image_add_prop_bool(img, "PICT", "512-byte header", s == 512);
        xx_image_add_prop_uint(img, "PICT", "bitmaps drawn", c.bitmaps);
        xx_image_add_prop_uint(img, "PICT", "vector opcodes not rendered", c.vector);
        if (c.failed) xx_image_add_prop_uint(img, "PICT", "opcodes failed", c.failed);
    }
    return XX_IMAGE_OK;
}

const xx_image_codec xx_image_codec_pict = {"pict", "Apple PICT (bitmap opcodes)", "pict;pct;pic", "image/x-pict",
                                            XX_IMAGE_CODEC_LOAD | XX_IMAGE_CODEC_INFO, XX_FILE_TYPE_APPLE_PICT, pict_probe, pict_load, NULL};
