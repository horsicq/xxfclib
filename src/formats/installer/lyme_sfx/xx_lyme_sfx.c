/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * Bounded native reader for Lyme self-extracting installer.
 */
#include "xxfclib/formats/installer/lyme_sfx/xx_lyme_sfx.h"
#include "../../xx_payload_members.h"
#include "xxfclib/algo/deflate/xx_deflate.h"
#include "xxfclib/algo/lzh/xx_lzh.h"
#include "xxfclib/algo/crc/xx_crc.h"
#include "xxfclib/data/xx_data.h"
#define LYME_SFX_MEMORY_CAP (UINT64_C(64) * 1024 * 1024)

typedef struct lyme_sfx_read_context {
    uint32_t crc;
    uint64_t resident;
} lyme_sfx_read_context;
typedef struct lyme_sfx_sink {
    uint8_t *p;
    size_t n, at;
} lyme_sfx_sink;
static uint32_t lyme_sfx_u32(const uint8_t *p)
{
    return xx_data_get_u32(p, 4, 0, false);
}
static bool lyme_sfx_stop(xx_pd_struct *pd)
{
    return pd && xx_pd_is_stopped(pd);
}
static uint64_t lyme_sfx_limit(Abstractformat *f)
{
    const xx_var *v = xx_format_resolve_extra_parameter(f, NULL, XX_META_ID_OPT_MEMORY_LIMIT);
    return v ? xx_var_get_u64(v) : UINT64_C(256) * 1024 * 1024;
}
static uint64_t lyme_sfx_resident(pm_stream *s)
{
    uint64_t used = s ? (uint64_t)s->capacity * sizeof(pm_member) : 0;
    size_t i;
    if (s)
        for (i = 0; i < s->count; ++i) {
            pm_member *m = &s->items[i];
            uint64_t z = m->memory ? (uint64_t)m->size : 0;
            if (m->display_name) z += xx_rt_strlen(m->display_name) + 1;
            if (m->context) z += sizeof(lyme_sfx_read_context);
            used += z;
        }
    return used;
}
static bool lyme_sfx_budget(Abstractformat *f, pm_stream *s, uint64_t extra)
{
    uint64_t used = lyme_sfx_resident(s), limit = lyme_sfx_limit(f);
    return used <= limit && extra <= limit - used;
}
static bool lyme_sfx_decode_budget(Abstractformat *f, pm_member *m)
{
    lyme_sfx_read_context *c = m->context;
    return c && lyme_sfx_budget(f, NULL, c->resident + (uint64_t)m->packed_size + (uint64_t)m->size);
}
static bool lyme_sfx_device_leaf(const char *p, size_t n)
{
    char leaf[5];
    size_t i = 0;
    while (i < n && p[i] != '.' && i < sizeof(leaf) - 1) {
        unsigned char c = (unsigned char)p[i];
        leaf[i] = (char)(c >= 'a' && c <= 'z' ? c - 32 : c);
        ++i;
    }
    leaf[i] = 0;
    if (i < n && p[i] != '.') return false;
    return !xx_rt_strcmp(leaf, "CON") || !xx_rt_strcmp(leaf, "PRN") || !xx_rt_strcmp(leaf, "AUX") || !xx_rt_strcmp(leaf, "NUL") ||
           (i == 4 && (!xx_rt_memcmp(leaf, "COM", 3) || !xx_rt_memcmp(leaf, "LPT", 3)) && leaf[3] >= '1' && leaf[3] <= '9');
}
static bool lyme_sfx_name(Abstractformat *f, pm_stream *s, const char *name, int64_t at, int64_t size)
{
    char *copy;
    size_t i, n = xx_rt_strlen(name), part = 0;
    if (!n || n > 4096 || name[0] == '/' || name[0] == '\\') return false;
    if (!lyme_sfx_budget(f, s, n + 1 + (s->count == s->capacity ? (uint64_t)(s->capacity ? s->capacity : 8) * sizeof(pm_member) : 0))) return false;
    copy = xx_str_dup(name);
    if (!copy) return false;
    for (i = 0; i <= n; ++i) {
        unsigned c = (unsigned char)copy[i];
        if (c == '\\') copy[i] = '/';
        if (c && (c < 32 || c == ':' || c == '<' || c == '>' || c == '"' || c == '|' || c == '?' || c == '*')) goto bad;
        if (!c || copy[i] == '/') {
            size_t z = i - part;
            if (!z || (z == 1 && copy[part] == '.') || (z == 2 && copy[part] == '.' && copy[part + 1] == '.') || copy[i - 1] == '.' || copy[i - 1] == ' ' ||
                lyme_sfx_device_leaf(copy + part, z))
                goto bad;
            part = i + 1;
        }
    }
    if (!lyme_sfx_budget(f, s, s->count == s->capacity ? (uint64_t)(s->capacity ? s->capacity : 8) * sizeof(pm_member) : 0) || !pm_add(f, s, name, at, size)) goto bad;
    s->items[s->count - 1].display_name = copy;
    return true;
bad:
    xx_str_free(copy);
    return false;
}
static ssize_t lyme_sfx_write(xx_io_device *d, const void *p, size_t n)
{
    lyme_sfx_sink *s = d->priv;
    if (n > s->n - s->at) return -1;
    if (n) xx_rt_memcpy(s->p + s->at, p, n);
    s->at += n;
    return (ssize_t)n;
}
/* *produced is what the stream decoded to. It may be less than z: the
 * ProcessPatrol package's table gives its CAB 57 bytes more than the
 * stream holds, while the stream ends exactly at its packed size, its
 * Adler-32 matches and the CAB's own size field equals the decoded length.
 * The caller accepts the shorter result only under those checks. */
