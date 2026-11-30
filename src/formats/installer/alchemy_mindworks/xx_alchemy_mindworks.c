/* Copyright (c) 2026 hors <horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * FILEDATA/101 installers: a standard ZIP stored in a PE resource. The PE
 * resource tree locates the archive; ZIP sizes and CRCs authenticate members.
 * Programs and installation scripts are never executed. */
#include "xxfclib/formats/installer/alchemy_mindworks/xx_alchemy_mindworks.h"
#include "../../xx_legacy_archive.h"
#include "xxfclib/algo/deflate/xx_deflate.h"

typedef struct am_image {
    xx_io_device *device;
    int64_t base;
    uint64_t size;
    const uint8_t *memory;
    uint8_t sections[96U * 40U];
    unsigned count;
    uint32_t resource, resource_size;
} am_image;
static uint32_t am_u32(const uint8_t *p) { return xx_data_get_u32(p, 4, 0, false); }
static uint16_t am_u16(const uint8_t *p) { return xx_data_get_u16(p, 2, 0, false); }
static bool am_read(am_image *v, uint64_t at, void *p, size_t n)
{
    if (at > v->size || n > v->size - at) return false;
    if (v->memory) { xx_rt_memcpy(p, v->memory + (size_t)at, n); return true; }
    return at <= INT64_MAX && xx_io_read_at(v->device, v->base + (int64_t)at, p, n);
}
static bool am_rva(am_image *v, uint32_t rva, uint32_t n, uint32_t *out)
{
    unsigned i;
    for (i = 0; i < v->count; ++i) {
        const uint8_t *s = v->sections + i * 40U;
        uint32_t va = am_u32(s + 12), size = am_u32(s + 16), off = am_u32(s + 20);
        uint64_t p;
        if (rva < va || rva - va > size || n > size - (rva - va)) continue;
        p = (uint64_t)off + rva - va;
        if (p > UINT32_MAX || p > v->size || n > v->size - p) return false;
        *out = (uint32_t)p;
        return true;
    }
    return false;
}
static bool am_resource_read(am_image *v, uint32_t at, void *p, size_t n)
{
    return at <= v->resource_size && n <= v->resource_size - at && am_read(v, (uint64_t)v->resource + at, p, n);
}
/* Select one level of the resource directory. A NULL name and UINT32_MAX id
 * select the sole language entry. Every directory walk has a fixed bound. */
