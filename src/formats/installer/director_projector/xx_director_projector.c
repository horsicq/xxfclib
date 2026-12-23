/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * PJ01 PE projector: stored members only. See report.md for disk/logical
 * APPL lengths and the two different alignment origins. No movie decoding.
 */
#include "xxfclib/formats/installer/director_projector/xx_director_projector.h"
#include "../../xx_payload_members.h"
#include "xxfclib/data/xx_data.h"
#define DP_MAX_ENTRIES 4096U

typedef struct dp_entry {
    uint8_t tag[4];
    uint32_t size, offset, name_at, name_size, kind;
    bool linked;
} dp_entry;

static uint32_t dp_u32(const uint8_t *p, bool be)
{
    return xx_data_get_u32(p, 4, 0, be);
}
static uint16_t dp_u16(const uint8_t *p, bool be)
{
    return xx_data_get_u16(p, 2, 0, be);
}
static bool dp_stop(xx_pd_struct *pd)
{
    return pd && xx_pd_is_stopped(pd);
}
static bool dp_range(uint64_t p, uint64_t z, uint64_t end)
{
    return p <= end && z <= end - p;
}
static bool dp_read(Abstractformat *f, uint64_t p, void *b, size_t z, uint64_t end)
{
    return dp_range(p, z, end) && p <= INT64_MAX && pm_read(f, (int64_t)p, b, z);
}
static bool dp_tag(const uint8_t *p, const char *tag, bool be)
{
    unsigned i;
    for (i = 0; i < 4; ++i)
        if (p[be ? i : 3U - i] != (uint8_t)tag[i]) return false;
    return true;
}
/* Includes headers and every nonempty raw section. A declared file can
 * also contain debug/certificate/other trailing bytes, which are retained. */
static bool dp_pe(Abstractformat *f, uint64_t p, uint64_t z, uint64_t *extent, xx_pd_struct *pd)
{
    uint8_t h[64], section[40];
    uint64_t pe, table, end, raw_end, headers;
    uint16_t count, opt;
    unsigned i;
    if (!dp_range(p, z, (uint64_t)pm_available(f))) return false;
    end = p + z;
    if (!dp_read(f, p, h, 64, end) || xx_rt_memcmp(h, "MZ", 2)) return false;
    pe = p + dp_u32(h + 60, false);
    if (!dp_read(f, pe, h, 24, end) || xx_rt_memcmp(h, "PE\0\0", 4)) return false;
    count = dp_u16(h + 6, false);
    opt = dp_u16(h + 20, false);
    table = pe + 24U + opt;
    if (!count || count > 96U || opt < 64U || !dp_range(pe + 24U, opt + (uint64_t)count * 40U, end) ||
        !dp_read(f, pe + 24U, h, 64, end) || dp_u16(h, false) != 0x10bU)
        return false;
    headers = dp_u32(h + 60, false);
    raw_end = headers;
    if (headers > z || table + (uint64_t)count * 40U - p > headers) return false;
    for (i = 0; i < count; ++i) {
        uint64_t at, size;
        if (dp_stop(pd) || !dp_read(f, table + (uint64_t)i * 40U, section, 40, end)) return false;
        size = dp_u32(section + 16, false);
        at = dp_u32(section + 20, false);
        if (size) {
            if (at < headers || !dp_range(at, size, z)) return false;
            if (at + size > raw_end) raw_end = at + size;
        }
    }
    *extent = raw_end;
    return true;
}
static bool dp_budget(Abstractformat *f, pm_stream *s, uint64_t table, uint64_t extra)
{
    const xx_var *v = xx_format_resolve_extra_parameter(f, NULL, XX_META_ID_OPT_MEMORY_LIMIT);
    uint64_t limit = v ? xx_var_get_u64(v) : UINT64_C(256) * 1024U * 1024U;
    uint64_t used = table + (uint64_t)s->capacity * sizeof(pm_member);
    size_t i;
    for (i = 0; i < s->count; ++i)
        if (s->items[i].display_name) used += xx_rt_strlen(s->items[i].display_name) + 1U;
    return used <= limit && extra <= limit - used;
}
/* Preserve full single-leaf names beyond pm_member.name's 96 bytes. The
 * numeric prefix and ASCII replacement match the template's safe naming. */
