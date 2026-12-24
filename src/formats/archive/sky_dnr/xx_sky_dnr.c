/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Beneath a Steel Sky (Revolution, 1994; freeware CD release 1.2): the
 * sky.dnr directory and the sky.dsk data file it describes.
 *
 *   sky.dnr  u32 count, then count 8-byte little-endian entries:
 *              u16 file number (unique, not sorted)
 *              u24 offset; bit 23 set: offset = (offset & 0x7FFFFF) << 4
 *              u24 size & flags; size = value & 0x3FFFFF,
 *                  bit 22: the loader drops the 22-byte header,
 *                  bit 23: stored ("not compressible")
 *            the file is exactly 4 + 8 * count bytes.
 *   sky.dsk  the entries back to back (16-byte aligned), no header.
 *
 * An entry that is not flagged stored and whose 22-byte DataFileHeader has
 * flag bit 7 set and "RNC" 01 at +22 is an RNC ProPack method 1 stream; the
 * member is the header + the unpacked data (only the unpacked data with size
 * bit 22), as the game's loader (ScummVM Disk::loadFile) returns it. The
 * header also records the loader's output size, ((flag & 0xFF00) << 8) | u16
 * at +12 (the 22 header bytes included unless size bit 22 drops them); it
 * must agree with the RNC header (all 4,764 RNC entries of the CD release do).
 * Every other entry is given as stored.
 *
 * The reader opens from either file: on sky.dsk it reads <base>.dnr from the
 * same folder, on sky.dnr it opens <base>.dsk. The pair is accepted only if
 * every entry lies inside the .dsk, no two entries overlap, file numbers are
 * unique and the furthest entry ends exactly at the end of the .dsk.
 * Members are "<nr >> 11>/<nr>.bin" (the game groups files by nr >> 11).
 */
#include "xxfclib/formats/archive/sky_dnr/xx_sky_dnr.h"
#include "../../xx_legacy_archive.h"
#include "../../xx_format_io_helpers.h"
#include "xxfclib/formats/archive/rnc/xx_rnc.h"
#include "xxfclib/io/xx_io.h"
#include "xxfclib/rt/xx_rt.h"
#include <string.h>

#define SKY_HEADER 22U
#define SKY_RNC_HEADER 18U
#define SKY_MAX_COUNT 65536U
#define SKY_SIZE_MASK 0x3FFFFFU
#define SKY_FLAG_NOHDR 0x400000U
#define SKY_FLAG_STORED 0x800000U
#define SKY_METHOD_RNC 1U

typedef struct sky_shared {
    xx_io_device *dsk; /* NULL: read through the format's own device */
    bool owned;
    size_t refs;
} sky_shared;
typedef struct sky_item {
    sky_shared *shared;
    int64_t offset;
    uint32_t size;    /* bytes in the .dsk */
    uint64_t output;  /* member size */
    bool rnc, nohdr, size_ok;
} sky_item;
typedef struct sky_span {
    uint64_t at, end;
} sky_span;

static void sky_release(sky_shared *s)
{
    if (s && --s->refs == 0) {
        if (s->owned && s->dsk) xx_io_close(s->dsk);
        xx_mem_free(s);
    }
}
static void sky_free_item(void *p)
{
    sky_item *it = (sky_item *)p;
    if (it) {
        sky_release(it->shared);
        xx_mem_free(it);
    }
}
static char sky_lower(char c)
{
    return c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c;
}
/* 'k' for "...dsk", 'r' for "...dnr", 0 otherwise. */
static char sky_kind(const char *path)
{
    size_t n = path ? strlen(path) : 0;
    const char *e;
    if (n < 5U) return 0;
    e = path + n - 4U;
    if (e[0] != '.' || e[-1] == '/' || e[-1] == '\\') return 0;
    if (sky_lower(e[1]) == 'd' && sky_lower(e[2]) == 's' && sky_lower(e[3]) == 'k') return 'k';
    if (sky_lower(e[1]) == 'd' && sky_lower(e[2]) == 'n' && sky_lower(e[3]) == 'r') return 'r';
    return 0;
}
/* The companion file of path (same folder and base name, the other
 * extension in lower, upper or the opened file's case), or NULL. */
