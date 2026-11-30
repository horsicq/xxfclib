/* Copyright (c) 2026 hors. SPDX-License-Identifier: MIT
 * Bounded PE resource payloads. No executable mapping or payload execution.
 * Detection reads tables, ZIP directories and codec headers/trailers only.
 * Decoding is deferred; output is checked in memory before any bytes are sent.
 */
#ifndef XX_PE_EMBEDDED_H
#define XX_PE_EMBEDDED_H
#include "xx_executable_carrier.h"
#include "xxfclib/codepages/xx_codepage.h"

#define EP_ZIP 1U
#define EP_GZIP 2U
#define EP_SZDD 4U
#define EP_NEW_ONLY 8U
#define EP_PACKED UINT32_C(134217728)
#define EP_RAW UINT32_C(268435456)

typedef struct ep_section { uint32_t rva, raw, size; } ep_section;
typedef struct ep_image {
    Abstractformat *f;
    ep_section sections[96];
    unsigned count, budget, serial, kinds, wanted;
    bool legacy_reachable;
    int64_t root;
    uint32_t root_size;
    pm_stream *stream;
    xx_pd_struct *pd;
} ep_image;
typedef struct ep_codec {
    int64_t at;
    uint32_t packed, raw, crc;
    unsigned method; /* 0 stored, 8 raw DEFLATE, 14 SZDD LZSS */
} ep_codec;

static uint16_t ep_u16(const uint8_t *p) { return xx_data_get_u16(p, 2, 0, false); }
static uint32_t ep_u32(const uint8_t *p) { return xx_data_get_u32(p, 4, 0, false); }
static bool ep_map(ep_image *image, uint32_t rva, uint32_t n, int64_t *at)
{
    unsigned i;
    for (i = 0; i < image->count; ++i) {
        const ep_section *s = &image->sections[i];
        if (rva >= s->rva && (uint64_t)rva - s->rva <= s->size && n <= s->size - (rva - s->rva)) {
            *at = (int64_t)s->raw + rva - s->rva;
            return true;
        }
    }
    return false;
}
/* SizeOfHeaders is advisory here: packed launchers sometimes overstate it.
 * Physical section extents must still be bounded, disjoint and after tables. */