static bool lyme_sfx_inflate(const uint8_t *p, size_t n, uint8_t *out, size_t z, size_t *produced, xx_pd_struct *pd)
{
    xx_io_device sink;
    lyme_sfx_sink s = {out, z, 0};
    size_t used = 0;
    xx_mem_zero(&sink, sizeof(sink));
    sink.priv = &s;
    sink.write = lyme_sfx_write;
    *produced = 0;
    if (lyme_sfx_stop(pd) || !xx_deflate_unpack_memory_to_device_ex(p, n, &sink, &used, false, pd) || used != n || s.at > z || lyme_sfx_stop(pd)) return false;
    *produced = s.at;
    return true;
}
static bool lyme_sfx_zlib_read(Abstractformat *f, pm_member *m, xx_io_device *out, xx_pd_struct *pd)
{
    uint8_t *packed = NULL, *plain = NULL;
    size_t written = (size_t)m->size, at = 0;
    bool ok = false;
    if (m->packed_size < 6 || (uint64_t)m->packed_size > LYME_SFX_MEMORY_CAP || (uint64_t)m->size > LYME_SFX_MEMORY_CAP || !lyme_sfx_decode_budget(f, m) ||
        lyme_sfx_stop(pd))
        return false;
    packed = xx_mem_alloc((size_t)m->packed_size);
    plain = xx_mem_alloc(m->size ? (size_t)m->size : 1);
    if (!packed || !plain || !pm_read(f, m->offset - f->base_address, packed, (size_t)m->packed_size)) goto done;
    if ((packed[0] & 15) != 8 || (packed[0] >> 4) > 7 || packed[1] & 32 || (((unsigned)packed[0] << 8) | packed[1]) % 31 ||
        !lyme_sfx_inflate(packed + 2, (size_t)m->packed_size - 6, plain, written, &at, pd) || !xx_zlib_stream_trailer_matches(packed, (size_t)m->packed_size, plain, at))
        goto done;
    if (at != written) {
        /* A table size larger than the complete, checksummed stream: publish
         * what the stream holds and correct the member size. */
        written = at;
        m->size = (int64_t)at;
    }
    at = 0;
    while (out && at < written) {
        size_t z = written - at;
        ssize_t got;
        if (z > 65536) z = 65536;
        if (lyme_sfx_stop(pd)) goto done;
        got = xx_io_write(out, plain + at, z);
        if (got <= 0 || (size_t)got > z) goto done;
        at += (size_t)got;
    }
    ok = !lyme_sfx_stop(pd);
done:
    xx_mem_free(packed);
    xx_mem_free(plain);
    return ok;
}
static bool lyme_sfx_lyme_table(Abstractformat *f, pm_stream *s, int64_t at, uint32_t count, xx_pd_struct *pd)
{
    uint8_t h[12];
    uint64_t last_payload_end = 0;
    uint32_t i;
    if (!count || count > 65536) return false;
    for (i = 0; i < count; ++i) {
        char name[4097];
        uint32_t len, offset, plain, packed;
        at -= 4;
        if (lyme_sfx_stop(pd) || !pm_read(f, at, h, 4)) return false;
        len = lyme_sfx_u32(h);
        if (!len || len > 4096) return false;
        at -= len;
        if (!pm_read(f, at, name, len) || xx_rt_memchr(name, 0, len)) return false;
        name[len] = 0;
        at -= 12;
        if (!pm_read(f, at, h, 12)) return false;
        offset = lyme_sfx_u32(h);
        plain = lyme_sfx_u32(h + 4);
        packed = lyme_sfx_u32(h + 8);
        if (!packed || plain > LYME_SFX_MEMORY_CAP || packed > LYME_SFX_MEMORY_CAP || (uint64_t)offset + packed > (uint64_t)at ||
            !lyme_sfx_name(f, s, name, offset, packed))
            return false;
        s->items[s->count - 1].size = plain;
        s->items[s->count - 1].compression_method = 8;
        s->items[s->count - 1].read_all = lyme_sfx_zlib_read;
        if ((uint64_t)offset + packed > last_payload_end) last_payload_end = (uint64_t)offset + packed;
    }
    if (last_payload_end > (uint64_t)at) return false;
    s->size = pm_available(f);
    return true;
}
/* Extended records are [name length][name + NUL][packed, plain, offset]
 * [eight opaque timestamp bytes][backward length = name length + 24].
 * The footer tag is shared with compact records. Decode the whole directory
 * under one grammar; never fall back with partially added members. */