static bool dp_add(Abstractformat *f, pm_stream *s, const char *name, uint64_t at, uint64_t z, uint64_t table)
{
    const char *leaf = name, *p;
    char safe[4120];
    size_t prefix, n, i;
    uint64_t grow = s->count == s->capacity ? (uint64_t)(s->capacity ? s->capacity : 8U) * sizeof(pm_member) : 0;
    for (p = name; *p; ++p)
        if (*p == '/' || *p == '\\') leaf = p + 1;
    n = xx_rt_strlen(leaf);
    if (!n || n > 4101U || at > INT64_MAX || z > INT64_MAX) return false;
    (void)xx_rt_snprintf(safe, sizeof(safe), "%04u-", (unsigned)s->count);
    prefix = xx_rt_strlen(safe);
    for (i = 0; i < n; ++i) {
        unsigned char c = (unsigned char)leaf[i];
        safe[prefix + i] = c < 32 || c > 126 || c == ':' || c == '<' || c == '>' || c == '"' || c == '|' || c == '?' || c == '*' ? '_' : (char)c;
    }
    while (n && (safe[prefix + n - 1] == '.' || safe[prefix + n - 1] == ' ')) --n;
    if (!n) return false;
    safe[prefix + n] = 0;
    if (!dp_budget(f, s, table, prefix + n + 1U + grow) || !pm_add(f, s, leaf, (int64_t)at, (int64_t)z)) return false;
    s->items[s->count - 1U].display_name = xx_str_dup(safe);
    return s->items[s->count - 1U].display_name != NULL;
}

