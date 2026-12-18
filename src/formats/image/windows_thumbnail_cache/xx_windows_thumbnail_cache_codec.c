/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Windows thumbnail caches, load only: every embedded BMP / JPEG / PNG
 * thumbnail becomes a frame (decoded by the bmp / jpeg / png codecs).
 *  - thumbcache_*.db (Vista .. Windows 11, "CMMM"): file header (version 20,
 *    21, 26, 28, 30, 31, 32), then "CMMM" entries (size, hash, [v20: 8-byte
 *    extension], identifier size, padding size, data size, [v26+: width,
 *    height], unknown, data and header checksums), identifier, padding, data.
 *    Entry layouts as in the xxfclib reader (libwtcdb documentation).
 *    Checksums are not verified.  Empty entries are skipped.
 *  - Thumbs.db (Windows 98..XP, OLE compound file): every stream except
 *    "Catalog"; the thumbnail follows a small header (u32 header size, ...),
 *    found by its magic within the first 64 bytes.  Streams are read through
 *    the FAT or, below the mini-stream cutoff, the mini FAT.  Directory order.
 * Thumbnails that fail to decode are counted ("thumbnails failed").
 */

#include "xxfclib/formats/image/xx_image_codec.h"

#include <stdlib.h>
#include <string.h>

#define TC_MAX_ENTRIES 1000000U
#define CFB_MAX_DIR 65536U

typedef struct tc_ctx {
    const xx_image_load_options *o;
    xx_image *img;
    uint64_t used;
    uint32_t found, failed;
    bool stop;
    bool full; /* pixel budget used up */
} tc_ctx;

static bool tc_magic(const uint8_t *p, size_t n)
{
    if (n >= 8 && memcmp(p, "\x89PNG\r\n\x1a\n", 8) == 0) return true;
    if (n >= 3 && p[0] == 0xFF && p[1] == 0xD8 && p[2] == 0xFF) return true;
    if (n >= 14 && p[0] == 'B' && p[1] == 'M') return true;
    return false;
}

static void tc_add(tc_ctx *c, const uint8_t *p, size_t n)
{
    const xx_image_codec *codec;
    xx_image inner;
    xx_image_load_options io;
    xx_image_status st;
    if (c->stop || !tc_magic(p, n)) return;
    ++c->found;
    codec = xx_image_codec_find(p[0] == 0x89 ? "png" : p[0] == 0xFF ? "jpeg" : "bmp");
    if (!codec) {
        ++c->failed;
        return;
    }
    io = *c->o;
    io.first_frame_only = true;
    io.skip_metadata = true;
    io.keep_source = false;
    st = xx_image_load_memory(p, n, codec, &io, &inner);
    if (st == XX_IMAGE_OK && inner.frame_count) {
        const xx_image_frame *s = &inner.frames[0];
        if (c->used + (uint64_t)s->width * s->height > xx_image_codec_max_pixels(c->o)) {
            c->full = true;
            c->stop = true;
        } else {
            xx_image_frame *f = xx_image_add_frame(c->img, s->width, s->height);
            if (f) {
                memcpy(f->rgba, s->rgba, (size_t)s->width * s->height * 4);
                c->used += (uint64_t)s->width * s->height;
            } else {
                c->stop = true;
            }
        }
    } else {
        ++c->failed;
    }
    xx_image_free(&inner);
    if (c->o->first_frame_only && c->img->frame_count) c->stop = true;
}

/* ---- thumbcache_*.db ---------------------------------------------------- */

static bool tc_cmmm_layout(uint32_t version, uint32_t *hdr, uint32_t *first_at, uint32_t *fields, uint32_t *entry_size)
{
    if (version == 20 || version == 21 || version == 26) {
        *hdr = 24;
        *first_at = 12;
    } else if (version == 28 || version == 30 || version == 31 || version == 32) {
        *hdr = version == 28 ? 28 : 24;
        *first_at = 16;
    } else {
        return false;
    }
    *fields = version == 20 ? 24 : 16;
    *entry_size = version == 21 ? 48 : 56;
    return true;
}