static bool am_child(am_image *v, uint32_t dir, const char *name, uint32_t id, bool directory, uint32_t *out)
{
    uint8_t h[16], e[8], text[18];
    uint32_t i, count, hits = 0, selected = 0;
    if (!am_resource_read(v, dir, h, sizeof(h))) return false;
    count = (uint32_t)am_u16(h + 12) + am_u16(h + 14);
    if (!count || count > 256U || dir > UINT32_MAX - 16U - count * 8U) return false;
    for (i = 0; i < count; ++i) {
        uint32_t key, child;
        bool match = false;
        if (!am_resource_read(v, dir + 16U + i * 8U, e, sizeof(e))) return false;
        key = am_u32(e); child = am_u32(e + 4);
        if (name) {
            unsigned j;
            if (!(key & 0x80000000U)) continue;
            if (!am_resource_read(v, key & 0x7fffffffU, text, sizeof(text))) return false;
            if (am_u16(text) != 8U) continue;
            match = true;
            for (j = 0; j < 8U; ++j) if (text[2U + j * 2U] != (uint8_t)name[j] || text[3U + j * 2U]) match = false;
        } else match = !(key & 0x80000000U) && (id == UINT32_MAX || key == id);
        if (!match) continue;
        if (((child & 0x80000000U) != 0) != directory) return false;
        selected = child & 0x7fffffffU;
        ++hits;
    }
    if (hits != 1U) return false;
    *out = selected;
    return true;
}
static bool am_locate(am_image *v, uint32_t *offset, uint32_t *size)
{
    uint8_t mz[64], nt[24], opt[136], data[16], tag[4];
    uint32_t pe, dir, leaf, dd;
    uint16_t opts, magic;
    if (!am_read(v, 0, mz, sizeof(mz)) || mz[0] != 'M' || mz[1] != 'Z') return false;
    pe = am_u32(mz + 60);
    if (pe < 64U || pe > 0x10000U || !am_read(v, pe, nt, sizeof(nt)) || am_u32(nt) != 0x00004550U) return false;
    v->count = am_u16(nt + 6); opts = am_u16(nt + 20);
    if (!v->count || v->count > 96U || opts < 120U || !am_read(v, (uint64_t)pe + 24U, opt, opts < sizeof(opt) ? opts : sizeof(opt))) return false;
    magic = am_u16(opt);
    dd = magic == 0x10bU ? 112U : magic == 0x20bU ? 128U : 0U;
    if (!dd || opts < dd + 8U || am_u32(opt + dd - 20U) < 3U ||
        !am_read(v, (uint64_t)pe + 24U + opts, v->sections, v->count * 40U)) return false;
    v->resource_size = am_u32(opt + dd + 4U);
    if (v->resource_size < 16U || !am_rva(v, am_u32(opt + dd), v->resource_size, &v->resource) ||
        !am_child(v, 0, "FILEDATA", 0, true, &dir) || !am_child(v, dir, NULL, 101U, true, &dir) ||
        !am_child(v, dir, NULL, UINT32_MAX, false, &leaf) || !am_resource_read(v, leaf, data, sizeof(data))) return false;
    *size = am_u32(data + 4);
    return *size >= 22U && am_rva(v, am_u32(data), *size, offset) && am_read(v, *offset, tag, sizeof(tag)) && am_u32(tag) == 0x04034b50U;
}
bool xx_alchemy_mindworks_has_candidate_device(xx_io_device *device, int64_t base)
{
    am_image v;
    int64_t saved, length;
    uint32_t offset, size;
    bool ok;
    if (!device || base < 0 || (saved = xx_io_tell(device)) < 0 || (length = xx_io_total_size(device)) < base) return false;
    xx_mem_zero(&v, sizeof(v)); v.device = device; v.base = base; v.size = (uint64_t)(length - base);
    ok = am_locate(&v, &offset, &size);
    return xx_io_seek64(device, saved, SEEK_SET) == 0 && ok;
}
static bool am_device_name(const uint8_t *p, size_t n)
{
    char stem[9];
    size_t i = 0;
    while (i < n && p[i] != '.' && i < sizeof(stem) - 1U) {
        stem[i] = (char)(p[i] >= 'a' && p[i] <= 'z' ? p[i] - 'a' + 'A' : p[i]);
        ++i;
    }
    if (i < n && p[i] != '.') return false;
    while (i && stem[i - 1U] == ' ') --i;
    stem[i] = 0;
    if (!xx_rt_strcmp(stem, "CON") || !xx_rt_strcmp(stem, "PRN") || !xx_rt_strcmp(stem, "AUX") ||
        !xx_rt_strcmp(stem, "NUL") || !xx_rt_strcmp(stem, "CONIN$") || !xx_rt_strcmp(stem, "CONOUT$")) return true;
    return i == 4U && (!xx_rt_memcmp(stem, "COM", 3U) || !xx_rt_memcmp(stem, "LPT", 3U)) && stem[3] >= '1' && stem[3] <= '9';
}
static bool am_name(char *out, size_t cap, const uint8_t *p, size_t n)
{
    size_t i, start = 0;
    if (!n || n >= cap || p[0] == '/' || p[0] == '\\') return false;
    for (i = 0; i <= n; ++i) {
        unsigned c = i == n ? 0U : p[i];
        if (i < n && (c < 32U || c >= 127U || c == ':' || c == '<' || c == '>' || c == '"' || c == '|' || c == '?' || c == '*')) return false;
        if (!c || c == '/' || c == '\\') {
            size_t z = i - start;
            if (!z || (z == 1U && p[start] == '.') || (z == 2U && p[start] == '.' && p[start + 1U] == '.') ||
                p[i - 1U] == '.' || p[i - 1U] == ' ' || am_device_name(p + start, z)) return false;
            start = i + 1U;
        }
        out[i] = c == '\\' ? '/' : (char)c;
    }
    return true;
}
static bool am_parse(Abstractformat *f, pm_stream *s, ac_blob *b)
{
    am_image v;
    uint32_t offset, size, end, at, count, cd_size, cd_at, i;
    const uint8_t *zip;
    bool found = false;
    xx_mem_zero(&v, sizeof(v)); v.memory = b->p; v.size = b->n;
    if (!am_locate(&v, &offset, &size)) return ac_error(b, "Missing FILEDATA ZIP resource");
    zip = b->p + offset;
    /* Locate EOCD within its bounded comment window, accepting resource
     * alignment padding of up to three zero bytes after the ZIP. */
    end = size - 22U;
    for (;;) {
        if (am_u32(zip + end) == 0x06054b50U) {
            uint32_t used = end + 22U + am_u16(zip + end + 20U), j;
            if (used <= size && size - used <= 3U) {
                for (j = used; j < size && !zip[j]; ++j) {}
                if (j == size) { found = true; break; }
            }
        }
        if (!end || size - end > 65560U) break;
        --end;
    }
    if (!found || am_u16(zip + end + 4U) || am_u16(zip + end + 6U) ||
        am_u16(zip + end + 8U) != am_u16(zip + end + 10U)) return ac_error(b, "Invalid ZIP directory");
    count = am_u16(zip + end + 10U); cd_size = am_u32(zip + end + 12U); cd_at = am_u32(zip + end + 16U);
    if (!count || count > 4096U || cd_at > end || cd_size != end - cd_at) return false;
    at = cd_at;
    for (i = 0; i < count; ++i) {
        uint32_t packed, plain, crc, local, data_at, next;
        uint16_t flags, method, name_size, extra, comment;
        size_t written = 0, j;
        uint8_t *data;
        char name[1024];
        if (!ac_poll(b) || at > end || end - at < 46U || am_u32(zip + at) != 0x02014b50U) return false;
        flags = am_u16(zip + at + 8U); method = am_u16(zip + at + 10U); crc = am_u32(zip + at + 16U);
        packed = am_u32(zip + at + 20U); plain = am_u32(zip + at + 24U); name_size = am_u16(zip + at + 28U);
        extra = am_u16(zip + at + 30U); comment = am_u16(zip + at + 32U); local = am_u32(zip + at + 42U);
        next = 46U + (uint32_t)name_size + extra + comment;
        if ((flags & ~0x0808U) || (method != 0U && method != 8U) || am_u16(zip + at + 34U) || next > end - at ||
            !am_name(name, sizeof(name), zip + at + 46U, name_size)) return ac_error(b, "Unsupported ZIP flags, method or path");
        for (j = 0; j < s->count; ++j) if (pm_same_path(s->items[j].display_name, name)) return false;
        if (local > cd_at || cd_at - local < 30U || am_u32(zip + local) != 0x04034b50U || am_u16(zip + local + 6U) != flags ||
            am_u16(zip + local + 8U) != method || am_u16(zip + local + 26U) != name_size) return false;
        data_at = 30U + (uint32_t)name_size + am_u16(zip + local + 28U);
        if (data_at > cd_at - local || packed > cd_at - local - data_at ||
            xx_rt_memcmp(zip + local + 30U, zip + at + 46U, name_size)) return false;
        if (!(flags & 8U) && (am_u32(zip + local + 14U) != crc || am_u32(zip + local + 18U) != packed || am_u32(zip + local + 22U) != plain)) return false;
        data = ac_alloc(b, plain);
        if (!data) return false;
        if (!method) {
            if (packed != plain) { ac_release(b, data, plain); return false; }
            xx_rt_memcpy(data, zip + local + data_at, plain);
            written = plain;
        } else if (!xx_deflate_decompress_memory(zip + local + data_at, packed, data, plain, &written, false)) {
            ac_release(b, data, plain); return ac_error(b, "ZIP DEFLATE stream damaged");
        }
        if (written != plain || (ac_crc32(data, plain, UINT32_MAX) ^ UINT32_MAX) != crc) {
            ac_release(b, data, plain); return ac_error(b, "ZIP size/CRC mismatch");
        }
        if (!ac_memory(f, s, b, "zip-member", data, plain, packed, method)) return false;
        s->items[s->count - 1U].display_name = xx_str_dup(name);
        if (!s->items[s->count - 1U].display_name) return false;
        at += next;
    }
    return at == end;
}
AC_PARSE(am_parse)
AC_DEFINE(alchemy_mindworks, XX_ALCHEMY_MINDWORKS_FILE_TYPE, "exe")

/* Cheap probe for the fast-detection table. */
xx_file_type_t xx_alchemy_mindworks_detect(xx_io_device *d, int64_t base)
{
    return xx_alchemy_mindworks_fast_detect(d, base, false) ? XX_FILE_TYPE_ALCHEMY_MINDWORKS : XX_FILE_TYPE_UNKNOWN;
}