static bool lyme_sfx_extended_table(Abstractformat *f, pm_stream *s, int64_t at, uint32_t count, xx_pd_struct *pd)
{
    uint8_t h[20];
    uint64_t last_payload_end = 0;
    uint32_t i;
    const xx_var *limit = xx_format_resolve_extra_parameter(f, NULL, XX_META_ID_OPT_MAX_MEMBER_SIZE);
    uint64_t maximum = limit ? xx_var_get_u64(limit) : LYME_SFX_MEMORY_CAP;
    if (!count || count > 65536U) return false;
    for (i = 0; i < count; ++i) {
        char name[4096];
        uint32_t span, len, packed, plain, offset;
        int64_t start;
        uint64_t end;
        if (lyme_sfx_stop(pd) || at < 4 || !pm_read(f, at - 4, h, 4U)) return false;
        span = lyme_sfx_u32(h);
        if (span < 26U || span > 4120U || (uint64_t)span + 4U > (uint64_t)at) return false;
        start = at - (int64_t)span - 4;
        if (!pm_read(f, start, h, 4U)) return false;
        len = lyme_sfx_u32(h);
        if (len < 2U || len > sizeof(name) || span != len + 24U || !pm_read(f, start + 4, name, len) || name[len - 1U] != 0 || xx_rt_memchr(name, 0, len - 1U) ||
            !pm_read(f, start + 4 + len, h, sizeof(h)))
            return false;
        packed = lyme_sfx_u32(h);
        plain = lyme_sfx_u32(h + 4);
        offset = lyme_sfx_u32(h + 8);
        end = (uint64_t)offset + packed;
        if (packed < 6U || packed > LYME_SFX_MEMORY_CAP || plain > LYME_SFX_MEMORY_CAP || plain > maximum || end > (uint64_t)start ||
            !lyme_sfx_name(f, s, name, offset, packed))
            return false;
        if (end > last_payload_end) last_payload_end = end;
        s->items[s->count - 1U].size = plain;
        s->items[s->count - 1U].compression_method = 8U;
        s->items[s->count - 1U].read_all = lyme_sfx_zlib_read;
        at = start;
    }
    /* Every payload must precede the entire table, not just its own entry. */
    if (last_payload_end > (uint64_t)at) return false;
    s->size = pm_available(f);
    return !lyme_sfx_stop(pd);
}
/* AS_SFX uses the identical compact directory with a shorter footer.
 * A supplied Lyme sample also has an external 12-byte suffix: opaque u32,
 * logical file end, UINT32_MAX. Accept only that bounded envelope, not an
 * arbitrary backwards signature search. The first word remains opaque. */
/* The end of the data in front of an Authenticode table that runs to the
 * end of the file (ZapitSetup: the table is appended after the footer, 8-byte
 * aligned with zero padding); the file end when there is none. */