static void tc_cmmm(const uint8_t *d, size_t n, tc_ctx *c, uint32_t *entries)
{
    uint32_t version = xx_image_rd_u32le(d + 4), hdr, first_at, fields, esz, count = 0;
    size_t pos, end = n;
    if (!tc_cmmm_layout(version, &hdr, &first_at, &fields, &esz) || n < hdr) return;
    pos = xx_image_rd_u32le(d + first_at);
    {
        uint32_t avail = xx_image_rd_u32le(d + first_at + 4);
        if (avail >= hdr && avail < end) end = avail;
    }
    if (pos < hdr) pos = hdr;
    while (pos + esz <= end && !c->stop && count < TC_MAX_ENTRIES) {
        const uint8_t *e = d + pos;
        uint32_t len, ident, pad, size;
        if (memcmp(e, "CMMM", 4) != 0) break;
        len = xx_image_rd_u32le(e + 4);
        ident = xx_image_rd_u32le(e + fields);
        pad = xx_image_rd_u32le(e + fields + 4);
        size = xx_image_rd_u32le(e + fields + 8);
        if (len < esz || len > end - pos) break;
        ++count;
        if (size && (uint64_t)esz + ident + pad + size <= len) tc_add(c, e + esz + ident + pad, size);
        pos += len;
    }
    *entries = count;
}

/* ---- OLE compound file (Thumbs.db) --------------------------------------- */

typedef struct cfb {
    const uint8_t *d;
    size_t n;
    uint32_t shift, mshift, cutoff;
    uint32_t *fat, nfat; /* entries */
    uint32_t *minifat, nminifat;
    uint8_t *ministream;
    size_t ministream_n;
} cfb;

static const uint8_t *cfb_sector(const cfb *f, uint32_t sid)
{
    size_t off = ((size_t)sid + 1) << f->shift;
    if (sid >= 0xFFFFFFFAU || !xx_image_in_range(f->n, off, (size_t)1 << f->shift)) return NULL;
    return f->d + off;
}

/* Reads a FAT chain into a new buffer of up to @p want bytes (0: whole chain). */
static uint8_t *cfb_read(const cfb *f, uint32_t sid, size_t want, size_t *got)
{
    size_t ss = (size_t)1 << f->shift, cap, len = 0;
    uint32_t steps = 0;
    uint8_t *out;
    cap = want ? want : (size_t)f->nfat * ss;
    if (cap > f->n) cap = f->n;
    out = (uint8_t *)malloc(cap ? cap : 1);
    if (!out) return NULL;
    while (sid < 0xFFFFFFFAU && len < cap && steps++ <= f->nfat) {
        const uint8_t *s = cfb_sector(f, sid);
        size_t take;
        if (!s || sid >= f->nfat) break;
        take = cap - len < ss ? cap - len : ss;
        memcpy(out + len, s, take);
        len += take;
        sid = f->fat[sid];
    }
    *got = len;
    return out;
}

static uint8_t *cfb_read_mini(const cfb *f, uint32_t sid, size_t want, size_t *got)
{
    size_t ms = (size_t)1 << f->mshift, len = 0;
    uint32_t steps = 0;
    uint8_t *out = (uint8_t *)malloc(want ? want : 1);
    if (!out) return NULL;
    while (sid < 0xFFFFFFFAU && len < want && steps++ <= f->nminifat) {
        size_t off = (size_t)sid * ms, take = want - len < ms ? want - len : ms;
        if (sid >= f->nminifat || !xx_image_in_range(f->ministream_n, off, take)) break;
        memcpy(out + len, f->ministream + off, take);
        len += take;
        sid = f->minifat[sid];
    }
    *got = len;
    return out;
}