static bool ep_image_open(ep_image *image, Abstractformat *f, xx_pd_struct *pd)
{
    uint8_t h[64], row[40], d[24];
    uint32_t pe, table, dd, rva;
    uint16_t optional, magic;
    unsigned i, j;
    int64_t limit = pm_available(f);
    xx_mem_zero(image, sizeof(*image));
    image->f = f; image->pd = pd; image->budget = 4096;
    if (limit < 64 || !pm_read(f, 0, h, 64) || xx_rt_memcmp(h, "MZ", 2)) return false;
    pe = ep_u32(h + 60);
    if (pe < 64 || pe > 1048576 || !pm_read(f, pe, h, 24) || xx_rt_memcmp(h, "PE\0\0", 4)) return false;
    image->count = ep_u16(h + 6); optional = ep_u16(h + 20);
    if (!image->count || image->count > 96 || optional < 96 || optional > 4096 || !pm_read(f, (int64_t)pe + 24, h, 64)) return false;
    magic = ep_u16(h);
    if (magic != 0x10b && magic != 0x20b) return false;
    table = pe + 24 + optional;
    if (!carrier_range(limit, table, (uint64_t)image->count * 40)) return false;
    for (i = 0; i < image->count; ++i) {
        ep_section *s = &image->sections[i];
        if (carrier_stop(pd) || !pm_read(f, table + (int64_t)i * 40, row, 40)) return false;
        s->rva = ep_u32(row + 12); s->raw = ep_u32(row + 20); s->size = ep_u32(row + 16);
        if (!s->size) continue;
        if (s->raw < table + image->count * 40 || !carrier_range(limit, s->raw, s->size) || (uint64_t)s->rva + s->size > UINT32_MAX) return false;
        for (j = 0; j < i; ++j) {
            const ep_section *t = &image->sections[j];
            if (t->size && ((s->raw < (uint64_t)t->raw + t->size && t->raw < (uint64_t)s->raw + s->size) ||
                            (s->rva < (uint64_t)t->rva + t->size && t->rva < (uint64_t)s->rva + s->size))) return false;
        }
    }
    dd = magic == 0x20b ? 112U : 96U;
    if (optional < dd + 24 || !pm_read(f, (int64_t)pe + 24 + dd - 4, d, 4) || ep_u32(d) < 3) return true;
    if (!pm_read(f, (int64_t)pe + 24 + dd + 16, d, 8)) return false;
    rva = ep_u32(d); image->root_size = ep_u32(d + 4);
    if (!rva || !image->root_size) { image->root_size = 0; return true; }
    return image->root_size <= EP_PACKED && ep_map(image, rva, image->root_size, &image->root);
}
static bool ep_table_read(ep_image *image, uint32_t relative, void *out, size_t n)
{
    return relative <= image->root_size && n <= image->root_size - relative && pm_read(image->f, image->root + relative, out, n);
}
static bool ep_write(xx_io_device *dest, const uint8_t *p, size_t n, xx_pd_struct *pd)
{
    size_t at = 0;
    if (!dest) return !carrier_stop(pd);
    while (at < n) {
        size_t part = n - at > 65536 ? 65536 : n - at;
        ssize_t done;
        if (carrier_stop(pd) || (done = xx_io_write(dest, p + at, part)) <= 0 || (size_t)done > part) return false;
        at += (size_t)done;
    }
    return !carrier_stop(pd);
}
static bool ep_lzss(const uint8_t *input, size_t n, uint8_t *output, size_t raw, xx_pd_struct *pd)
{
    uint8_t window[4096];
    size_t p = 0, out = 0;
    unsigned wp = 4080;
    xx_rt_memset(window, 32, sizeof(window));
    while (out < raw) {
        unsigned bit, flags;
        if (carrier_stop(pd) || p == n) return false;
        flags = input[p++];
        for (bit = 0; bit < 8 && out < raw; ++bit) {
            if (flags & (1U << bit)) {
                if (p == n) return false;
                output[out++] = window[wp] = input[p++]; wp = (wp + 1) & 4095U;
            } else {
                unsigned rp, length;
                if (n - p < 2) return false;
                rp = input[p] | ((unsigned)(input[p + 1] & 240) << 4); length = (input[p + 1] & 15) + 3; p += 2;
                if (length > raw - out) return false;
                while (length--) {
                    output[out++] = window[wp] = window[rp];
                    rp = (rp + 1) & 4095U; wp = (wp + 1) & 4095U;
                }
            }
        }
    }
    return p == n && !carrier_stop(pd);
}
static bool ep_read_all(Abstractformat *f, pm_member *member, xx_io_device *dest, xx_pd_struct *pd)
{
    const ep_codec *c = (const ep_codec *)member->context;
    const xx_var *v;
    uint8_t *input = NULL, *output = NULL;
    xx_io_device *memory = NULL;
    size_t consumed = 0;
    bool ok = false;
    uint64_t need;
    if (!c || carrier_stop(pd) || c->packed > EP_PACKED || c->raw > EP_RAW) return false;
    need = (uint64_t)c->packed + c->raw + 2;
    v = xx_format_resolve_extra_parameter(f, NULL, XX_META_ID_OPT_MEMORY_LIMIT);
    if (v && need > xx_var_get_u64(v)) return false;
    input = (uint8_t *)xx_mem_alloc(c->packed ? c->packed : 1);
    output = (uint8_t *)xx_mem_alloc(c->raw ? c->raw : 1);
    if (!input || !output || !pm_read(f, c->at, input, c->packed)) goto done;
    if (c->method == 0) {
        if (c->packed != c->raw) goto done;
        xx_rt_memcpy(output, input, c->raw);
    } else if (c->method == 8) {
        memory = xx_io_mem_open(output, c->raw ? c->raw : 1);
        if (!memory || !xx_deflate_unpack_memory_to_device_ex(input, c->packed, memory, &consumed, false, pd) || consumed != c->packed ||
            xx_io_tell(memory) != c->raw) goto done;
    } else if (c->method == 14) {
        if (!ep_lzss(input, c->packed, output, c->raw, pd)) goto done;
    } else goto done;
    if (c->method != 14 && !executable_carrier_crc_checked(output, c->raw, c->crc, pd)) goto done;
    ok = ep_write(dest, output, c->raw, pd);
done:
    if (memory) xx_io_close(memory);
    xx_mem_free(output); xx_mem_free(input);
    if (!ok && !carrier_stop(pd)) xx_pd_set_error(pd, XXFC_ERR_GENERIC, "Embedded member size, checksum or stream validation failed");
    return ok;
}
static bool ep_add(ep_image *image, const ep_codec *codec, const char *name, unsigned serial)
{
    pm_member *m;
    ep_codec *owned;
    char prefix[48];
    if (!pm_add(image->f, image->stream, "payload.bin", codec->at, codec->packed)) return false;
    m = &image->stream->items[image->stream->count - 1];
    owned = (ep_codec *)xx_mem_alloc(sizeof(*owned));
    if (!owned) return false;
    *owned = *codec; m->context = owned; m->free_context = xx_mem_free; m->read_all = ep_read_all;
    m->size = codec->raw; m->compression_method = (uint16_t)codec->method;
    xx_rt_snprintf(prefix, sizeof(prefix), "resource-%u/", serial);
    m->display_name = xx_str_concat(prefix, name);
    return m->display_name != NULL;
}
static bool ep_gzip(ep_image *image, int64_t at, uint32_t n, unsigned serial)
{
    uint8_t h[10], t[8], x[2];
    uint32_t p = 10;
    unsigned j;
    ep_codec c;
    if (n < 18 || n > EP_PACKED || !pm_read(image->f, at, h, 10) || xx_rt_memcmp(h, "\37\213\10", 3) || h[3] & 224) return false;
    if (h[3] & 4) {
        uint16_t extra;
        if (p > n - 10 || !pm_read(image->f, at + p, x, 2)) return false;
        extra = ep_u16(x); p += 2;
        if (extra > n - 8 - p) return false;
        p += extra;
    }
    for (j = 0; j < 2; ++j) if (h[3] & (8U << j)) {
        unsigned length = 0;
        do {
            if (p >= n - 8 || ++length > 4096 || !pm_read(image->f, at + p++, x, 1)) return false;
        } while (x[0]);
    }
    if (h[3] & 2) {
        uint8_t *header;
        bool valid;
        if (p > n - 10 || !pm_read(image->f, at + p, x, 2)) return false;
        header = (uint8_t *)xx_mem_alloc(p);
        if (!header) return false;
        valid = pm_read(image->f, at, header, p) && (executable_carrier_crc(header, p) & 65535U) == ep_u16(x);
        xx_mem_free(header);
        if (!valid) return false;
        p += 2;
    }
    if (p >= n - 8 || !pm_read(image->f, at + n - 8, t, 8)) return false;
    c.at = at + p; c.packed = n - p - 8; c.raw = ep_u32(t + 4); c.crc = ep_u32(t); c.method = 8;
    if (c.raw > EP_RAW) return false;
    return ep_add(image, &c, "payload.bin", serial);
}
static bool ep_zip_name(Abstractformat *f, int64_t at, uint16_t n, uint16_t flags, char **out)
{
    uint8_t bytes[4097];
    wchar_t wide[4097];
    size_t i, segment = 0;
    if (!n || n > 4096 || !pm_read(f, at, bytes, n)) return false;
    bytes[n] = 0;
    if (bytes[0] == '/' || bytes[0] == '\\') return false;
    for (i = 0; i <= n; ++i) {
        unsigned c = bytes[i];
        if (i < n && (!c || c < 32 || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|')) return false;
        if (!c || c == '/' || c == '\\') {
            size_t length = i - segment;
            if ((!length && i != n) || (length == 1 && bytes[segment] == '.') || (length == 2 && bytes[segment] == '.' && bytes[segment + 1] == '.')) return false;
            segment = i + 1;
        }
        if (c == '\\') bytes[i] = '/';
    }
    if (flags & 0x800U) *out = xx_str_dup((const char *)bytes);
    else {
        for (i = 0; i <= n; ++i) wide[i] = (wchar_t)xx_codepage_decode_byte(xx_codepage_by_number(437), bytes[i], 0xfffd);
        *out = xx_str_unicode_to_utf8(wide);
    }
    return *out != NULL;
}
static bool ep_zip(ep_image *image, int64_t at, uint32_t n, unsigned serial)
{
    uint8_t end[22], cd[46], local[30];
    int64_t eocd = at + n - 22, directory, cp;
    uint16_t count, i;
    if (n < 22 || n > EP_PACKED || !pm_read(image->f, eocd, end, 22)) return false;
    /* A comment is located with a bounded tail search by carrier_zip. Resource
     * payloads accepted here currently require an unambiguous zero-comment end. */
    if (xx_rt_memcmp(end, "PK\5\6", 4) || ep_u16(end + 20) || ep_u16(end + 4) || ep_u16(end + 6) ||
        !(count = ep_u16(end + 10)) || count > 4096 || count != ep_u16(end + 8) || ep_u32(end + 12) > n - 22) return false;
    directory = eocd - ep_u32(end + 12);
    if (directory - at != ep_u32(end + 16) || !carrier_zip(image->f, at, at + n, image->pd)) return false;
    cp = directory;
    for (i = 0; i < count; ++i) {
        uint16_t fn, ex, comment, flags;
        int64_t lp;
        ep_codec c;
        char *name = NULL;
        bool folder, ok;
        if (carrier_stop(image->pd) || cp > eocd - 46 || !pm_read(image->f, cp, cd, 46)) return false;
        fn = ep_u16(cd + 28); ex = ep_u16(cd + 30); comment = ep_u16(cd + 32); flags = ep_u16(cd + 8);
        c.method = ep_u16(cd + 10); c.packed = ep_u32(cd + 20); c.raw = ep_u32(cd + 24); c.crc = ep_u32(cd + 16);
        if ((flags & ~0x080eU) || (c.method != 0 && c.method != 8) || c.packed > EP_PACKED || c.raw > EP_RAW) return false;
        lp = at + ep_u32(cd + 42);
        if (!pm_read(image->f, lp, local, 30) || !ep_zip_name(image->f, cp + 46, fn, flags, &name)) return false;
        c.at = lp + 30 + ep_u16(local + 26) + ep_u16(local + 28);
        folder = name[xx_rt_strlen(name) - 1] == '/' || (ep_u32(cd + 38) & 16U) != 0;
        ok = folder || ep_add(image, &c, name, serial);
        xx_str_free(name);
        if (!ok) return false;
        cp += 46 + (int64_t)fn + ex + comment;
    }
    return cp == eocd;
}
static bool ep_leaf(ep_image *image, int64_t at, uint32_t n)
{
    uint8_t h[14];
    unsigned kind = 0, serial = ++image->serial;
    if (n < 4) return true;
    if (!pm_read(image->f, at, h, n < 14 ? n : 14)) return false;
    if (!xx_rt_memcmp(h, "PK\3\4", 4)) kind = EP_ZIP;
    else if (n >= 18 && !xx_rt_memcmp(h, "\37\213\10", 3)) kind = EP_GZIP;
    else if (n >= 14 && !xx_rt_memcmp(h, "SZDD\210\360\47\63", 8) && h[8] == 'A') kind = EP_SZDD;
    if (!kind) return true;
    image->kinds |= kind;
    /* Leave an old scan-reachable stream to the established parser. This
     * preflight bypasses its large trial read only for new placements/sizes. */
    if (at < 16777280 && kind == EP_SZDD) image->legacy_reachable = true;
    if (at < 16777280 && kind == EP_GZIP && n <= 33554432) {
        uint8_t trailer_size[4];
        if (!pm_read(image->f, at + n - 4, trailer_size, 4)) return false;
        if (ep_u32(trailer_size) <= 67108864) image->legacy_reachable = true;
    }
    if (!(image->wanted & kind)) return true;
    if (kind == EP_ZIP) return ep_zip(image, at, n, serial);
    if (kind == EP_GZIP) return ep_gzip(image, at, n, serial);
    {
        ep_codec c;
        c.at = at + 14; c.packed = n - 14; c.raw = ep_u32(h + 10); c.crc = 0; c.method = 14;
        return c.raw && c.raw <= EP_RAW && n <= EP_PACKED && ep_add(image, &c, "payload.exe", serial);
    }
}
static bool ep_walk(ep_image *image, uint32_t relative, unsigned depth, uint32_t ancestors[3])
{
    uint8_t h[16], item[8];
    unsigned n, i, j;
    if (depth >= 3 || !ep_table_read(image, relative, h, 16)) return false;
    for (j = 0; j < depth; ++j) if (relative == ancestors[j]) return false;
    ancestors[depth] = relative;
    n = ep_u16(h + 12) + ep_u16(h + 14);
    if (relative > image->root_size - 16 || (uint64_t)n * 8 > image->root_size - relative - 16) return false;
    for (i = 0; i < n; ++i) {
        uint32_t key, target;
        if (carrier_stop(image->pd) || !image->budget-- || !ep_table_read(image, relative + 16 + i * 8, item, 8)) return false;
        key = ep_u32(item); target = ep_u32(item + 4);
        if (key & UINT32_C(0x80000000)) {
            uint32_t name = key & UINT32_C(0x7fffffff);
            if (!ep_table_read(image, name, h, 2) || name > image->root_size - 2 || (uint64_t)ep_u16(h) * 2 > image->root_size - name - 2) return false;
        }
        if (target & UINT32_C(0x80000000)) {
            if (!ep_walk(image, target & UINT32_C(0x7fffffff), depth + 1, ancestors)) return false;
        } else {
            int64_t at;
            uint32_t size;
            if (depth != 2 || !ep_table_read(image, target, h, 16)) return false;
            size = ep_u32(h + 4);
            if (size && (!ep_map(image, ep_u32(h), size, &at) || !ep_leaf(image, at, size))) return false;
        }
    }
    return true;
}
static XXFC_MAYBE_UNUSED bool ep_resources(Abstractformat *f, pm_stream *stream, unsigned wanted, unsigned required, xx_pd_struct *pd)
{
    ep_image image;
    pm_stream *temporary;
    uint32_t ancestors[3];
    if (stream->count || !ep_image_open(&image, f, pd) || !image.root_size) return false;
    temporary = (pm_stream *)xx_mem_calloc(1, sizeof(*temporary));
    if (!temporary) return false;
    image.stream = temporary; image.wanted = wanted;
    if (!ep_walk(&image, 0, 0, ancestors) || !(image.kinds & required) || !temporary->count || ((wanted & EP_NEW_ONLY) && image.legacy_reachable)) {
        pm_free_stream(temporary);
        return false;
    }
    xx_mem_free(stream->items);
    *stream = *temporary;
    xx_mem_free(temporary);
    stream->size = pm_available(f);
    return true;
}
/* A gzip starting a physical section is another explicit placement. Limit
 * this fallback to a 64 KiB prefix and a 1 MiB decoded stream; never scan or
 * allocate a whole executable to decide its type. Only the first stream wins. */
static XXFC_MAYBE_UNUSED bool ep_section_gzip(Abstractformat *f, pm_stream *stream, xx_pd_struct *pd)
{
    ep_image image;
    unsigned i;
    if (!ep_image_open(&image, f, pd)) return false;
    for (i = 0; i < image.count; ++i) {
        const ep_section *s = &image.sections[i];
        uint8_t h[10], *input = NULL, *output = NULL;
        xx_io_device *memory = NULL;
        size_t n, consumed = 0, raw;
        bool ok = false;
        ep_codec c;
        if (s->size < 18 || !pm_read(f, s->raw, h, 10) || xx_rt_memcmp(h, "\37\213\10\0", 4)) continue;
        n = s->size > 65536 ? 65536 : s->size;
        input = (uint8_t *)xx_mem_alloc(n); output = (uint8_t *)xx_mem_alloc(1048576);
        if (!input || !output || !pm_read(f, s->raw, input, n) || !(memory = xx_io_mem_open(output, 1048576))) goto done;
        if (!xx_deflate_unpack_memory_to_device_ex(input + 10, n - 10, memory, &consumed, false, pd) || consumed > n - 18) goto done;
        raw = (size_t)xx_io_tell(memory);
        if (raw != ep_u32(input + 10 + consumed + 4) || !executable_carrier_crc_checked(output, raw, ep_u32(input + 10 + consumed), pd)) goto done;
        c.at = s->raw + 10; c.packed = (uint32_t)consumed; c.raw = (uint32_t)raw; c.crc = ep_u32(input + 10 + consumed); c.method = 8;
        image.stream = stream;
        ok = ep_add(&image, &c, "payload.bin", 1);
        if (ok) stream->size = (int64_t)s->raw + 18 + (int64_t)consumed;
done:
        if (memory) xx_io_close(memory);
        xx_mem_free(output); xx_mem_free(input);
        return ok;
    }
    return false;
}
#endif
