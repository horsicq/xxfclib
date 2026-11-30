/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * Bounded native reader for Paquet SFX (1.0 / 1.5).
 */
#include "xxfclib/formats/installer/paquet_sfx/xx_paquet_sfx.h"
#include "../../xx_payload_members.h"
#include "xxfclib/algo/deflate/xx_deflate.h"
#include "xxfclib/data/xx_data.h"
#define PAQUET_SFX_MEMORY_CAP (UINT64_C(64) * 1024 * 1024)

typedef struct paquet_sfx_read_context {
    uint64_t resident;
} paquet_sfx_read_context;
typedef struct paquet_sfx_sink {
    uint8_t *p;
    size_t n, at;
} paquet_sfx_sink;
static uint32_t paquet_sfx_u32(const uint8_t *p)
{
    return xx_data_get_u32(p, 4, 0, false);
}
static bool paquet_sfx_stop(xx_pd_struct *pd)
{
    return pd && xx_pd_is_stopped(pd);
}
static uint64_t paquet_sfx_limit(Abstractformat *f)
{
    const xx_var *v = xx_format_resolve_extra_parameter(f, NULL, XX_META_ID_OPT_MEMORY_LIMIT);
    return v ? xx_var_get_u64(v) : UINT64_C(256) * 1024 * 1024;
}
static uint64_t paquet_sfx_resident(pm_stream *s)
{
    uint64_t used = s ? (uint64_t)s->capacity * sizeof(pm_member) : 0;
    size_t i;
    if (s)
        for (i = 0; i < s->count; ++i) {
            pm_member *m = &s->items[i];
            uint64_t z = m->memory ? (uint64_t)m->size : 0;
            if (m->display_name) z += xx_rt_strlen(m->display_name) + 1;
            if (m->context) z += sizeof(paquet_sfx_read_context);
            used += z;
        }
    return used;
}
static bool paquet_sfx_budget(Abstractformat *f, pm_stream *s, uint64_t extra)
{
    uint64_t used = paquet_sfx_resident(s), limit = paquet_sfx_limit(f);
    return used <= limit && extra <= limit - used;
}
static bool paquet_sfx_decode_budget(Abstractformat *f, pm_member *m)
{
    paquet_sfx_read_context *c = m->context;
    return c && paquet_sfx_budget(f, NULL, c->resident + (uint64_t)m->packed_size + (uint64_t)m->size);
}
static bool paquet_sfx_device_leaf(const char *p, size_t n)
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
static bool paquet_sfx_name(Abstractformat *f, pm_stream *s, const char *name, int64_t at, int64_t size)
{
    char *copy;
    size_t i, n = xx_rt_strlen(name), part = 0;
    if (!n || n > 4096 || name[0] == '/' || name[0] == '\\') return false;
    if (!paquet_sfx_budget(f, s, n + 1 + (s->count == s->capacity ? (uint64_t)(s->capacity ? s->capacity : 8) * sizeof(pm_member) : 0))) return false;
    copy = xx_str_dup(name);
    if (!copy) return false;
    for (i = 0; i <= n; ++i) {
        unsigned c = (unsigned char)copy[i];
        if (c == '\\') copy[i] = '/';
        if (c && (c < 32 || c == ':' || c == '<' || c == '>' || c == '"' || c == '|' || c == '?' || c == '*')) goto bad;
        if (!c || copy[i] == '/') {
            size_t z = i - part;
            if (!z || (z == 1 && copy[part] == '.') || (z == 2 && copy[part] == '.' && copy[part + 1] == '.') || copy[i - 1] == '.' || copy[i - 1] == ' ' ||
                paquet_sfx_device_leaf(copy + part, z))
                goto bad;
            part = i + 1;
        }
    }
    if (!paquet_sfx_budget(f, s, s->count == s->capacity ? (uint64_t)(s->capacity ? s->capacity : 8) * sizeof(pm_member) : 0) || !pm_add(f, s, name, at, size)) goto bad;
    s->items[s->count - 1].display_name = copy;
    return true;
bad:
    xx_str_free(copy);
    return false;
}
static ssize_t paquet_sfx_write(xx_io_device *d, const void *p, size_t n)
{
    paquet_sfx_sink *s = d->priv;
    if (n > s->n - s->at) return -1;
    if (n) xx_rt_memcpy(s->p + s->at, p, n);
    s->at += n;
    return (ssize_t)n;
}
static bool paquet_sfx_inflate(const uint8_t *p, size_t n, uint8_t *out, size_t z, xx_pd_struct *pd)
{
    xx_io_device sink;
    paquet_sfx_sink s = {out, z, 0};
    size_t used = 0;
    xx_mem_zero(&sink, sizeof(sink));
    sink.priv = &s;
    sink.write = paquet_sfx_write;
    return !paquet_sfx_stop(pd) && xx_deflate_unpack_memory_to_device_ex(p, n, &sink, &used, false, pd) && used == n && s.at == z && !paquet_sfx_stop(pd);
}
static bool paquet_sfx_zlib_read(Abstractformat *f, pm_member *m, xx_io_device *out, xx_pd_struct *pd)
{
    uint8_t *packed = NULL, *plain = NULL;
    size_t written = (size_t)m->size, at = 0;
    bool ok = false;
    if (m->packed_size < 6 || (uint64_t)m->packed_size > PAQUET_SFX_MEMORY_CAP || (uint64_t)m->size > PAQUET_SFX_MEMORY_CAP || !paquet_sfx_decode_budget(f, m) ||
        paquet_sfx_stop(pd))
        return false;
    packed = xx_mem_alloc((size_t)m->packed_size);
    plain = xx_mem_alloc(m->size ? (size_t)m->size : 1);
    if (!packed || !plain || !pm_read(f, m->offset - f->base_address, packed, (size_t)m->packed_size)) goto done;
    if ((packed[0] & 15) != 8 || (packed[0] >> 4) > 7 || packed[1] & 32 || (((unsigned)packed[0] << 8) | packed[1]) % 31 ||
        !paquet_sfx_inflate(packed + 2, (size_t)m->packed_size - 6, plain, written, pd) || !xx_zlib_stream_trailer_matches(packed, (size_t)m->packed_size, plain, written))
        goto done;
    while (out && at < written) {
        size_t z = written - at;
        ssize_t got;
        if (z > 65536) z = 65536;
        if (paquet_sfx_stop(pd)) goto done;
        got = xx_io_write(out, plain + at, z);
        if (got <= 0 || (size_t)got > z) goto done;
        at += (size_t)got;
    }
    ok = !paquet_sfx_stop(pd);
done:
    xx_mem_free(packed);
    xx_mem_free(plain);
    return ok;
}