static void tc_cfb(const uint8_t *d, size_t n, tc_ctx *c, uint32_t *entries)
{
    cfb f;
    uint32_t nfatsec, ndifat, difat_sid, first_dir, first_minifat, nminisec;
    uint32_t *sids = NULL, nsids = 0, cap;
    uint8_t *dir = NULL, *tmp;
    size_t dir_n = 0, got;
    memset(&f, 0, sizeof(f));
    f.d = d;
    f.n = n;
    if (n < 512) return;
    f.shift = xx_image_rd_u16le(d + 0x1E);
    f.mshift = xx_image_rd_u16le(d + 0x20);
    if ((f.shift != 9 && f.shift != 12) || f.mshift != 6) return;
    nfatsec = xx_image_rd_u32le(d + 0x2C);
    first_dir = xx_image_rd_u32le(d + 0x30);
    f.cutoff = xx_image_rd_u32le(d + 0x38);
    first_minifat = xx_image_rd_u32le(d + 0x3C);
    nminisec = xx_image_rd_u32le(d + 0x40);
    difat_sid = xx_image_rd_u32le(d + 0x44);
    ndifat = xx_image_rd_u32le(d + 0x48);
    /* FAT sector list: 109 in the header, then the DIFAT chain */
    cap = (uint32_t)((n >> f.shift) + 1);
    if (nfatsec > cap) nfatsec = cap;
    sids = (uint32_t *)malloc(sizeof(uint32_t) * (nfatsec ? nfatsec : 1));
    if (!sids) return;
    for (uint32_t i = 0; i < 109 && nsids < nfatsec; ++i) sids[nsids++] = xx_image_rd_u32le(d + 0x4C + i * 4);
    for (uint32_t k = 0; k < ndifat && nsids < nfatsec && k <= cap; ++k) {
        const uint8_t *s = cfb_sector(&f, difat_sid);
        uint32_t per = (1U << f.shift) / 4 - 1;
        if (!s) break;
        for (uint32_t i = 0; i < per && nsids < nfatsec; ++i) sids[nsids++] = xx_image_rd_u32le(s + i * 4);
        difat_sid = xx_image_rd_u32le(s + per * 4);
    }
    f.nfat = nsids * ((1U << f.shift) / 4);
    f.fat = (uint32_t *)malloc(sizeof(uint32_t) * (f.nfat ? f.nfat : 1));
    if (!f.fat) goto done;
    for (uint32_t i = 0; i < nsids; ++i) {
        const uint8_t *s = cfb_sector(&f, sids[i]);
        uint32_t per = (1U << f.shift) / 4;
        for (uint32_t k = 0; k < per; ++k) f.fat[i * per + k] = s ? xx_image_rd_u32le(s + k * 4) : 0xFFFFFFFEU;
    }
    dir = cfb_read(&f, first_dir, 0, &dir_n);
    if (!dir || dir_n < 128) goto done;
    /* mini FAT and mini stream (root entry) */
    if (nminisec && first_minifat < 0xFFFFFFFAU) {
        size_t mf_bytes = (size_t)nminisec << f.shift;
        if (mf_bytes > n) mf_bytes = n;
        tmp = cfb_read(&f, first_minifat, mf_bytes, &got);
        if (tmp) {
            f.nminifat = (uint32_t)(got / 4);
            f.minifat = (uint32_t *)malloc(sizeof(uint32_t) * (f.nminifat ? f.nminifat : 1));
            if (f.minifat)
                for (uint32_t k = 0; k < f.nminifat; ++k) f.minifat[k] = xx_image_rd_u32le(tmp + k * 4);
            free(tmp);
        }
        {
            uint32_t root_start = xx_image_rd_u32le(dir + 116);
            size_t root_size = xx_image_rd_u32le(dir + 120);
            if (root_size > n) root_size = n;
            f.ministream = cfb_read(&f, root_start, root_size, &f.ministream_n);
        }
    }
    for (size_t e = 0; e + 128 <= dir_n && e / 128 < CFB_MAX_DIR && !c->stop; e += 128) {
        const uint8_t *de = dir + e;
        uint32_t namelen = xx_image_rd_u16le(de + 64), start = xx_image_rd_u32le(de + 116);
        size_t size = xx_image_rd_u32le(de + 120);
        uint8_t *s;
        static const uint16_t catalog[] = {'C', 'a', 't', 'a', 'l', 'o', 'g', 0};
        bool is_catalog = namelen == 16;
        if (de[66] != 2) continue; /* streams only */
        ++*entries;
        for (int k = 0; k < 8 && is_catalog; ++k)
            if (xx_image_rd_u16le(de + k * 2) != catalog[k]) is_catalog = false;
        if (is_catalog || size == 0 || size > n) continue;
        got = 0;
        s = size < f.cutoff ? cfb_read_mini(&f, start, size, &got) : cfb_read(&f, start, size, &got);
        if (!s) break;
        for (size_t k = 0; k < 64 && k < got; ++k) {
            if (tc_magic(s + k, got - k)) {
                tc_add(c, s + k, got - k);
                break;
            }
        }
        free(s);
    }
done:
    free(sids);
    free(f.fat);
    free(f.minifat);
    free(f.ministream);
    free(dir);
}