static xx_io_device *sky_open_companion(const char *path, char kind)
{
    const char *exts[3];
    size_t n = strlen(path), i;
    char *name = (char *)xx_mem_alloc(n + 1U);
    xx_io_device *d = NULL;
    char mixed[4];
    if (!name) return NULL;
    exts[0] = kind == 'k' ? "dnr" : "dsk";
    exts[1] = kind == 'k' ? "DNR" : "DSK";
    /* keep the opened extension's letter case per position */
    for (i = 0; i < 3U; ++i) {
        char c = exts[0][i];
        mixed[i] = (path[n - 3U + i] >= 'A' && path[n - 3U + i] <= 'Z') ? (char)(c - 'a' + 'A') : c;
    }
    mixed[3] = 0;
    exts[2] = mixed;
    for (i = 0; i < 3U && !d; ++i) {
        memcpy(name, path, n - 3U);
        memcpy(name + n - 3U, exts[i], 4U);
        if (xx_io_file_exists_a(name)) d = xx_io_file_open(name, "rb");
    }
    xx_mem_free(name);
    return d;
}
static bool sky_count_ok(int64_t dnr_size, uint32_t count)
{
    return count >= 1U && count <= SKY_MAX_COUNT && dnr_size == 4 + 8 * (int64_t)count;
}
bool xx_sky_dnr_candidate(xx_io_device *device, const uint8_t *prefix, size_t prefix_size, int64_t size)
{
    const char *path = device ? xx_io_source_path(device) : NULL;
    char kind = sky_kind(path);
    if (kind == 'r') return prefix && prefix_size >= 4U && sky_count_ok(size, xx_data_get_u32(prefix, 4, 0, false));
    return kind == 'k' && size > 0;
}
static int sky_span_cmp(const void *a, const void *b)
{
    const sky_span *x = (const sky_span *)a, *y = (const sky_span *)b;
    if (x->at != y->at) return x->at < y->at ? -1 : 1;
    return x->end < y->end ? -1 : (x->end > y->end ? 1 : 0);
}
static bool sky_read(xx_io_device *d, int64_t at, void *p, size_t n)
{
    return xx_io_read_at(d, at, p, n);
}
static bool sky_read_all(Abstractformat *f, pm_member *m, xx_io_device *output, xx_pd_struct *pd)
{
    sky_item *it = (sky_item *)m->context;
    xx_io_device *dsk = it->shared->dsk ? it->shared->dsk : f->device;
    uint8_t *raw = (uint8_t *)xx_mem_alloc(it->size ? it->size : 1U), *plain = NULL;
    const uint8_t *data = raw;
    uint64_t plain_n = 0, used = 0, n = it->size;
    bool ok = false;
    if (!raw || !sky_read(dsk, it->offset, raw, it->size) || (pd && xx_pd_is_stopped(pd))) goto done;
    if (it->rnc) {
        if (!it->size_ok) {
            xx_pd_set_error(pd, 1, "Steel Sky entry: the header size does not match the RNC stream");
            goto done;
        }
        if (!xx_rnc_unpack_memory(raw + SKY_HEADER, it->size - SKY_HEADER, &plain, &plain_n, &used, pd)) {
            xx_pd_set_error(pd, 1, "Steel Sky entry: RNC stream does not decode (CRC mismatch)");
            goto done;
        }
        if (!it->nohdr && output && !xx_format_write_all(output, raw, SKY_HEADER, pd)) goto done;
        data = plain;
        n = plain_n;
    }
    ok = !output || xx_format_write_all(output, data, (size_t)n, pd);
    if (pd && xx_pd_is_stopped(pd)) ok = false;
done:
    xx_mem_free(plain);
    xx_mem_free(raw);
    return ok;
}
static bool pm_parse(Abstractformat *f, pm_stream *s, xx_pd_struct *pd)
{
    xx_legacy_archive_info *r = (xx_legacy_archive_info *)f;
    const char *path = f->device ? xx_io_source_path(f->device) : NULL;
    char kind = sky_kind(path);
    xx_io_device *other = NULL, *dnr_dev, *dsk_dev;
    sky_shared *shared = NULL;
    uint8_t *dir = NULL, *seen = NULL;
    sky_span *spans = NULL;
    uint8_t head[4];
    uint32_t count, i;
    int64_t dnr_size, dsk_size;
    uint64_t furthest = 0;
    bool ok = false;
    r->number_of_records = 0;
    if (!kind || f->base_address != 0) return false;
    if (kind == 'r') {
        dnr_size = pm_available(f);
        if (dnr_size < 12 || !pm_read(f, 0, head, 4) || !sky_count_ok(dnr_size, xx_data_get_u32(head, 4, 0, false))) return false;
    }
    other = sky_open_companion(path, kind);
    if (!other) return false;
    dnr_dev = kind == 'r' ? f->device : other;
    dsk_dev = kind == 'r' ? other : f->device;
    dnr_size = xx_io_total_size(dnr_dev);
    dsk_size = xx_io_total_size(dsk_dev);
    if (dnr_size < 12 || dsk_size <= 0 || !sky_read(dnr_dev, 0, head, 4)) goto done;
    count = xx_data_get_u32(head, 4, 0, false);
    if (!sky_count_ok(dnr_size, count)) goto done;
    shared = (sky_shared *)xx_mem_alloc(sizeof(*shared));
    if (!shared) goto done;
    shared->dsk = kind == 'r' ? other : NULL;
    shared->owned = kind == 'r';
    shared->refs = 1U;
    if (kind == 'r') other = NULL; /* owned by shared now */
    dir = (uint8_t *)xx_mem_alloc((size_t)count * 8U);
    spans = (sky_span *)xx_mem_alloc((size_t)count * sizeof(*spans));
    seen = (uint8_t *)xx_mem_alloc(65536U);
    if (!dir || !spans || !seen || !sky_read(dnr_dev, 4, dir, (size_t)count * 8U)) goto done;
    xx_mem_zero(seen, 65536U);
    /* Directory checks before any data is read. */
    for (i = 0; i < count; ++i) {
        const uint8_t *e = dir + (size_t)i * 8U;
        uint32_t nr = xx_data_get_u16(e, 2, 0, false);
        uint32_t off = e[2] | ((uint32_t)e[3] << 8) | ((uint32_t)e[4] << 16);
        uint32_t fl = e[5] | ((uint32_t)e[6] << 8) | ((uint32_t)e[7] << 16);
        uint64_t at = (off & 0x800000U) ? (uint64_t)(off & 0x7FFFFFU) << 4 : off;
        uint64_t size = fl & SKY_SIZE_MASK;
        if (seen[nr] || at > (uint64_t)dsk_size || size > (uint64_t)dsk_size - at) goto done;
        seen[nr] = 1U;
        spans[i].at = at;
        spans[i].end = at + size;
        if (spans[i].end > furthest) furthest = spans[i].end;
    }
    if (furthest != (uint64_t)dsk_size) goto done;
    xx_rt_qsort(spans, count, sizeof(*spans), sky_span_cmp);
    furthest = 0;
    for (i = 0; i < count; ++i) {
        if (spans[i].end == spans[i].at) continue; /* empty entries cannot overlap */
        if (spans[i].at < furthest) goto done;
        furthest = spans[i].end;
    }
    /* Members, in directory order. */
    for (i = 0; i < count; ++i) {
        const uint8_t *e = dir + (size_t)i * 8U;
        uint32_t nr = xx_data_get_u16(e, 2, 0, false);
        uint32_t off = e[2] | ((uint32_t)e[3] << 8) | ((uint32_t)e[4] << 16);
        uint32_t fl = e[5] | ((uint32_t)e[6] << 8) | ((uint32_t)e[7] << 16);
        uint8_t h[SKY_HEADER + SKY_RNC_HEADER];
        sky_item *it;
        pm_member *m;
        char name[32];
        if (pd && xx_pd_is_stopped(pd)) goto done;
        it = (sky_item *)xx_mem_alloc(sizeof(*it));
        if (!it) goto done;
        xx_mem_zero(it, sizeof(*it));
        it->offset = (off & 0x800000U) ? (int64_t)(off & 0x7FFFFFU) << 4 : (int64_t)off;
        it->size = fl & SKY_SIZE_MASK;
        it->output = it->size;
        it->nohdr = (fl & SKY_FLAG_NOHDR) != 0;
        if (!(fl & SKY_FLAG_STORED) && it->size >= sizeof(h)) {
            if (!sky_read(dsk_dev, it->offset, h, sizeof(h))) {
                xx_mem_free(it);
                goto done;
            }
            if ((h[0] & 0x80U) && h[22] == 'R' && h[23] == 'N' && h[24] == 'C' && h[25] == 1U) {
                uint32_t flag = xx_data_get_u16(h, 2, 0, false);
                uint64_t want = ((uint64_t)(flag & 0xFF00U) << 8) | xx_data_get_u16(h + 12, 2, 0, false);
                uint64_t unpacked = xx_data_get_u32(h + 26, 4, 0, true);
                it->rnc = true;
                it->output = (it->nohdr ? 0U : SKY_HEADER) + unpacked;
                it->size_ok = want == it->output; /* the loader's size: header included unless dropped */
            }
        }
        xx_rt_snprintf(name, sizeof(name), "%u/%u.bin", (unsigned)(nr >> 11), (unsigned)nr);
        if (!pm_add(f, s, name, 0, 0)) {
            xx_mem_free(it);
            goto done;
        }
        m = &s->items[s->count - 1U];
        xx_rt_snprintf(m->name, sizeof(m->name), "%s", name);
        m->offset = it->offset;
        m->packed_size = it->size;
        m->size = (int64_t)it->output;
        m->compression_method = it->rnc ? SKY_METHOD_RNC : 0U;
        it->shared = shared;
        ++shared->refs;
        m->context = it;
        m->free_context = sky_free_item;
        m->read_all = sky_read_all;
    }
    s->size = pm_available(f);
    r->number_of_records = s->count;
    ok = true;
done:
    if (other) xx_io_close(other);
    sky_release(shared);
    xx_mem_free(seen);
    xx_mem_free(spans);
    xx_mem_free(dir);
    return ok;
}
AC_DEFINE(sky_dnr, XX_FILE_TYPE_SKY_DNR, "dsk")