static int64_t lyme_sfx_data_end(Abstractformat *f)
{
    uint8_t h[8];
    int64_t n = pm_available(f), pe, dir, cert;
    uint32_t size, pad;
    uint16_t magic;
    if (n < 0x40 || !pm_read(f, 0x3C, h, 4)) return n;
    pe = (int64_t)lyme_sfx_u32(h);
    if (pe < 0x40 || pe > n - 0x80 || !pm_read(f, pe, h, 4) || xx_rt_memcmp(h, "PE\0\0", 4) || !pm_read(f, pe + 24, h, 2)) return n;
    magic = xx_data_get_u16(h, 2, 0, false);
    if (magic != 0x10BU && magic != 0x20BU) return n;
    dir = pe + 24 + (magic == 0x10BU ? 96 : 112) + 4 * 8;
    if (dir + 8 > n || !pm_read(f, dir, h, 8)) return n;
    cert = (int64_t)lyme_sfx_u32(h);
    size = lyme_sfx_u32(h + 4);
    if (!size || cert < 0x40 || cert + (int64_t)size != n) return n;
    for (pad = 0; pad < 7U && cert - (int64_t)pad > 0; ++pad) {
        if (!pm_read(f, cert - (int64_t)pad - 1, h, 1) || h[0]) break;
    }
    return cert - (int64_t)pad;
}
/* "PKG1" builds of the Lyme stub (USB-over-network client/server setups):
 *   ... zlib members ...
 *   records: u32 plain, u32 packed, u32 offset, u8 md5[16], u32 n, name + NUL
 *   u32 record bytes, u32 count, u32 0, "PKG1"
 * Records run forward; every member must lie in front of the table. */
static bool lyme_sfx_pkg1(Abstractformat *f, pm_stream *s, int64_t n, xx_pd_struct *pd)
{
    uint8_t h[32];
    char name[4097];
    int64_t at, end;
    uint32_t size, count, i;
    const xx_var *limit = xx_format_resolve_extra_parameter(f, NULL, XX_META_ID_OPT_MAX_MEMBER_SIZE);
    uint64_t maximum = limit ? xx_var_get_u64(limit) : LYME_SFX_MEMORY_CAP;
    if (n < 16 + 33 || !pm_read(f, n - 16, h, 16) || xx_rt_memcmp(h + 12, "PKG1", 4) || lyme_sfx_u32(h + 8)) return false;
    size = lyme_sfx_u32(h);
    count = lyme_sfx_u32(h + 4);
    if (!count || count > 65536U || (int64_t)size > n - 16 || (uint64_t)count * 34U > size) return false;
    end = n - 16;
    at = end - (int64_t)size;
    for (i = 0; i < count; ++i) {
        uint32_t plain, packed, offset, len;
        if (lyme_sfx_stop(pd) || at + 32 > end || !pm_read(f, at, h, 32)) return false;
        plain = lyme_sfx_u32(h);
        packed = lyme_sfx_u32(h + 4);
        offset = lyme_sfx_u32(h + 8);
        len = lyme_sfx_u32(h + 28);
        if (len < 2U || len > 4096U || at + 32 + (int64_t)len > end || !pm_read(f, at + 32, name, len) || name[len - 1U] || xx_rt_memchr(name, 0, len - 1U)) return false;
        if (packed < 6U || packed > LYME_SFX_MEMORY_CAP || plain > LYME_SFX_MEMORY_CAP || plain > maximum || (int64_t)offset + (int64_t)packed > end - (int64_t)size ||
            !lyme_sfx_name(f, s, name, offset, packed))
            return false;
        s->items[s->count - 1U].size = plain;
        s->items[s->count - 1U].compression_method = 8U;
        s->items[s->count - 1U].read_all = lyme_sfx_zlib_read;
        at += 32 + (int64_t)len;
    }
    if (at != end) return false;
    s->size = pm_available(f);
    return !lyme_sfx_stop(pd);
}
static bool lyme_sfx_footer(Abstractformat *f, int64_t *at, uint32_t *count)
{
    uint8_t h[18];
    int64_t n = lyme_sfx_data_end(f);
    if (n >= 30 && pm_read(f, n - 12, h, 12) && lyme_sfx_u32(h + 8) == UINT32_MAX && lyme_sfx_u32(h + 4) == (uint64_t)n - 12U &&
        pm_read(f, n - 26, h, 14) && !xx_rt_memcmp(h, "1.10!LYME_SFX!", 14))
        n -= 12;
    if (n >= 18 && pm_read(f, n - 18, h, 18) && !xx_rt_memcmp(h + 4, "1.10!LYME_SFX!", 14)) {
        *at = n - 18;
    } else if (n >= 16 && pm_read(f, n - 16, h, 16) && !xx_rt_memcmp(h + 4, "1.00!AS_SFX!", 12)) {
        *at = n - 16;
    } else {
        return false;
    }
    *count = lyme_sfx_u32(h);
    return *count && *count <= 65536U;
}
static bool lyme_sfx_lyme(Abstractformat *f, pm_stream *s, xx_pd_struct *pd)
{
    uint8_t h[18];
    int64_t at;
    uint32_t count;
    if (!lyme_sfx_footer(f, &at, &count)) return lyme_sfx_pkg1(f, s, lyme_sfx_data_end(f), pd);
    /* Optional application label preceding the count: zero, string, length,
     * then label kind (1 or 3). It is not another file-table record. */
    if (at >= 12 && pm_read(f, at - 8, h, 8) && (lyme_sfx_u32(h + 4) == 1 || lyme_sfx_u32(h + 4) == 3)) {
        uint32_t len = lyme_sfx_u32(h);
        int64_t begin = at - 8 - (int64_t)len - 4;
        if (len <= 4096 && begin >= 0 && pm_read(f, begin, h, 4) && !lyme_sfx_u32(h)) at = begin;
    }
    if (at >= 4 && pm_read(f, at - 4, h, 4U)) {
        uint32_t span = lyme_sfx_u32(h);
        if (span >= 26U && span <= 4120U && (uint64_t)span + 4U <= (uint64_t)at && pm_read(f, at - span - 4, h, 4U) && lyme_sfx_u32(h) == span - 24U) {
            /* A valid compact name cannot start with this small LE length:
             * its upper bytes are NUL, which compact names prohibit. */
            return lyme_sfx_extended_table(f, s, at, count, pd);
        }
    }
    return lyme_sfx_lyme_table(f, s, at, count, pd);
}