/* Offsets below are relative to f->base_address. Paquet 1.0 points to
 * the table from the PE overlay; 1.5 points from its PBGD header. */
static bool paquet_sfx_overlay(Abstractformat *f, int64_t *overlay, xx_pd_struct *pd)
{
    uint8_t h[64];
    uint32_t pe, end, i, sections, optional;
    uint64_t table, available = (uint64_t)pm_available(f), maximum;
    if (!pm_read(f, 0, h, sizeof(h)) || xx_rt_memcmp(h, "MZ", 2)) return false;
    pe = paquet_sfx_u32(h + 60);
    if (!pm_read(f, pe, h, 24) || xx_rt_memcmp(h, "PE\0\0", 4)) return false;
    sections = (uint32_t)h[6] | (uint32_t)h[7] << 8;
    optional = (uint32_t)h[20] | (uint32_t)h[21] << 8;
    table = (uint64_t)pe + 24U + optional;
    if (!sections || sections > 96U || optional < 64U || table + (uint64_t)sections * 40U > available || !pm_read(f, (int64_t)pe + 24, h, 64)) return false;
    end = paquet_sfx_u32(h + 60);
    maximum = end;
    for (i = 0; i < sections; ++i) {
        uint64_t extent;
        if (paquet_sfx_stop(pd) || !pm_read(f, (int64_t)(table + i * 40U), h, 40)) return false;
        extent = (uint64_t)paquet_sfx_u32(h + 20) + paquet_sfx_u32(h + 16);
        if (extent > maximum) maximum = extent;
    }
    if (maximum < table + sections * 40U || maximum > available) return false;
    *overlay = (int64_t)maximum;
    return true;
}
static bool paquet_sfx_table(Abstractformat *f, pm_stream *s, xx_pd_struct *pd)
{
    uint8_t h[268];
    int64_t overlay, base, directory, expected, n = pm_available(f);
    uint32_t distance, count, i;
    bool old;
    const xx_var *limit = xx_format_resolve_extra_parameter(f, NULL, XX_META_ID_OPT_MAX_MEMBER_SIZE);
    uint64_t maximum = limit ? xx_var_get_u64(limit) : PAQUET_SFX_MEMORY_CAP;
    if (!paquet_sfx_overlay(f, &overlay, pd) || !pm_read(f, overlay, h, 8)) return false;
    old = !xx_rt_memcmp(h, "GSfx", 4);
    base = overlay;
    if (!old) {
        unsigned matches = 0;
        static const uint32_t offsets[2] = {832U, 956U};
        if (xx_rt_memcmp(h, "\x04" "PBG", 4)) return false;
        for (i = 0; i < 2U; ++i)
            if (pm_read(f, overlay + offsets[i], h, 8) && !xx_rt_memcmp(h, "PBGD", 4)) {
                base = overlay + offsets[i];
                ++matches;
            }
        if (matches != 1U || !pm_read(f, base, h, 8)) return false;
    }
    distance = paquet_sfx_u32(h + 4);
    if (distance < 14U || (uint64_t)base + distance + 4U > (uint64_t)n) return false;
    directory = base + distance;
    if (!pm_read(f, directory, h, 4)) return false;
    count = paquet_sfx_u32(h);
    if (!count || count > 65536U || (uint64_t)count * 268U + 4U > (uint64_t)(n - directory)) return false;
    {
        uint64_t tail = (uint64_t)(n - directory) - 4U - (uint64_t)count * 268U;
        if (old ? (tail != 208U && tail != 984U) : tail != 0U) return false;
    }
    expected = base + 8;
    for (i = 0; i < count; ++i) {
        char name[256];
        uint32_t length, offset, packed, plain;
        if (paquet_sfx_stop(pd) || !pm_read(f, directory + 4 + (int64_t)i * 268, h, sizeof(h))) return false;
        length = h[0];
        if (!length || xx_rt_memchr(h + 1, 0, length)) return false;
        xx_rt_memcpy(name, h + 1, length);
        name[length] = 0;
        offset = paquet_sfx_u32(h + 256);
        packed = paquet_sfx_u32(h + 260);
        plain = paquet_sfx_u32(h + 264);
        if ((uint64_t)base + offset != (uint64_t)expected || packed < 6U || packed > PAQUET_SFX_MEMORY_CAP || plain > PAQUET_SFX_MEMORY_CAP || plain > maximum ||
            (uint64_t)packed > (uint64_t)(directory - expected) || !paquet_sfx_name(f, s, name, expected, packed))
            return false;
        s->items[s->count - 1U].size = plain;
        s->items[s->count - 1U].compression_method = 8U;
        s->items[s->count - 1U].read_all = paquet_sfx_zlib_read;
        expected += packed;
    }
    if (expected != directory) return false;
    s->size = n;
    return !paquet_sfx_stop(pd);
}
static bool pm_parse(Abstractformat *f, pm_stream *s, xx_pd_struct *pd)
{
    size_t i;
    uint64_t resident;
    if (paquet_sfx_stop(pd) || !paquet_sfx_budget(f, s, 8U * sizeof(pm_member)) || !paquet_sfx_table(f, s, pd)) return false;
    for (i = 0; i < s->count; ++i) {
        paquet_sfx_read_context *c;
        if (!paquet_sfx_budget(f, s, sizeof(*c))) return false;
        c = xx_mem_calloc(1, sizeof(*c));
        if (!c) return false;
        s->items[i].context = c;
        s->items[i].free_context = xx_mem_free;
    }
    resident = paquet_sfx_resident(s);
    if (!paquet_sfx_budget(f, s, 0)) return false;
    for (i = 0; i < s->count; ++i) ((paquet_sfx_read_context *)s->items[i].context)->resident = resident;
    /* A tag is insufficient. Require a complete consistent directory and an
     * exact first zlib stream, including its declared size and Adler-32. */
    return s->count && paquet_sfx_zlib_read(f, &s->items[0], NULL, pd);
}
xx_file_type_t xx_paquet_sfx_detect(xx_io_device *d, int64_t base)
{
    Abstractformat f;
    int64_t cursor;
    xx_file_type_t type = XX_FILE_TYPE_UNKNOWN;
    if (!d || base < 0 || xx_io_size(d) < base) return type;
    cursor = xx_io_tell(d);
    if (cursor < 0) return type;
    xx_mem_zero(&f, sizeof(f));
    f.device = d;
    f.base_address = base;
    if (pm_valid(&f, NULL)) type = XX_FILE_TYPE_PAQUET_SFX;
    if (xx_io_seek64(d, cursor, SEEK_SET)) return XX_FILE_TYPE_UNKNOWN;
    return type;
}
Abstractformat *xx_paquet_sfx_create(xx_io_device *d, int64_t base)
{
    Abstractformat *f = (Abstractformat *)xx_mem_alloc(sizeof(*f));
    if (f) {
        xx_mem_zero(f, sizeof(*f));
        pm_init(f, d, base, XX_FILE_TYPE_PAQUET_SFX, "exe");
    }
    return f;
}
void xx_paquet_sfx_free(Abstractformat *f)
{
    if (f) {
        xx_format_cleanup_extra_parameters(f);
        xx_mem_free(f);
    }
}

#include "../../xx_format_abstract_extractor_adapter.h"
static Abstractformat *xx_paquet_sfx_open(xx_io_device *d)
{
    return xx_paquet_sfx_create(d, 0);
}
static const xx_file_type_t xx_paquet_sfx_types[] = {XX_FILE_TYPE_PAQUET_SFX};
const xx_format_search_desc xx_paquet_sfx_search_desc = {xx_paquet_sfx_types, 1, NULL, 0, xx_paquet_sfx_open, xx_paquet_sfx_free, true};
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(paquet_sfx, xx_paquet_sfx_search_desc)