static int tc_probe(const uint8_t *d, size_t n)
{
    uint32_t hdr, first_at, fields, esz;
    if (n >= 24 && memcmp(d, "CMMM", 4) == 0 && tc_cmmm_layout(xx_image_rd_u32le(d + 4), &hdr, &first_at, &fields, &esz)) return 100;
    return 0; /* Thumbs.db is a generic OLE file: loaded by extension only */
}

static xx_image_status tc_load(const uint8_t *d, size_t n, const xx_image_load_options *o, xx_image *img)
{
    tc_ctx c;
    uint32_t entries = 0;
    bool ole = n >= 512 && memcmp(d, "\xD0\xCF\x11\xE0\xA1\xB1\x1A\xE1", 8) == 0;
    memset(&c, 0, sizeof(c));
    c.o = o;
    c.img = img;
    if (tc_probe(d, n)) tc_cmmm(d, n, &c, &entries);
    else if (ole) tc_cfb(d, n, &c, &entries);
    else return XX_IMAGE_ERR_FORMAT;
    if (img->frame_count == 0) {
        if (c.full) return XX_IMAGE_ERR_LIMIT;
        return c.found ? XX_IMAGE_ERR_CORRUPT : XX_IMAGE_ERR_UNSUPPORTED; /* no thumbnails */
    }
    img->info.color_model = XX_IMAGE_COLOR_MULTI;
    img->info.channels = 4;
    img->info.frame_count = (uint32_t)img->frame_count;
    XX_IMAGE_SET_STR(img->info.compression, "embedded BMP/JPEG/PNG");
    if (!o->skip_metadata) {
        xx_image_add_prop_text(img, "ThumbCache", "container", ole ? "Thumbs.db (OLE)" : "thumbcache (CMMM)");
        if (!ole) xx_image_add_prop_uint(img, "ThumbCache", "version", xx_image_rd_u32le(d + 4));
        xx_image_add_prop_uint(img, "ThumbCache", "entries", entries);
        xx_image_add_prop_uint(img, "ThumbCache", "thumbnails", c.found);
        if (c.failed) xx_image_add_prop_uint(img, "ThumbCache", "thumbnails failed", c.failed);
    }
    return XX_IMAGE_OK;
}

const xx_image_codec xx_image_codec_thumbcache = {"thumbcache", "Windows Thumbnail Cache", "thumbcache;db", "",
                                                  XX_IMAGE_CODEC_LOAD | XX_IMAGE_CODEC_MULTIFRAME | XX_IMAGE_CODEC_INFO,
                                                  XX_FILE_TYPE_WINDOWS_THUMBNAIL_CACHE, tc_probe, tc_load, NULL};