static bool pm_parse(Abstractformat *f, pm_stream *s, xx_pd_struct *pd)
{
    uint8_t h[64], raw[20], ih[36], mh[32], lh[20], dh[36];
    uint64_t n, end, overlay, appl, mm, cursor, logical, header_size, table_bytes = 0;
    uint64_t lp, dp, stringbase, dend;
    uint32_t flags, runtime, slots, cap, used, files = 0, names, movies = 0, i, j;
    dp_entry *entries = NULL;
    bool be, ok = false, appended = false;
    int64_t available = pm_available(f);
    if (dp_stop(pd) || available < 320) return false;
    n = (uint64_t)available;
    end = n - 4U;
    if (!dp_pe(f, 0, n, &overlay, pd) || !dp_read(f, end, h, 4, n)) return false;
    /* The projector ends with a u32 holding the overlay offset.  When the
     * last four bytes are not it, other data was appended behind the
     * projector (seen: an encoded splash bitmap/JPEG and two DLLs); the
     * projector's own end is then fixed by its mmap chain below and must
     * hold that u32, and the bytes behind it become one raw member. */
    if (dp_u32(h, false) != overlay) {
        appended = true;
        end = n;
    }
    if (!dp_read(f, overlay, h, 24, end) || xx_rt_memcmp(h, "10JP", 4)) return false;
    appl = dp_u32(h + 4, false);
    flags = dp_u32(h + 12, false);
    runtime = dp_u32(h + 16, false);
    slots = dp_u32(h + 20, false);
    /* Bit 0x02 is set by some builds (seen with 0x42 and a big-endian RIFX
     * movie); it does not change the layout read here. */
    if (((flags & ~0x02U) != 0x40U && (flags & ~0x02U) != 0x41U && (flags & ~0x02U) != 0x80U && (flags & ~0x02U) != 0x81U &&
         (flags & ~0x02U) != 0xc0U && (flags & ~0x02U) != 0xc1U) ||
        runtime > slots || slots > 4U || (runtime != 0) != ((flags & 0xc0U) != 0xc0U))
        return false;
    cursor = appl;
    if (runtime) {
        if (!dp_read(f, overlay + 24U, h, 4, end)) return false;
        cursor = dp_u32(h, false);
    }
    if (cursor < overlay) return false;
    header_size = cursor - overlay;
    if ((header_size != 0x11cU && header_size != 0x124U) || !dp_add(f, s, "Projector.config", overlay, header_size, 0)) return false;
    for (i = 0; i < runtime; ++i) {
        char name[48];
        uint64_t p, z, pe_size;
        if (dp_stop(pd) || !dp_read(f, overlay + 24U + (uint64_t)i * 52U, h, 52, end)) return false;
        p = dp_u32(h, false);
        z = dp_u32(h + 4, false);
        if (p != cursor || !dp_range(p, z, appl) || !h[8] || !xx_rt_memchr(h + 8, 0, 33) ||
            xx_rt_memcmp(h + 45, "dll\0", 4) || xx_rt_memcmp(h + 41, flags & 0x40U ? "dll\0" : "z\0\0\0", 4))
            return false;
        (void)xx_rt_snprintf(name, sizeof(name), "%s.dll%s", (const char *)h + 8, flags & 0x40U ? "" : ".z");
        if (flags & 0x40U) {
            if (!dp_pe(f, p, z, &pe_size, pd)) return false;
        } else if (z < 5U || !dp_read(f, p, raw, 4, appl) || !dp_u32(raw, false)) return false;
        if (!dp_add(f, s, name, p, z, 0)) return false;
        cursor = p + z;
    }
    if (cursor != appl || !dp_read(f, appl, ih, sizeof(ih), end)) return false;
    be = !xx_rt_memcmp(ih, "RIFX", 4);
    if ((!be && xx_rt_memcmp(ih, "XFIR", 4)) || !dp_tag(ih + 8, "APPL", be) || !dp_tag(ih + 12, "imap", be) ||
        dp_u32(ih + 16, be) != 24U || dp_u32(ih + 20, be) != 1U)
        return false;
    mm = dp_u32(ih + 24, be);
    if (mm != appl + 44U || !dp_read(f, mm, mh, 32, end) || !dp_tag(mh, "mmap", be)) return false;
    cap = dp_u32(mh + 12, be);
    used = dp_u32(mh + 16, be);
    if (used <= 5U || used > cap || cap > DP_MAX_ENTRIES || dp_u16(mh + 8, be) != 24U || dp_u16(mh + 10, be) != 20U ||
        dp_u32(mh + 4, be) != 24U + 20U * cap || !dp_range(mm, 32U + 20U * cap, end))
        return false;
    table_bytes = (uint64_t)used * sizeof(*entries);
    if (!dp_budget(f, s, 0, table_bytes)) return false;
    entries = (dp_entry *)xx_mem_calloc(used, sizeof(*entries));
    if (!entries) return false;
    for (i = 0; i < used; ++i) {
        if (dp_stop(pd) || !dp_read(f, mm + 32U + (uint64_t)i * 20U, raw, 20, end)) goto done;
        for (j = 0; j < 4; ++j) entries[i].tag[j] = raw[be ? j : 3U - j];
        entries[i].size = dp_u32(raw + 4, be);
        entries[i].offset = dp_u32(raw + 8, be);
    }
    if (xx_rt_memcmp(entries[0].tag, "RIFX", 4) || entries[0].offset != appl || entries[0].size != dp_u32(ih + 4, be) ||
        xx_rt_memcmp(entries[1].tag, "imap", 4) || entries[1].offset != appl + 12U || entries[1].size != 24U ||
        xx_rt_memcmp(entries[2].tag, "mmap", 4) || entries[2].offset != mm || entries[2].size != 24U + 20U * cap ||
        xx_rt_memcmp(entries[3].tag, "List", 4) || xx_rt_memcmp(entries[4].tag, "Dict", 4)) goto done;
    logical = 12;
    cursor = appl + 12U;
    for (i = 1; i < used; ++i) {
        dp_entry *e = entries + i;
        if (dp_stop(pd) || e->offset != cursor) goto done;
        logical += 8U + (uint64_t)e->size + (e->size & 1U);
        if (!xx_rt_memcmp(e->tag, "File", 4)) {
            if (e->size < 12U || !dp_range(cursor, e->size, end)) goto done;
            cursor += e->size;
            ++files;
        } else {
            if ((xx_rt_memcmp(e->tag, "imap", 4) && xx_rt_memcmp(e->tag, "mmap", 4) && xx_rt_memcmp(e->tag, "List", 4) &&
                 xx_rt_memcmp(e->tag, "Dict", 4) && xx_rt_memcmp(e->tag, "BadD", 4)) ||
                !dp_read(f, cursor, h, 8, end) || !dp_tag(h, (const char *)e->tag, be) || dp_u32(h + 4, be) != e->size ||
                !dp_range(cursor, 8U + (uint64_t)e->size, end)) goto done;
            cursor += 8U + (uint64_t)e->size;
        }
        if (i + 1U < used) cursor += !xx_rt_memcmp(entries[i + 1U].tag, "File", 4) ? cursor & 1U : e->size & 1U;
    }
    if (appended) {
        if (cursor > n - 4U || !dp_read(f, cursor, h, 4, n) || dp_u32(h, false) != overlay) goto done;
        end = cursor;
    }
    if (cursor != end || (uint64_t)dp_u32(ih + 4, be) + 8U != logical) goto done;
    lp = (uint64_t)entries[3].offset + 8U;
    dp = (uint64_t)entries[4].offset + 8U;
    dend = dp + entries[4].size;
    if (entries[3].size < 20U || entries[4].size < 36U || !dp_read(f, lp, lh, 20, end) || !dp_read(f, dp, dh, 36, dend)) goto done;
    names = dp_u32(dh + 16, be);
    if (names != files || dp_u32(lh + 8, be) != files || dp_u32(lh + 12, be) != files || entries[3].size != 20U + files * 8U ||
        dp_u16(lh + 16, be) != 20U || dp_u16(lh + 18, be) != 8U || dp_u32(dh, be) != 28U + names * 8U ||
        dp_u32(dh + 20, be) != names || dp_u16(dh + 24, be) != 28U || dp_u16(dh + 26, be) != 8U) goto done;
    stringbase = dp + 8U + dp_u32(dh, be);
    if (stringbase + dp_u32(dh + 4, be) != dend) goto done;
    /* Resolve Dict hash buckets to List ordinals; map each ordinal directly
     * onto its mmap File entry. Duplicate bucket/member links are invalid. */
    for (i = 0; i < names; ++i) {
        uint32_t ordinal, entry, kind, z;
        uint64_t q;
        if (dp_stop(pd) || !dp_read(f, dp + 36U + (uint64_t)i * 8U, h, 8, stringbase)) goto done;
        q = stringbase + dp_u32(h, be);
        ordinal = dp_u32(h + 4, be);
        if (ordinal >= names || q < stringbase + 20U || !dp_read(f, q, h, 4, dend)) goto done;
        z = dp_u32(h, be);
        if (!z || z > 4096U || !dp_range(q + 4U, z, dend) || q + 4U > UINT32_MAX ||
            !dp_read(f, lp + 20U + (uint64_t)ordinal * 8U, h, 8, lp + entries[3].size)) goto done;
        entry = dp_u32(h, be);
        kind = dp_u32(h + 4, be);
        if (entry >= used || kind > 2U || entries[entry].linked || xx_rt_memcmp(entries[entry].tag, "File", 4)) goto done;
        entries[entry].linked = true;
        entries[entry].name_at = (uint32_t)(q + 4U);
        entries[entry].name_size = z;
        entries[entry].kind = kind;
    }
    for (i = 1; i < used; ++i) {
        dp_entry *e = entries + i;
        uint64_t p = e->offset, z = e->size, total, limit;
        char name[4102];
        bool movie_be;
        if (dp_stop(pd)) goto done;
        if (!xx_rt_memcmp(e->tag, "BadD", 4) && !dp_add(f, s, "BadD.bin", p, z + 8U, table_bytes)) goto done;
        if (xx_rt_memcmp(e->tag, "File", 4)) continue;
        if (!e->linked || !dp_read(f, e->name_at, name, e->name_size, dend)) goto done;
        j = e->name_size;
        while (j && !name[j - 1U]) --j;
        if (!j || xx_rt_memchr(name, 0, j)) goto done;
        name[j] = 0;
        if (!dp_read(f, p, h, e->kind == 2U ? 49U : 12U, p + z)) goto done;
        if (e->kind == 2U) {
            if (xx_rt_memcmp(h, "RIFF", 4) || xx_rt_memcmp(h + 8, "XtraFILE", 8) ||
                (uint64_t)dp_u32(h + 4, true) + 8U != z || (uint64_t)dp_u32(h + 16, true) + 20U != z ||
                dp_u32(h + 20, true) != 28U || !dp_u32(h + 32, true) || (uint64_t)dp_u32(h + 40, true) + 48U != z || h[48] != 0x78U) goto done;
            xx_rt_memcpy(name + j, ".riff", 6);
            if (!dp_add(f, s, name, p, z, table_bytes)) goto done;
        } else {
            movie_be = !xx_rt_memcmp(h, "RIFX", 4);
            if ((!movie_be && xx_rt_memcmp(h, "XFIR", 4)) ||
                (!dp_tag(h + 8, "MV93", movie_be) && !dp_tag(h + 8, "MC95", movie_be) &&
                 !dp_tag(h + 8, "FGDM", movie_be) && !dp_tag(h + 8, "FGDC", movie_be))) goto done;
            total = (uint64_t)dp_u32(h + 4, movie_be) + 8U;
            limit = i + 1U < used ? entries[i + 1U].offset : end;
            /* An odd-sized last movie: its RIFX length counts the pad byte,
             * which is not stored in front of the trailer. */
            if (i + 1U == used && total == z + 1U && (z & 1U) && p + z == limit) total = z;
            if ((total != z && (!(z & 1U) || total != z + 1U)) || !dp_range(p, total, limit) ||
                !dp_add(f, s, name, p, total, table_bytes)) goto done;
            ++movies;
        }
    }
    if (appended && movies != 0 && n - end > 4U && !dp_add(f, s, "appended.bin", end + 4U, n - end - 4U, table_bytes)) goto done;
    ok = movies != 0 && !dp_stop(pd);
    s->size = available;
done:
    xx_mem_free(entries);
    return ok;
}