static bool pm_parse(Abstractformat *f, pm_stream *s, xx_pd_struct *pd)
{
    bool ok;
    size_t i;
    uint64_t resident;
    if (lyme_sfx_stop(pd) || !lyme_sfx_budget(f, s, 8 * sizeof(pm_member))) return false;
    ok = lyme_sfx_lyme(f, s, pd);
    if (!ok) return false;
    for (i = 0; i < s->count; ++i)
        if (s->items[i].read_all && !s->items[i].context) {
            lyme_sfx_read_context *c;
            if (!lyme_sfx_budget(f, s, sizeof(*c))) return false;
            c = xx_mem_calloc(1, sizeof(*c));
            if (!c) return false;
            s->items[i].context = c;
            s->items[i].free_context = xx_mem_free;
        }
    resident = lyme_sfx_resident(s);
    if (!lyme_sfx_budget(f, s, 0)) return false;
    for (i = 0; i < s->count; ++i)
        if (s->items[i].read_all) ((lyme_sfx_read_context *)s->items[i].context)->resident = resident;
    return true;
}

Abstractformat *xx_lyme_sfx_create(xx_io_device *d, int64_t base)
{
    Abstractformat *f = (Abstractformat *)xx_mem_alloc(sizeof(*f));
    if (f) {
        xx_mem_zero(f, sizeof(*f));
        pm_init(f, d, base, XX_FILE_TYPE_LYME_SFX, "scr");
    }
    return f;
}
void xx_lyme_sfx_free(Abstractformat *f)
{
    if (f) {
        xx_format_cleanup_extra_parameters(f);
        xx_mem_free(f);
    }
}

xx_file_type_t xx_lyme_sfx_detect(xx_io_device *d, int64_t base)
{
    Abstractformat f;
    int64_t cursor, at;
    uint32_t count;
    xx_file_type_t type = XX_FILE_TYPE_UNKNOWN;
    if (!d || base < 0 || xx_io_size(d) < base) return type;
    cursor = xx_io_tell(d);
    if (cursor < 0) return type;
    xx_mem_zero(&f, sizeof(f));
    f.device = d;
    f.base_address = base;
    if (lyme_sfx_footer(&f, &at, &count)) type = XX_FILE_TYPE_LYME_SFX;
    else {
        uint8_t h[16];
        int64_t n = lyme_sfx_data_end(&f);
        if (n >= 16 && pm_read(&f, n - 16, h, 16) && !xx_rt_memcmp(h + 12, "PKG1", 4) && !lyme_sfx_u32(h + 8) && lyme_sfx_u32(h + 4)) type = XX_FILE_TYPE_LYME_SFX;
    }
    if (xx_io_seek64(d, cursor, SEEK_SET)) return XX_FILE_TYPE_UNKNOWN;
    return type;
}

#include "../../xx_format_abstract_extractor_adapter.h"
static Abstractformat *xx_lyme_sfx_open(xx_io_device *d)
{
    return xx_lyme_sfx_create(d, 0);
}
static const xx_file_type_t xx_lyme_sfx_types[] = {XX_FILE_TYPE_LYME_SFX};
const xx_format_search_desc xx_lyme_sfx_search_desc = {xx_lyme_sfx_types, 1, NULL, 0, xx_lyme_sfx_open, xx_lyme_sfx_free, true};
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(lyme_sfx, xx_lyme_sfx_search_desc)