Abstractformat *xx_director_projector_create(xx_io_device *d, int64_t base)
{
    Abstractformat *f = (Abstractformat *)xx_mem_alloc(sizeof(*f));
    if (f) {
        xx_mem_zero(f, sizeof(*f));
        pm_init(f, d, base, XX_FILE_TYPE_DIRECTOR_PROJECTOR, "exe");
        xx_format_set_version(f, "PJ01");
    }
    return f;
}
void xx_director_projector_free(Abstractformat *f)
{
    if (f) {
        xx_format_cleanup_extra_parameters(f);
        xx_mem_free(f);
    }
}
xx_file_type_t xx_director_projector_detect(xx_io_device *d, int64_t base)
{
    Abstractformat *f;
    xx_file_type_t type = XX_FILE_TYPE_UNKNOWN;
    int64_t cursor;
    if (!d || base < 0 || xx_io_size(d) < base || (cursor = xx_io_tell(d)) < 0) return type;
    f = xx_director_projector_create(d, base);
    if (f) {
        if (pm_valid(f, NULL)) type = XX_FILE_TYPE_DIRECTOR_PROJECTOR;
        xx_director_projector_free(f);
    }
    if (xx_io_seek64(d, cursor, SEEK_SET)) return XX_FILE_TYPE_UNKNOWN;
    return type;
}
