/* Copyright (c) 2019-2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Native implementation of the bounded SpecAbstract archive probes.
 * Format decisions only. No member traversal or file output.
 */
#include "xx_nfd_engine_archive.h"
#include "xxfclib/algo/crc/xx_crc.h"
#include "xxfclib/algo/deflate/xx_deflate.h"
#include "algo/lzma/xx_lzma_internal.h"
#include "xxfclib/xml/xx_xml.h"
#include "xxfclib/formats/archive/tpwm/xx_tpwm.h"
#include "xxfclib/formats/archive/rnc/xx_rnc.h"
#include "xxfclib/algo/unixpack/xx_unixpack.h"

#define MATCH(p, s) (xx_rt_memcmp((p), (s), sizeof(s) - 1) == 0)
#define DESC(r, ...) xx_rt_snprintf((r)->detail, sizeof((r)->detail), __VA_ARGS__)
#define VERSION(r, ...) xx_rt_snprintf((r)->version, sizeof((r)->version), __VA_ARGS__)
#define MIB 1048576U

typedef struct {
    xx_nfd_binary_state *state;
    xx_pd_struct *pd;
    uint64_t size;
    size_t remaining, reads;
    bool failed, wrapper;
    char version[96], detail[256];
    const char *token, *name;
    uint8_t h[512];
} probe;

static bool read_at(probe *r, uint64_t pos, void *dst, size_t bytes)
{
    if (r->failed || xx_pd_is_stopped(r->pd) || !span(pos, bytes, r->size) || bytes > r->remaining || !r->reads) return false;
    r->remaining -= bytes;
    --r->reads;
    if (bytes && !xx_io_read_at(r->state->device, (int64_t)pos, dst, bytes)) {
        r->failed = true;
        xx_pd_set_error(r->pd, XXFC_ERR_IO, "Cannot read NFD archive header");
        return false;
    }
    return true;
}

static uint8_t *read_block(probe *r, uint64_t pos, size_t bytes)
{
    uint8_t *buf;
    if (!span(pos, bytes, r->size) || bytes > r->remaining || r->failed || xx_pd_is_stopped(r->pd)) return NULL;
    buf = xx_rt_malloc(bytes + 1);
    if (!buf) {
        xx_pd_set_error(r->pd, XXFC_ERR_OUT_OF_MEMORY, "Cannot allocate NFD archive header");
        r->failed = true;
        return NULL;
    }
    if (!read_at(r, pos, buf, bytes)) {
        xx_rt_free(buf);
        return NULL;
    }
    buf[bytes] = 0;
    return buf;
}

static bool zeros(const uint8_t *p, size_t n)
{
    while (n--)
        if (*p++) return false;
    return true;
}
static bool power2(uint64_t n) { return n && !(n & (n - 1)); }
static uint32_t checksum(const uint8_t *p, size_t n) { return xx_crc32(XX_CRC_TYPE_CRC32, p, n); }
static bool identify(probe *r, const char *token, const char *name, const char *version, const char *detail)
{
    r->token = token ? token : name;
    r->name = name ? name : xx_nfd_record_name(token);
    if (version) VERSION(r, "%s", version);
    if (detail) DESC(r, "%s", detail);
    return true;
}
static bool number(const uint8_t *p, size_t n, unsigned base, uint64_t *out, bool padded)
{
    uint64_t value = 0;
    size_t i;
    if (padded) {
        while (n && (*p == ' ' || !*p)) {
            ++p;
            --n;
        }
        while (n && (p[n - 1] == ' ' || !p[n - 1]))
            --n;
    }
    if (!n) return false;
    for (i = 0; i < n; ++i) {
        unsigned ch = p[i];
        unsigned digit = (ch >= '0' && ch <= '9') ? ch - '0' : ((ch | 32) >= 'a' && (ch | 32) <= 'f') ? (ch | 32) - 'a' + 10 : 16;
        if (digit >= base || value > (UINT64_MAX - digit) / base) return false;
        value = value * base + digit;
    }
    *out = value;
    return true;
}

static bool sum_valid(const uint8_t *p, size_t size, size_t field)
{
    size_t i;
    uint32_t sum = 0;
    for (i = 0; i < size; ++i)
        if (i < field || i >= field + 4) sum += p[i];
    return ~sum == be32(p + field);
}

static bool disk_footer(probe *r)
{
    uint8_t h[512];
    uint64_t end = r->size - 512;
    if (r->size < 512 || !read_at(r, end, h, sizeof(h))) return false;
    if (MATCH(h, "koly")) {
        uint64_t data = be64(h + 24), size = be64(h + 32), pos = be64(h + 216), len = be64(h + 224);
        uint8_t *xml;
        xx_xml reader;
        bool plist = false, key = false, blkx = false, valid;
        unsigned i;
        if (be32(h + 4) != 4 || be32(h + 8) != 512 || be32(h + 56) != 1 || be32(h + 60) != 1 || !be64(h + 492) || !size || !span(data, size, end) || !len ||
            len > 262144 || pos < data + size || !span(pos, len, end) || !span(be64(h + 40), be64(h + 48), end))
            return false;
        for (i = 80; i <= 352; i += 272)
            if (be32(h + i + 4) > 1024 || (be32(h + i) == 2 && be32(h + i + 4) != 32)) return false;
        xml = read_block(r, pos, (size_t)len);
        if (!xml) return false;
        xx_xml_init(&reader, xml, (size_t)len);
        while (xx_xml_next(&reader) && !xx_pd_is_stopped(r->pd) && xx_xml_depth(&reader) <= 64) {
            if (xx_xml_type(&reader) == XX_XML_START) {
                if (xx_xml_depth(&reader) == 1) plist = !xx_rt_strcmp(xx_xml_name(&reader), "plist");
                key = !xx_rt_strcmp(xx_xml_name(&reader), "key");
            } else if (xx_xml_type(&reader) == XX_XML_TEXT && key && !xx_rt_strcmp(xx_xml_text(&reader), "blkx"))
                blkx = true;
            else
                key = false;
        }
        valid = plist && blkx && !xx_xml_failed(&reader) && xx_xml_depth(&reader) == 0;
        xx_xml_cleanup(&reader);
        xx_rt_free(xml);
        return valid && identify(r, NULL, "Apple Disk Image (UDIF)", "4", "XML metadata; format revision");
    }
    if (r->size >= 1024 && !(r->size % 512) && MATCH(h, "conectix") && be32(h + 12) == 65536 && sum_valid(h, 512, 64)) {
        uint32_t kind = be32(h + 60);
        uint64_t size = be64(h + 48), next = be64(h + 16);
        if (!size || size % 512 || !(be32(h + 8) & 2)) return false;
        if (kind == 2) {
            if (next != UINT64_MAX || size != end) return false;
        } else if (kind == 3 || kind == 4) {
            uint8_t d[1024];
            uint64_t n, block, bat;
            if (next % 512 || !span(next, 1024, end) || !read_at(r, next, d, 1024) || !MATCH(d, "cxsparse") || be64(d + 8) != UINT64_MAX ||
                be32(d + 24) != 65536 || !sum_valid(d, 1024, 36))
                return false;
            n = be32(d + 28);
            block = be32(d + 32);
            bat = be64(d + 16);
            if (!power2(block) || block < 512 || n < (size - 1) / block + 1 || bat % 512 || !span(bat, n * 4, end)) return false;
        } else
            return false;
        DESC(r, "%s; checksummed format header", kind == 2 ? "fixed" : kind == 3 ? "dynamic" : "differencing");
        return identify(r, NULL, "VHD", "1.0", NULL);
    }
    return false;
}

static bool crc32c_valid(uint8_t *buf, size_t n)
{
    uint32_t expected = le32(buf + 4);
    xx_rt_memset(buf + 4, 0, 4);
    return xx_crc32(XX_CRC_TYPE_CRC32C, buf, n) == expected;
}

static bool vhdx_regions(probe *r, uint8_t *table)
{
    uint32_t count = le32(table + 8), i, sector = 0, flags = 0;
    uint64_t meta = 0, bytes = 0, disk = 0;
    bool bat = false, params = false;
    if (!count || count > 2047 || le32(table + 12)) return false;
    for (i = 0; i < count; ++i) {
        const uint8_t *entry = table + 16 + i * 32;
        uint64_t off = le64(entry + 16), len = le32(entry + 24);
        unsigned j;
        if (!off || off % MIB || !len || len % MIB || !span(off, len, r->size) || le32(entry + 28) > 1 || xx_pd_is_stopped(r->pd)) return false;
        for (j = 0; j < i; ++j) {
            const uint8_t *other = table + 16 + j * 32;
            uint64_t start = le64(other + 16);
            if (off < start + le32(other + 24) && start < off + len) return false;
        }
        if (MATCH(entry, "\x66\x77\xc2\x2d\x23\xf6\x00\x42\x9d\x64\x11\x5e\x9b\xfd\x4a\x08")) {
            if (bat) return false;
            bat = true;
        }
        if (MATCH(entry, "\x06\xa2\x7c\x8b\x90\x47\x9a\x4b\xb8\xfe\x57\x5f\x05\x0f\x88\x6e")) {
            if (meta) return false;
            meta = off;
            bytes = len;
        }
    }
    if (!bat || !meta || !read_at(r, meta, table, 65536) || !MATCH(table, "metadata") || le16(table + 8)) return false;
    count = le16(table + 10);
    if (!count || count > 2047) return false;
    for (i = 0; i < count; ++i) {
        const uint8_t *entry = table + 32 + i * 32;
        uint64_t off = le32(entry + 16), len = le32(entry + 20);
        uint8_t value[8];
        if ((len ? off < 65536 : off != 0) || !span(off, len, bytes) || len > MIB) return false;
        if (MATCH(entry, "\x24\x42\xa5\x2f\x1b\xcd\x76\x48\xb2\x11\x5d\xbe\xd8\x3b\xf4\xb8")) {
            if (disk || len != 8 || !read_at(r, meta + off, value, 8)) return false;
            disk = le64(value);
        } else if (MATCH(entry, "\x37\x67\xa1\xca\x36\xfa\x43\x4d\xb3\xb6\x33\xf0\xaa\x44\xe7\x6b")) {
            if (params || len != 8 || !read_at(r, meta + off, value, 8) || !power2(le32(value)) || le32(value) < MIB || le32(value) > 256 * MIB) return false;
            params = true;
            flags = le32(value + 4);
        } else if (MATCH(entry, "\x1d\xbf\x41\x81\x6f\xa9\x09\x47\xba\x47\xf2\x33\xa8\xfa\xab\x5f")) {
            if (sector || len != 4 || !read_at(r, meta + off, value, 4)) return false;
            sector = le32(value);
        }
    }
    return disk && params && (sector == 512 || sector == 4096) && !(disk % sector) &&
           identify(r, NULL, "VHDX", "1",
                    flags & 2   ? "differencing"
                    : flags & 1 ? "fixed"
                                : "dynamic");
}

static bool vhdx(probe *r)
{
    uint8_t a[4096], b[4096], *cur;
    bool va, vb;
    unsigned off;
    uint64_t log, bytes;
    if (!MATCH(r->h, "vhdxfile") || r->size < MIB) return false;
    va = read_at(r, 65536, a, 4096) && MATCH(a, "head") && crc32c_valid(a, 4096);
    vb = read_at(r, 131072, b, 4096) && MATCH(b, "head") && crc32c_valid(b, 4096);
    if ((!va && !vb) || (va && vb && le64(a + 8) == le64(b + 8))) return false;
    cur = va && (!vb || le64(a + 8) > le64(b + 8)) ? a : b;
    log = le64(cur + 72);
    bytes = le32(cur + 68);
    if (le16(cur + 64) || le16(cur + 66) != 1 || !bytes || bytes % MIB || !log || log % MIB || !span(log, bytes, r->size)) return false;
    for (off = 196608; off <= 262144; off += 65536) {
        uint8_t *table = read_block(r, off, 65536);
        bool valid = table && MATCH(table, "regi") && crc32c_valid(table, 65536) && vhdx_regions(r, table);
        xx_rt_free(table);
        if (valid) return true;
    }
    return false;
}

static bool qcow(probe *r)
{
    const uint8_t *h = r->h;
    uint32_t v = be32(h + 4), bits = be32(h + 20), n = be32(h + 16), header = v == 3 ? be32(h + 100) : 72;
    uint64_t size = be64(h + 24), cluster, backing = be64(h + 8), l1 = be64(h + 40), refs = be64(h + 48), entries = be32(h + 36), blocks = be32(h + 56);
    uint64_t features = v == 3 ? be64(h + 72) : 0, cover;
    if (r->size < 104 || !MATCH(h, "QFI\xfb") || (v != 2 && v != 3) || bits < 9 || bits > 21 || !size || be32(h + 32) > 2) return false;
    cluster = UINT64_C(1) << bits;
    if (!entries || !blocks || !l1 || !refs || l1 % cluster || refs % cluster || !span(l1, entries * 8, r->size) || !span(refs, blocks * cluster, r->size))
        return false;
    if (backing && (!n || n > 1023 || backing < header || !span(backing, n, cluster) || !span(backing, n, r->size))) return false;
    if (v == 3 && (header < 104 || header % 8 || header > cluster || header > r->size || be32(h + 96) > 6)) return false;
    cover = cluster * (cluster / ((features & 16) ? 16 : 8));
    if (((features & 16) && bits < 14) || entries < (size - 1) / cover + 1) return false;
    if (be32(h + 60) && (!be64(h + 64) || be64(h + 64) % 8 || !span(be64(h + 64), 40, r->size))) return false;
    if ((features & 8) && (header < 112 || h[104] != 1)) return false;
    return identify(r, NULL, "QCOW2", v == 3 ? "3" : "2", features & 8 ? "Zstandard compressed clusters" : "");
}

static bool vdi(probe *r)
{
    const uint8_t *h = r->h;
    uint64_t header = le32(h + 72), map = le32(h + 340), data = le32(h + 344), size = le64(h + 368), blocks = le32(h + 384), allocated = le32(h + 388),
             block = le32(h + 376);
    unsigned type = le32(h + 76);
    if (r->size < 456 || le32(h + 64) != 0xbeda107f || le32(h + 68) != 0x10001 || header < 384 || !span(72, header, r->size) || !type || type > 4 ||
        le32(h + 360) != 512 || !size || size % 512 || !power2(block) || block < 512 || !blocks || allocated > blocks || blocks != (size - 1) / block + 1 ||
        map < 72 + header || !span(map, blocks * 4, data) || data > r->size || allocated > (r->size - data) / (block + le32(h + 380)) ||
        (type == 2 && allocated != blocks))
        return false;
    return identify(r, NULL, "VirtualBox Disk Image (VDI)", "1.1", type == 1 ? "dynamic" : type == 2 ? "fixed" : "differencing");
}

static bool vmdk(probe *r)
{
    const uint8_t *h = r->h;
    uint64_t capacity = le64(h + 12), grain = le64(h + 20), dir = le64(h + 56), sectors = r->size / 512, tables;
    unsigned v = le32(h + 4), flags = le32(h + 8), entries = le32(h + 44);
    uint8_t footer[512];
    if (r->size < 512) return false;
    if (le64(h) == 0xcafebabe) {
        unsigned i;
        if (le64(h + 8) != UINT64_C(0x200000001) || !le64(h + 16) || le64(h + 24) != 8 || le64(h + 32) != 64 || !zeros(h + 40, 40)) return false;
        for (i = 80; i < 192; i += 16)
            if (!le64(h + i + 8) || !span(le64(h + i), le64(h + i + 8), sectors)) return false;
        return le64(h + 88) == 1 && le64(h + 192) <= sectors && le64(h + 200) >= le64(h + 16) && read_at(r, le64(h + 80) * 512, footer, 512) &&
               le64(footer) == 0xcafecafe && identify(r, NULL, "VMDK", "0x0000000200000001", "SESparse; extent format revision");
    }
    if (!MATCH(h, "KDMV") || v < 1 || v > 3 || !capacity || !power2(grain) || grain < 8 || !power2(entries) || entries > 65536 || !le64(h + 64) ||
        le64(h + 64) > sectors || (le64(h + 36) && (!le64(h + 28) || !span(le64(h + 28), le64(h + 36), sectors))) ||
        ((flags & 1) && !MATCH(h + 73, "\n \r\n")) || le16(h + 77) > 1)
        return false;
    tables = (capacity - 1) / grain / entries + 1;
    if (dir == UINT64_MAX) {
        if (!(flags & 0x20000) || r->size < 1536 || !read_at(r, r->size - 1024, footer, 512) || !MATCH(footer, "KDMV") || le32(footer + 4) != v ||
            le64(footer + 12) != capacity)
            return false;
        dir = le64(footer + 56);
    }
    if (!dir || !span(dir, (tables + 127) / 128, sectors)) return false;
    VERSION(r, "%u", v);
    return identify(r, NULL, "VMDK", NULL, flags & 0x10000 ? "compressed sparse extent" : "sparse extent");
}

static bool ar_archive(probe *r)
{
    static const unsigned offsets[] = {16, 28, 34, 40, 48};
    uint64_t off = 8;
    unsigned count = 0;
    bool deb = false, control = false, data = false;
    if (r->size < 8 || !MATCH(r->h, "!<arch>\n")) return false;
    while (off < r->size && count < 4096) {
        uint8_t h[60], v[4];
        uint64_t len, tmp;
        size_t i, n = 16;
        if (!read_at(r, off, h, 60) || !MATCH(h + 58, "`\n") || !number(h + 48, 10, 10, &len, true) || !span(off + 60, len, r->size)) return false;
        for (i = 0; i < 4; ++i) {
            unsigned k = offsets[i];
            while (k < offsets[i + 1] && h[k] == ' ')
                ++k;
            if (k < offsets[i + 1] && !number(h + k, offsets[i + 1] - k, i == 3 ? 8 : 10, &tmp, true)) return false;
        }
        while (n && h[n - 1] == ' ')
            --n;
        if (!n || (MATCH(h, "#1/") && (!number(h + 3, n - 3, 10, &tmp, false) || !tmp || tmp > len || tmp > 4096))) return false;
        if (n > 1 && h[n - 1] == '/') --n;
        h[n] = 0;
        if (!count && n == 13 && MATCH(h, "debian-binary") && len == 4) deb = read_at(r, off + 60, v, 4) && MATCH(v, "2.0\n");
        if (MATCH(h, "control.tar") && (!h[11] || h[11] == '.')) control = true;
        if (MATCH(h, "data.tar") && (!h[8] || h[8] == '.')) data = true;
        off += 60 + len;
        if ((len & 1) && (!read_at(r, off++, v, 1) || v[0] != '\n')) return false;
        ++count;
    }
    if (off != r->size && !span(off, 60, r->size)) return false;
    return deb && control && data ? identify(r, "DEB", "Debian package", "2.0", "ar container") : identify(r, "AR", NULL, "", "Unix archive");
}

static bool cpio(probe *r)
{
    const bool crc = MATCH(r->h, "070702"), newc = crc || MATCH(r->h, "070701"), odc = MATCH(r->h, "070707"), big = be16(r->h) == 070707;
    const unsigned size = newc ? 110 : odc ? 76 : 26;
    const uint64_t mask = newc ? 3 : odc ? 0 : 1;
    uint64_t off = 0;
    unsigned rec;
    if (!newc && !odc && !big && le16(r->h) != 070707) return false;
    for (rec = 0; rec < 4096; ++rec) {
        uint8_t h[110], name[4096];
        uint64_t f[13], namesz, len, mode, links, data, kind, want = 0;
        unsigned i;
        if (!read_at(r, off, h, size) || xx_rt_memcmp(r->h, h, mask == 1 ? 2 : 6)) return false;
        if (newc) {
            for (i = 0; i < 13; ++i)
                if (!number(h + 6 + 8 * i, 8, 16, f + i, false)) return false;
            mode = f[1];
            links = f[4];
            len = f[6];
            namesz = f[11];
            want = f[12];
            if (!crc && want) return false;
        } else if (odc) {
            for (i = 0; i < 7; ++i)
                if (!number(h + 6 + 6 * i, 6, 8, f + i, false)) return false;
            if (!number(h + 48, 11, 8, f + 7, false) || !number(h + 59, 6, 8, &namesz, false) || !number(h + 65, 11, 8, &len, false)) return false;
            mode = f[2];
            links = f[5];
        } else {
            mode = xx_data_get_u16(h, size, 6, big);
            links = xx_data_get_u16(h, size, 12, big);
            namesz = xx_data_get_u16(h, size, 20, big);
            len = ((uint64_t)xx_data_get_u16(h, size, 22, big) << 16) | xx_data_get_u16(h, size, 24, big);
        }
        if (!namesz || namesz > sizeof(name) || !read_at(r, off + size, name, (size_t)namesz) || name[namesz - 1] || xx_rt_memchr(name, 0, (size_t)namesz - 1))
            return false;
        data = (off + size + namesz + mask) & ~mask;
        if (!span(data, len, r->size)) return false;
        if (namesz == 11 && MATCH(name, "TRAILER!!!"))
            return !len && identify(r, NULL, "CPIO",
                                    crc    ? "070702"
                                    : newc ? "070701"
                                    : odc  ? "070707"
                                           : "binary 070707",
                                    crc    ? "new ASCII; additive checksum"
                                    : newc ? "new ASCII"
                                    : odc  ? "old ASCII"
                                    : big  ? "big-endian"
                                           : "little-endian");
        kind = mode & 0170000;
        if (!links || (kind != 0100000 && kind != 0040000 && kind != 0120000 && kind != 0060000 && kind != 0020000 && kind != 0010000 && kind != 0140000))
            return false;
        if (crc) {
            uint32_t sum = 0;
            uint64_t done = 0;
            while (done < len) {
                size_t n = len - done > sizeof(name) ? sizeof(name) : (size_t)(len - done);
                if (!read_at(r, data + done, name, n)) return false;
                for (i = 0; i < n; ++i)
                    sum += name[i];
                done += n;
            }
            if (sum != want) return false;
        }
        off = (data + len + mask) & ~mask;
    }
    return false;
}

static bool database(probe *r)
{
    const uint8_t *h = r->h;
    uint32_t page, content, schema, encoding, header, cells;
    if (r->size < 108 || !MATCH(h, "SQLite format 3\0")) return false;
    page = be16(h + 16);
    if (page == 1) page = 65536;
    schema = be32(h + 44);
    encoding = be32(h + 56);
    if (!power2(page) || page < 512 || r->size % page || h[20] > page - 480 || !MATCH(h + 21, "\x40\x20\x20") || h[18] < 1 || h[18] > 2 || h[19] < 1 ||
        h[19] > 2 || schema > 4 || encoding > 3 || (schema && !encoding) || !zeros(h + 72, 20) ||
        (be32(h + 24) == be32(h + 92) && be32(h + 28) > r->size / page) || (h[100] != 5 && h[100] != 13))
        return false;
    cells = be16(h + 103);
    content = be16(h + 105);
    if (!content) content = 65536;
    header = h[100] == 5 ? 112 : 108;
    if (content < header + 2 * cells || content > page - h[20] || h[107] > 60 || (!schema && (cells || h[100] != 13))) return false;
    VERSION(r, "schema %u; read %u, write %u", schema, h[19], h[18]);
    DESC(r, "%u-byte pages", page);
    return identify(r, "SQLITE", "SQLite 3", NULL, NULL);
}

static bool wim(probe *r)
{
    const uint8_t *h = r->h;
    static const unsigned positions[] = {48, 72, 96, 124};
    unsigned i;
    uint32_t v = le32(h + 12), chunk = le32(h + 20);
    const uint64_t mask = UINT64_C(0x00ffffffffffffff);
    if (r->size < 208 || !MATCH(h, "MSWIM\0\0\0") || le32(h + 8) != 208 || (v != 0x10d00 && v != 0xe00) || !le16(h + 40) || le16(h + 40) > le16(h + 42) ||
        le32(h + 120) > le32(h + 44))
        return false;
    if ((le32(h + 16) & 2) ? (!power2(chunk) || chunk < 4096 || chunk > 67108864) : chunk != 0) return false;
    for (i = 0; i < 4; ++i) {
        uint64_t n = le64(h + positions[i]) & mask, off = le64(h + positions[i] + 8);
        if ((!n && off) || (n && off < 208) || !span(off, n, r->size)) return false;
    }
    if (!(le64(h + 72) & mask)) return false;
    VERSION(r, "0x%08x", v);
    DESC(r, "%u image(s); part %u/%u", le32(h + 44), le16(h + 40), le16(h + 42));
    return identify(r, NULL, "WIM", NULL, NULL);
}

static bool git_object(probe *r, uint8_t *buf, size_t n)
{
    uint8_t *zero = xx_rt_memchr(buf, 0, n < 65 ? n : 65), *space;
    uint64_t length;
    if (!zero || !(space = xx_rt_memchr(buf, ' ', (size_t)(zero - buf))) || zero <= space + 1 || (zero > space + 2 && space[1] == '0') ||
        !number(space + 1, (size_t)(zero - space - 1), 10, &length, false) || length != n - (size_t)(zero - buf) - 1)
        return false;
    *space = 0;
    if (xx_rt_strcmp((char *)buf, "blob") && xx_rt_strcmp((char *)buf, "tree") && xx_rt_strcmp((char *)buf, "commit") && xx_rt_strcmp((char *)buf, "tag"))
        return false;
    DESC(r, "%s; %u payload bytes", (char *)buf, (unsigned)length);
    return identify(r, NULL, "Git loose object", "", NULL);
}

static bool zlib_stream(probe *r)
{
    const xx_nfd_signature_row *hint;
    size_t n, got = 0, used = 0;
    uint8_t *bytes, *plain;
    bool ok = false, complete;
    if (r->size < 8 || !xx_zlib_stream_header_is_valid(r->h, 2)) return false;
    hint = xx_nfd_header_get(r->state, "ZLIB");
    if (!hint && r->size > 65536) return false;
    n = r->size > 65536 ? 65536 : (size_t)r->size;
    bytes = read_block(r, 0, n);
    if (!bytes) return false;
    plain = xx_rt_malloc(65536);
    if (!plain) {
        r->failed = true;
        xx_pd_set_error(r->pd, XXFC_ERR_OUT_OF_MEMORY, "Cannot allocate NFD zlib prefix");
    } else {
        complete = xx_zlib_stream_decode_memory_checked(bytes, n, plain, 65536, &got, &used, XX_ZLIB_STREAM_TRAILER_REQUIRED);
        if (complete && used == r->size) {
            ok = git_object(r, plain, got) || (hint && identify(r, "ZLIB", NULL, "", hint->basic.info));
        } else if (!complete && !used && hint) {
            xx_deflate_decode_status status = XX_DEFLATE_DECODE_BAD_DATA;
            size_t limit = r->size > n ? 32768 : 65536;
            /* An incomplete input prefix needs positive evidence of progress.
             * The bounded decoder distinguishes output limits from bad bytes. */
            if (!xx_zlib_stream_decode_memory_ex(bytes, n, plain, limit, &got, &status) && status == XX_DEFLATE_DECODE_LIMIT)
                ok = identify(r, "ZLIB", NULL, "", hint->basic.info);
        }
    }
    xx_rt_free(plain);
    xx_rt_free(bytes);
    return ok;
}

static bool seven_zip(probe *r)
{
    const uint8_t *h = r->h;
    uint64_t off, len;
    const char *info = "start header CRC verified";
    if (r->size < 32 || !MATCH(h, "7z\xbc\xaf\x27\x1c") || checksum(h + 12, 20) != le32(h + 8)) return false;
    off = le64(h + 12);
    len = le64(h + 20);
    if (!span(off, len, r->size - 32))
        info = "start header CRC verified; next header outside this file";
    else if (len <= MIB) {
        uint8_t *next = read_block(r, 32 + off, (size_t)len);
        bool valid = next && checksum(next, (size_t)len) == le32(h + 28);
        xx_rt_free(next);
        if (!valid) return false;
        info = len ? "header CRC verified" : "empty archive";
    }
    VERSION(r, "%u.%u", h[6], h[7]);
    return identify(r, "7Z", NULL, NULL, info);
}

static bool vint(const uint8_t *buf, size_t *pos, size_t end, uint64_t *value)
{
    unsigned i;
    *value = 0;
    for (i = 0; i < 10 && *pos < end; ++i) {
        unsigned ch = buf[(*pos)++];
        if (i == 9 && ch > 1) return false;
        *value |= (uint64_t)(ch & 127) << (7 * i);
        if (ch < 128) return true;
    }
    return false;
}

static bool rar(probe *r)
{
    const uint8_t *h = r->h;
    uint8_t *block;
    if (r->size >= 20 && MATCH(h, "Rar!\x1a\x07\0")) {
        unsigned flags = le16(h + 10), len = le16(h + 12);
        bool valid;
        if (h[9] != 0x73 || len < 13 || len > r->size - 7) return false;
        len = (flags & 2) ? 11 : len - 2;
        block = read_block(r, 9, len);
        valid = block && (checksum(block, len) & 65535) == le16(h + 7);
        xx_rt_free(block);
        if (!valid) return false;
        DESC(r, "archive header CRC verified%s%s", flags & 1 ? ", volume" : "", flags & 128 ? ", encrypted headers" : "");
        return identify(r, "RAR", NULL, "1.5-4.x", NULL);
    }
    if (r->size >= 15 && MATCH(h, "Rar!\x1a\x07\x01\0")) {
        size_t pos = 12, end;
        uint64_t len, type, flags, extra = 0, data = 0, val;
        bool valid = false;
        if (!vint(h, &pos, r->size < sizeof(r->h) ? (size_t)r->size : sizeof(r->h), &len) || len < 3 || len > MIB || len > r->size - pos) return false;
        pos -= 12;
        end = pos + (size_t)len;
        block = read_block(r, 12, end);
        if (!block) return false;
        if (checksum(block, end) != le32(h + 8) || !vint(block, &pos, end, &type) || (type != 1 && type != 4) || !vint(block, &pos, end, &flags)) goto done;
        if ((flags & 1) && !vint(block, &pos, end, &extra)) goto done;
        if ((flags & 2) && !vint(block, &pos, end, &data)) goto done;
        if (extra > end - pos || data > r->size - 12 - end) goto done;
        end -= (size_t)extra;
        if (!vint(block, &pos, end, &val)) goto done;
        if (type == 1) {
            if ((val & 2) && !vint(block, &pos, end, &val)) goto done;
        } else if (val || !vint(block, &pos, end, &val) || end - pos < 17 + ((val & 1) ? 12 : 0))
            goto done;
        valid = identify(r, "RAR", NULL, "5.0", type == 4 ? "RAR5 format; encrypted archive header CRC verified" : "RAR5 format; archive header CRC verified");
    done:
        xx_rt_free(block);
        return valid;
    }
    return false;
}

static bool lha(probe *r)
{
    const uint8_t *h = r->h;
    const bool pma = MATCH(h + 2, "-pm") && h[5] >= '0' && h[5] <= '2';
    const unsigned level = h[20], minimum = level == 0 ? 24 : level == 1 ? 27 : level == 2 ? 26 : 32;
    uint32_t size;
    char method[6] = {0};
    if (r->size < 24 || h[6] != '-' || !h[5] ||
        (!pma && !(MATCH(h + 2, "-lh") && xx_rt_strchr("0123456789abcdex", h[5])) && !(MATCH(h + 2, "-lz") && xx_rt_strchr("s45", h[5]))))
        return false;
    if (level > 3 || (pma && level) || (level == 3 && (r->size < 32 || le16(h) != 4))) return false;
    size = level < 2 ? h[0] + 2U : level == 3 ? le32(h + 24) : le16(h) + (h[23] == 'K' ? 2U : 0U);
    if (size < minimum || size > MIB || !span(size, le32(h + 7), r->size)) return false;
    if (level < 2) {
        unsigned sum = 0, i;
        for (i = 2; i < size; ++i)
            sum += h[i];
        if ((sum & 255) != h[1] || h[21] > size - minimum) return false;
    } else {
        unsigned pos = level == 2 ? 24 : 28, width = level == 2 ? 2 : 4;
        uint8_t *all = read_block(r, 0, size);
        bool valid = false;
        if (!all) return false;
        while (pos <= size - width && !xx_pd_is_stopped(r->pd)) {
            uint32_t len = width == 2 ? le16(all + pos) : le32(all + pos);
            if (!len) {
                valid = true;
                break;
            }
            if (len <= width || len > size - pos) break;
            pos += len;
        }
        xx_rt_free(all);
        if (!valid) return false;
    }
    xx_rt_memcpy(method, h + 2, 5);
    DESC(r, "header level %u, method %s", level, method);
    return identify(r, pma ? "PMA" : "LHA", pma ? "PMA" : NULL, "", NULL);
}

static bool tar_header(probe *r)
{
    const uint8_t *h = r->h;
    unsigned i, sum = 0;
    int signed_sum = 0;
    uint64_t expected;
    const char *detail = "V7 header";
    if (r->size < 512 || !h[0] || !number(h + 148, 8, 8, &expected, true)) return false;
    for (i = 0; i < 512; ++i) {
        int ch = i >= 148 && i < 156 ? 32 : h[i];
        sum += (unsigned)ch;
        signed_sum += ch < 128 ? ch : ch - 256;
    }
    if (expected != sum && (signed_sum < 0 || (unsigned)signed_sum != expected)) return false;
    if (MATCH(h + 257, "ustar\0"))
        detail = h[156] == 'x' || h[156] == 'g' ? "POSIX pax header" : "POSIX ustar header";
    else if (MATCH(h + 257, "ustar "))
        detail = "GNU header";
    else if (!zeros(h + 257, 6))
        return false;
    return identify(r, "TAR", NULL, "", detail);
}

static void lzo_version(char *out, unsigned number)
{
    if (number & 15)
        xx_rt_snprintf(out, 16, "%u.%02x.%u", number >> 12, (number >> 4) & 255, number & 15);
    else
        xx_rt_snprintf(out, 16, "%u.%02x", number >> 12, (number >> 4) & 255);
}

static bool compression_headers(probe *r)
{
    const uint8_t *h = r->h;
    if (r->size >= 6 && MATCH(h, "\x1f\x9d")) {
        unsigned bits = h[2] & 31;
        if ((h[2] & 96) || bits < 9 || bits > 16 || (h[4] & 1)) return false;
        DESC(r, "LZW, %u-bit maximum%s", bits, h[2] & 128 ? ", block mode" : "");
        return identify(r, NULL, "compress (Z)", "", NULL);
    }
    if (r->size >= 36 && MATCH(h, "LZIP\1")) {
        uint8_t t[20];
        unsigned bits = h[5] & 31;
        uint64_t size;
        if (bits < 12 || bits > 29 || h[6] || !read_at(r, r->size - 20, t, 20)) return false;
        size = le64(t + 12);
        if (size < 36 || size > r->size || !read_at(r, r->size - size, t, 6) || !MATCH(t, "LZIP\1")) return false;
        return identify(r, "LZIP", "LZIP", "1", "member header and trailer");
    }
    if (r->size >= 31 && MATCH(h, "\x89LZO\0\r\n\x1a\n")) {
        unsigned v = be16(h + 9), pos = v >= 0x940 ? 15 : 13, method = h[pos++], flags, end;
        char writer[16], lib[16], reader[16] = "";
        if (v < 0x900 || (v >= 0x940 && (be16(h + 13) < 0x900 || h[pos++] > 9)) || method < 1 || method > 3) return false;
        flags = be32(h + pos);
        pos += 4 + ((flags & 0x800) ? 4 : 0) + (v >= 0x940 ? 12 : 8);
        end = pos + 1 + h[pos];
        if (end + 4 > r->size || be32(h + end) != ((flags & 0x1000) ? checksum(h + 9, end - 9) : xx_zlib_stream_adler32(h + 9, end - 9))) return false;
        lzo_version(writer, v);
        lzo_version(lib, be16(h + 11));
        if (v >= 0x940) lzo_version(reader, be16(h + 13));
        DESC(r, "header checksum verified, method %u, writer %s, LZO library %s%s%s", method, writer, lib, *reader ? ", minimum reader " : "", reader);
        return identify(r, NULL, "lzop", "", NULL);
    }
    return false;
}

/* The PP20 grammar can be verified without materialising a single output
 * byte. Offsets must refer to data already produced in reverse order. */
typedef struct {
    const uint8_t *base;
    size_t bits;
} reverse_bits;
static bool take_bits(reverse_bits *in, unsigned n, unsigned *out)
{
    unsigned val = 0;
    if (in->bits < n) return false;
    while (n--) {
        size_t pos = --in->bits;
        val = (val << 1) | ((in->base[pos / 8] >> (7 - (pos % 8))) & 1);
    }
    *out = val;
    return true;
}

static bool power_packer(probe *r)
{
    unsigned base = MATCH(r->h, "PPLS") ? 8 : 4, mode = be32(r->h + base), trail, size, done = 0, v;
    uint8_t *buf;
    reverse_bits in;
    bool valid = false;
    if ((base == 4 && !MATCH(r->h, "PP20")) || r->size < base + 9 || r->size > 4 * MIB ||
        (mode != 0x09090909 && mode != 0x090a0a0a && mode != 0x090a0b0b && mode != 0x090a0c0c && mode != 0x090a0c0d))
        return false;
    buf = read_block(r, 0, (size_t)r->size);
    if (!buf) return false;
    trail = be32(buf + r->size - 4);
    size = trail >> 8;
    in.base = buf + base + 4;
    in.bits = (size_t)(r->size - base - 8) * 8;
    if (!size || (trail & 255) > 31 || !take_bits(&in, trail & 255, &v)) goto finish;
    while (done < size) {
        unsigned count, index, width, distance;
        if (xx_pd_is_stopped(r->pd) || !take_bits(&in, 1, &v)) goto finish;
        if (!v) {
            count = 1;
            do {
                if (!take_bits(&in, 2, &v) || v > size - done - count) goto finish;
                count += v;
            } while (v == 3);
            if (count > in.bits / 8) goto finish;
            in.bits -= count * 8;
            done += count;
            if (done == size) break;
        }
        if (!take_bits(&in, 2, &index)) goto finish;
        width = r->h[base + index];
        count = index + 2;
        if (count > size - done) goto finish;
        if (index == 3) {
            if (!take_bits(&in, 1, &v)) goto finish;
            if (!v) width = 7;
        }
        if (!take_bits(&in, width, &distance) || distance >= done) goto finish;
        if (index == 3) {
            do {
                if (!take_bits(&in, 3, &v) || v > size - done - count) goto finish;
                count += v;
            } while (v == 7);
        }
        done += count;
    }
    if (in.bits <= 31) {
        DESC(r, "bitstream structure verified, %u bytes unpacked", size);
        valid = identify(r, NULL, base == 8 ? "PowerPacker (PPLS)" : "PowerPacker (PP20)", "", NULL);
    }
finish:
    xx_rt_free(buf);
    return valid;
}

/* The memory convenience API does not expose consumed input. Use the same
 * range decoder directly so a matching prefix cannot claim a whole file. */
static bool lzma_alone(probe *r)
{
    uint32_t dict = le32(r->h + 1);
    uint64_t size = le64(r->h + 5);
    size_t written = 0, limit;
    uint8_t *source, *dest;
    lzma_props props;
    lzma_range_dec rd;
    bool ok = false;
    if (r->size < 18 || r->size > 4 * MIB || r->h[0] >= 225 || r->h[13] || dict < 4096 || dict > 16 * MIB ||
        (!power2(dict) && (dict < 3 * MIB || dict % MIB)) || (size != UINT64_MAX && size > 16 * MIB) || !lzma_parse_props(r->h, 5, &props) ||
        props.lc + props.lp > 12)
        return false;
    source = read_block(r, 13, (size_t)r->size - 13);
    if (!source) return false;
    limit = size == UINT64_MAX ? 16 * MIB : (size_t)size;
    dest = xx_rt_malloc(limit ? limit : 1);
    if (!dest) {
        r->failed = true;
        xx_pd_set_error(r->pd, XXFC_ERR_OUT_OF_MEMORY, "Cannot allocate bounded LZMA output");
    } else {
        /* Some known-size writers also emit the optional end marker. Try a
         * marked stream first, then the exact declared length for streams
         * without one. Read-ahead bytes are not consumed input. */
        unsigned pass;
        for (pass = 0; pass < 2 && !ok && !xx_pd_is_stopped(r->pd); ++pass) {
            if (pass && (size == UINT64_MAX || !size)) break;
            if (!lzma_rd_init(&rd, NULL, source, (size_t)r->size - 13, (int64_t)r->size - 13)) break;
            ok = xx_lzma_decompress_stream(&rd, &props, pass ? (int64_t)size : -1, NULL, dest, limit, &written, r->pd) && rd.mem_pos == rd.mem_size &&
                 rd.ibuf_pos == rd.ibuf_len && written <= limit && (size == UINT64_MAX || written == size);
            lzma_rd_free(&rd);
        }
    }
    xx_rt_free(dest);
    xx_rt_free(source);
    if (!ok) return false;
    DESC(r, "LZMA-alone stream verified, %u bytes unpacked, %u-byte dictionary", (unsigned)written, dict);
    return identify(r, "LZMA", "LZMA", "", NULL);
}

static bool packed_stream(probe *r)
{
    const uint8_t *h = r->h;
    uint64_t size = be32(h + 4);
    bool valid = false;
    if (r->size < 12 || r->size > 4 * MIB) return false;
    if (MATCH(h, "RNC") && (h[3] == 1 || h[3] == 2) && size && size <= 16 * MIB && r->size == 18 + (uint64_t)be32(h + 8)) {
        xx_rnc archive;
        xx_rnc_init(&archive, r->state->device, 0);
        valid = xx_rnc_check_is_valid(&archive.format, NULL);
        xx_rnc_destroy(&archive);
        if (valid) {
            DESC(r, "RNC method %u, decoded stream verified, %u bytes unpacked", h[3], (unsigned)size);
            return identify(r, NULL, "RNC", "", NULL);
        }
    }
    if (MATCH(h, "TPWM")) {
        xx_tpwm archive;
        xx_archive_record_state *it;
        xx_tpwm_init(&archive, r->state->device, 0);
        it = xx_tpwm_create_archive_records_reading(&archive.format, NULL, NULL);
        if (it) {
            const xx_archive_record *rec = xx_tpwm_get_current_archive_record(&archive.format, it);
            if (rec) {
                size = xx_archive_record_get_meta_u64(rec, XX_META_ID_UNCOMPRESSED_SIZE, 0);
                valid = size && size <= 16 * MIB && rec->compressed_size == (int64_t)r->size - 8;
            }
            xx_tpwm_free_archive_records_reading(&archive.format, it);
        }
        xx_tpwm_destroy(&archive);
        if (valid) {
            DESC(r, "TPWM, stream structure verified, %u bytes unpacked", (unsigned)size);
            return identify(r, NULL, "TPWM", "", NULL);
        }
    }
    if (h[0] == 31 && (h[1] == 30 || h[1] == 31)) {
        uint8_t *source = read_block(r, 0, (size_t)r->size);
        bool old = false;
        if (!source) return false;
        if (xx_unixpack_parse_header(source, (size_t)r->size, &size, &old) && size && size <= 16 * MIB) {
            uint8_t *out = xx_rt_malloc((size_t)size);
            size_t got = 0, n = (size_t)r->size, tail = 0;
            if (!out) {
                r->failed = true;
                xx_pd_set_error(r->pd, XXFC_ERR_OUT_OF_MEMORY, "Cannot allocate bounded pack output");
            } else if (xx_unixpack_decode_memory(source, n, out, (size_t)size, &got) && got == size) {
                /* The codec permits trailing bytes. Locate the shortest
                 * complete stream within the allowed 16-byte padding range. */
                unsigned low = 0, high = n < 17 ? (unsigned)n : 17;
                while (low < high && !xx_pd_is_stopped(r->pd)) {
                    unsigned mid = (low + high + 1) / 2;
                    if (xx_unixpack_decode_memory(source, n - mid, out, (size_t)size, &got) && got == size)
                        low = mid;
                    else
                        high = mid - 1;
                }
                tail = low;
                if (tail <= 16) {
                    char suffix[72] = "";
                    if (tail) xx_rt_snprintf(suffix, sizeof(suffix), ", %u trailing bytes permitted as pack padding", (unsigned)tail);
                    DESC(r, "Unix pack, decoded stream verified, %u bytes unpacked%s", (unsigned)size, suffix);
                    valid = identify(r, NULL, "pack", "", NULL);
                }
            }
            xx_rt_free(out);
        }
        xx_rt_free(source);
    }
    return valid;
}

static bool kwaj(probe *r)
{
    const uint8_t *h = r->h;
    static const char *methods[] = {"Stored", "XOR", "LZSS", "LZH", "MSZIP"};
    unsigned method = le16(h + 8), end = le16(h + 10), flags = le16(h + 12), pos = 14, flag;
    uint8_t *header;
    bool ok = false;
    if (!MATCH(h, "KWAJ\x88\xf0\x27\xd1") || method > 4 || end < 14 || end > r->size || flags > 63) return false;
    header = read_block(r, 0, end);
    if (!header) return false;
    for (flag = 1; flag <= 32; flag *= 2)
        if (flags & flag) {
            if (flag == 8 || flag == 16) {
                unsigned cap = pos + (flag == 8 ? 9 : 4);
                while (pos < end && pos < cap && header[pos])
                    ++pos;
                if (pos >= end || pos >= cap) goto done;
                ++pos;
            } else {
                if (pos + 2 > end) goto done;
                pos += 2;
                if (flag == 1) {
                    unsigned size;
                    if (pos + 2 > end) goto done;
                    size = le32(header + pos - 2);
                    pos += 2;
                    if ((size && end == r->size) || (method <= 1 && size != r->size - end)) goto done;
                } else if (flag == 4 || flag == 32)
                    pos += le16(header + pos - 2);
                if (pos > end) goto done;
            }
        }
    ok = identify(r, NULL, "KWAJ", "", methods[method]);
done:
    xx_rt_free(header);
    return ok;
}

static bool arc(probe *r)
{
    uint64_t pos = 0;
    unsigned count;
    if (r->size < 25 || r->h[0] != 26) return false;
    for (count = 0; count < 16384; ++count) {
        uint8_t e[29];
        unsigned i, n, len;
        if (!read_at(r, pos, e, 2) || e[0] != 26) return false;
        if (!e[1]) return count && identify(r, NULL, "ARC", "", "");
        n = e[1] == 1 ? 25 : 29;
        if ((e[1] > 10 && e[1] != 127) || !read_at(r, pos, e, n)) return false;
        for (i = 2; i < 15 && e[i]; ++i)
            if (e[i] < 32 || e[i] > 126) return false;
        len = le32(e + 15);
        if (i == 2 || i == 15 || !span(pos + n, len, r->size) || (e[1] == 2 && len != le32(e + 25))) return false;
        pos += n + (uint64_t)len;
    }
    return false;
}

static bool arj(probe *r)
{
    uint8_t h[2604], e[4], *end;
    unsigned size = le16(r->h + 2), pos = 8 + size, i;
    if (le16(r->h) != 0xea60 || size < 30 || size > 2600 || !read_at(r, 4, h, size + 4) || h[0] < 30 || h[0] > size - 2 || h[6] != 2 ||
        checksum(h, size) != le32(h + size))
        return false;
    end = xx_rt_memchr(h + h[0], 0, size - h[0]);
    if (!end || !xx_rt_memchr(end + 1, 0, (size_t)(h + size - end - 1))) return false;
    for (i = 0; i < 256; ++i) {
        uint8_t *extra;
        bool valid;
        if (!read_at(r, pos, e, 2)) return false;
        pos += 2;
        size = le16(e);
        if (!size) break;
        extra = read_block(r, pos, size + 4);
        valid = extra && checksum(extra, size) == le32(extra + size);
        xx_rt_free(extra);
        if (!valid) return false;
        pos += size + 4;
    }
    if (i == 256 || !read_at(r, pos, e, 4) || le16(e) != 0xea60 || !span(pos + 4, le16(e + 2), r->size)) return false;
    DESC(r, "Header revision %u; minimum extractor revision %u", h[1], h[2]);
    return identify(r, "ARJ", "ARJ", "", NULL);
}

static bool zoo(probe *r)
{
    const uint8_t *h = r->h;
    uint32_t pos = le32(h + 24);
    unsigned count;
    if (r->size < 34 || !MATCH(h, "ZOO ") || le32(h + 20) != 0xfdc4a7dc || pos < 34 || pos + le32(h + 28) != 0) return false;
    for (count = 0; count < 16384; ++count) {
        uint8_t e[51];
        uint32_t next;
        if (!read_at(r, pos, e, 51) || le32(e) != 0xfdc4a7dc || e[4] > 2) return false;
        next = le32(e + 6);
        if (!next) {
            if (!count) return false;
            DESC(r, "Minimum extractor version %u.%u", h[32], h[33]);
            return identify(r, NULL, "ZOO", "", NULL);
        }
        if (next <= pos || e[5] > 2 || !span(le32(e + 10), le32(e + 24), r->size) || (!e[5] && le32(e + 20) != le32(e + 24))) return false;
        pos = next;
    }
    return false;
}

static bool amiga(probe *r)
{
    const uint8_t *h = r->h;
    uint64_t pos = 10, group = 0;
    unsigned count;
    if (MATCH(h, "DMS!") && r->size >= 76 && be16(h + 50) <= 6 && xx_crc16(XX_CRC_TYPE_CRC16_ARC, h + 4, 50) == be16(h + 54) && MATCH(h + 56, "TR") &&
        h[69] <= 6 && xx_crc16(XX_CRC_TYPE_CRC16_ARC, h + 56, 18) == be16(h + 74) && span(76, be16(h + 62), r->size))
        return identify(r, NULL, "DMS", "", "Disk Masher System; header CRCs verified");
    if (!MATCH(h, "LZX")) return false;
    for (count = 0; pos < r->size && count < 16384; ++count) {
        uint8_t e[541];
        unsigned len, packed, crc;
        if (!read_at(r, pos, e, 31) || !e[30] || (e[11] && e[11] != 2)) return false;
        len = 31 + e[30] + e[14];
        packed = le32(e + 6);
        group += le32(e + 2);
        if (packed && (!e[11] ? packed != group : packed & 1)) return false;
        if (!read_at(r, pos, e, len) || !span(pos + len, packed, r->size)) return false;
        crc = le32(e + 26);
        xx_rt_memset(e + 26, 0, 4);
        if (checksum(e, len) != crc) return false;
        if (packed) group = 0;
        pos += len + (uint64_t)packed;
    }
    return count && pos == r->size && !group && identify(r, NULL, "LZX", "", "Amiga archive; header CRCs verified");
}

static uint16_t mac_crc(const uint8_t *p, size_t n) { return xx_crc16(XX_CRC_TYPE_CRC16_XMODEM, p, n); }
static uint64_t padded(uint64_t n) { return (n + 127) & ~UINT64_C(127); }

static bool macbinary(probe *r)
{
    const uint8_t *h = r->h;
    unsigned v = h[122], min = h[123];
    uint64_t data = be32(h + 83), resource = be32(h + 87), comment = be16(h + 99);
    if (r->size < 128 || h[0] || h[74] || h[82] || !h[1] || h[1] > 63) return false;
    if (!v) {
        if (!zeros(h + 2 + h[1], 63 - h[1]) || !zeros(h + 101, 27)) return false;
    } else {
        if (v == 129 ? min != 129 : v != 130 || !MATCH(h + 102, "mBIN") || (min && min != 129 && min != 130)) return false;
        if (be16(h + 124) != mac_crc(h, 124)) return false;
    }
    if ((!data && !resource && !comment) || r->size != 128 + padded(be16(h + 120)) + padded(data) + padded(resource) + padded(comment)) return false;
    r->wrapper = true;
    return identify(r, NULL, "MacBinary", !v ? "I" : v == 129 ? "II" : "III", "");
}

static bool apple_single(probe *r)
{
    unsigned v = be32(r->h + 4), count = be16(r->h + 24), i;
    uint64_t floor = 26 + count * 12, end = floor;
    uint8_t *table;
    bool ok = false;
    if ((be32(r->h) != 0x51600 && be32(r->h) != 0x51607) || (v != 0x10000 && v != 0x20000) || !count || count > 4096) return false;
    table = read_block(r, 26, 12 * count);
    if (!table) return false;
    for (i = 0; i < count; ++i) {
        const uint8_t *item = table + i * 12;
        uint64_t off = be32(item + 4), len = be32(item + 8);
        unsigned j;
        if (!be32(item) || off < floor || !span(off, len, r->size) || xx_pd_is_stopped(r->pd)) goto done;
        for (j = 0; j < i; ++j) {
            const uint8_t *other = table + j * 12;
            uint64_t old = be32(other + 4), bytes = be32(other + 8);
            if (be32(item) == be32(other) || (len && bytes && off < old + bytes && old < off + len)) goto done;
        }
        if (off + len > end) end = off + len;
    }
    if (end == r->size) {
        r->wrapper = true;
        ok = identify(r, NULL, be32(r->h) == 0x51600 ? "AppleSingle" : "AppleDouble", v == 0x10000 ? "1" : "2", "");
    }
done:
    xx_rt_free(table);
    return ok;
}

static bool disk_doubler(probe *r)
{
    const uint8_t *h = r->h;
    if (r->size < 62) return false;
    if (be32(h) == 0xabcd0054) {
        uint8_t end[84];
        uint64_t n = 84 + (uint64_t)be32(h + 8) + be32(h + 16);
        if ((be16(h + 82) && mac_crc(h, 82) != be16(h + 82)) || n > r->size || (h[20] & 127) > 10 || (h[21] & 127) > 10 ||
            (!(h[20] & 127) && be32(h + 4) != be32(h + 8)) || (!(h[21] & 127) && be32(h + 12) != be32(h + 16)))
            return false;
        if (n != r->size && (r->size - n != 84 || !read_at(r, n, end, 84) || xx_rt_memcmp(end, h, 84))) return false;
        return identify(r, NULL, "Disk Doubler", "", "");
    }
    if (MATCH(h, "DDAR") && r->size >= 202 && mac_crc(h, 76) == be16(h + 76) && be32(h + 8) == r->size && MATCH(h + 78, "DDAR") && h[86] <= 63)
        return identify(r, NULL, "DDAR", "", "Disk Doubler archive; header CRC verified");
    if (MATCH(h, "DDA2") && be16(h + 4) == 62 && mac_crc(h, 60) == be16(h + 60)) {
        uint64_t pos = 62;
        unsigned i;
        for (i = 0; i < 16384; ++i) {
            uint8_t e[46];
            if (!read_at(r, pos, e, 6) || !MATCH(e, "DDA2")) return false;
            if (be16(e + 4) == 0xbbbb) return i && r->size - pos - 6 <= 4096 && identify(r, NULL, "DDA2", "", "Disk Doubler archive; header CRC verified");
            if (!read_at(r, pos, e, 46) || e[6] > 31 || be32(e + 42) < 46 || !span(pos, be32(e + 42), r->size)) return false;
            pos += be32(e + 42);
        }
    }
    return false;
}

static bool stuff_number(const uint8_t *h, unsigned *pos, unsigned limit, uint64_t *value)
{
    unsigned ones = 1, i;
    uint64_t n = 0;
    while (*pos < limit && ((h[*pos / 8] >> (*pos % 8)) & 1)) {
        ++*pos;
        if (++ones >= 64) return false;
    }
    if (*pos == limit) return false;
    ++*pos;
    for (i = 0; i < 64 && ones && *pos < limit; ++i, ++*pos)
        if ((h[*pos / 8] >> (*pos % 8)) & 1) {
            --ones;
            n |= UINT64_C(1) << i;
        }
    if (ones) return false;
    *value = n - 1;
    return true;
}

static bool stuffit(probe *r)
{
    const uint8_t *h = r->h;
    if (r->size >= 134 && MATCH(h, "SIT!") && MATCH(h + 10, "rLau") && be32(h + 6) == r->size && be16(h + 4) && h[24] <= 63 &&
        xx_crc16(XX_CRC_TYPE_CRC16_ARC, h + 22, 110) == be16(h + 132)) {
        VERSION(r, "%u", h[14]);
        return identify(r, NULL, "StuffIt", NULL, "Archive header revision");
    }
    if (r->size >= 100 && MATCH(h, "StuffIt (c)1997-") && MATCH(h + 20, " Aladdin Systems, Inc., http://www.aladdinsys.com/StuffIt/\r\n")) {
        uint8_t e[34], *entry;
        unsigned pos = be32(h + 94), len, crc;
        bool valid;
        if (h[82] != 5 || be32(h + 84) != r->size || !be16(h + 92) || pos < 100 || !read_at(r, pos, e, 34) || be32(e) != 0xa5a5a5a5 || be16(e + 6) < 48)
            return false;
        len = be16(e + 6);
        crc = be16(e + 32);
        entry = read_block(r, pos, len);
        if (!entry) return false;
        entry[32] = entry[33] = 0;
        valid = xx_crc16(XX_CRC_TYPE_CRC16_ARC, entry, len) == crc;
        xx_rt_free(entry);
        return valid && identify(r, NULL, "StuffIt", "5", "Archive format; header CRC verified");
    }
    if (r->size >= 10 && MATCH(h, "StuffIt!")) {
        unsigned pos = 65, i, limit = (unsigned)(r->size < 512 ? r->size : 512) * 8;
        uint64_t val;
        if (!stuff_number(h, &pos, limit, &val) || !val || val > 15) return false;
        for (i = 0; i < 2; ++i) {
            unsigned keys = 0;
            uint64_t key;
            for (;;) {
                if (!stuff_number(h, &pos, limit, &key)) return false;
                if (!key) break;
                if (key > (i ? 6 : 10) || (keys & (1U << key)) || !stuff_number(h, &pos, limit, &val)) return false;
                keys |= 1U << key;
                if (i && key == 4 && !stuff_number(h, &pos, limit, &val)) return false;
            }
        }
        return identify(r, NULL, "StuffIt X", "", "");
    }
    return false;
}

static bool rpm_header(probe *r, uint64_t pos, uint64_t *end, size_t *budget)
{
    uint8_t h[16], *buf;
    unsigned count, bytes, i;
    bool valid = false;
    if (!read_at(r, pos, h, 16) || !MATCH(h, "\x8e\xad\xe8\x01\0\0\0\0")) return false;
    count = be32(h + 8);
    bytes = be32(h + 12);
    if (!count || count > 4096 || bytes > 262144) return false;
    buf = read_block(r, pos + 16, count * 16 + bytes);
    if (!buf) return false;
    for (i = 0; i < count; ++i) {
        const uint8_t *p = buf + i * 16;
        unsigned type = be32(p + 4), start = be32(p + 8), n = be32(p + 12);
        unsigned width = type == 3 ? 2 : type == 4 ? 4 : type == 5 ? 8 : 1;
        if (type > 9 || start > bytes || n > 2 * MIB) goto done;
        if (type <= 5 || type == 7) {
            if (start % width || !span(start, n * width, bytes)) goto done;
        } else {
            if (!n || (type == 6 && n != 1) || n > bytes - start) goto done;
            while (n--) {
                const uint8_t *s = buf + count * 16 + start;
                size_t len = bytes - start;
                const uint8_t *zero;
                if (xx_pd_is_stopped(r->pd) || !*budget) goto done;
                zero = xx_rt_memchr(s, 0, len < *budget ? len : *budget);
                if (!zero) goto done;
                len = (size_t)(zero - s) + 1;
                *budget -= len;
                start += (unsigned)len;
            }
        }
    }
    *end = pos + 16 + count * 16 + bytes;
    valid = true;
done:
    xx_rt_free(buf);
    return valid;
}
static bool rpm(probe *r)
{
    const uint8_t *h = r->h;
    uint8_t padding[8];
    size_t n, budget = 2 * MIB;
    uint64_t sig, end;
    if (r->size < 96 || !MATCH(h, "\xed\xab\xee\xdb\x03\0") || be16(h + 6) > 1 || be16(h + 78) != 5 || !xx_rt_memchr(h + 10, 0, 66) ||
        !rpm_header(r, 96, &sig, &budget))
        return false;
    n = (8 - sig % 8) % 8;
    return read_at(r, sig, padding, n) && zeros(padding, n) && rpm_header(r, sig + n, &end, &budget) && end < r->size &&
           identify(r, NULL, "RPM", "lead 3.0; header 1", "package container; signatures not verified");
}

static bool white(unsigned c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }

static bool binhex(probe *r)
{
    static const char banner[] = "(This file must be converted with BinHex 4.0)";
    static const char alphabet[] = "!\"#$%&'()*+,-012345689@ABCDEFGHIJKLMNPQRSTUVXYZ[`abcdefhijklmpqr";
    uint8_t h[85], tail[128], prefix[8192];
    size_t n = r->size > sizeof(prefix) ? sizeof(prefix) : (size_t)r->size, pos = sizeof(banner) - 1;
    unsigned bits = 0, available = 0, want = 1, len = 0;
    bool escape = false;
    if (!MATCH(r->h, banner) || !read_at(r, 0, prefix, n)) return false;
    while (pos < n && white(prefix[pos]))
        ++pos;
    if (pos == n || prefix[pos++] != ':') return false;
    while (pos < n && len < want) {
        unsigned c = prefix[pos++];
        const char *digit;
        uint8_t value;
        if (c == '\r' || c == '\n') continue;
        if (!c || !(digit = xx_rt_strchr(alphabet, (int)c))) return false;
        bits = (bits << 6) | (unsigned)(digit - alphabet);
        available += 6;
        if (available < 8) continue;
        available -= 8;
        value = (uint8_t)(bits >> available);
        if (escape) {
            escape = false;
            if (!value)
                h[len++] = 0x90;
            else {
                if (value == 1 || !len) return false;
                while (--value && len < want) {
                    h[len] = h[len - 1];
                    ++len;
                }
            }
        } else if (value == 0x90)
            escape = true;
        else
            h[len++] = value;
        if (want == 1 && len) {
            if (!h[0] || h[0] > 63) return false;
            want = h[0] + 22;
        }
    }
    if (len != want || h[h[0] + 1] || be16(h + want - 2) != mac_crc(h, want - 2)) return false;
    n = r->size > 128 ? 128 : (size_t)r->size;
    if (!read_at(r, r->size - n, tail, n)) return false;
    while (n && white(tail[n - 1]))
        --n;
    if (!n || tail[n - 1] != ':') return false;
    r->wrapper = true;
    return identify(r, NULL, "BinHex", "4.0", "Header CRC verified");
}

static size_t line(const uint8_t *buf, size_t *pos, size_t n)
{
    size_t start = *pos, len;
    while (*pos < n && buf[*pos] != '\r' && buf[*pos] != '\n' && *pos - start <= 1024)
        ++*pos;
    len = *pos - start;
    if (*pos < n && buf[*pos] == '\r') ++*pos;
    if (*pos < n && buf[*pos] == '\n') ++*pos;
    return len;
}

static bool uue(probe *r)
{
    uint8_t prefix[4102], *buf;
    size_t n = (size_t)r->size, limit, pos = 0, len, i;
    bool valid = false;
    unsigned records;
    if (r->size > 16 * MIB - 8192 || n < 16 || r->h[0] > 126) return false;
    limit = n < sizeof(prefix) ? n : sizeof(prefix);
    if (!read_at(r, 0, prefix, limit)) return false;
    while (pos + 6 <= limit) {
        unsigned c = prefix[pos];
        if ((!pos || prefix[pos - 1] == '\r' || prefix[pos - 1] == '\n') && MATCH(prefix + pos, "begin ")) break;
        if ((c < 32 && !white(c)) || c > 126) return false;
        ++pos;
    }
    if (pos + 6 > limit) return false;
    n -= pos;
    buf = read_block(r, pos, n);
    pos = 0;
    if (!buf) return false;
    len = line(buf, &pos, n);
    if (len < 11 || len > 1024) goto done;
    i = 6;
    while (i < len && buf[i] >= '0' && buf[i] <= '7')
        ++i;
    if ((i != 9 && i != 10) || i + 1 >= len || buf[i] != ' ') goto done;
    for (++i; i < len; ++i)
        if (buf[i] < 32 || buf[i] == 127) goto done;
    for (records = 0; records < 262144 && pos < n; ++records) {
        const uint8_t *row = buf + pos;
        unsigned count = (row[0] - 32) & 63;
        if (!(records % 256) && xx_pd_is_stopped(r->pd)) goto done;
        len = line(buf, &pos, n);
        if (!len || row[0] < 32 || row[0] > 96 || count > 45 || len != 1 + 4 * ((count + 2) / 3)) goto done;
        if (!count) {
            const uint8_t *last = buf + pos;
            if (!records || line(buf, &pos, n) != 3 || !MATCH(last, "end")) goto done;
            while (pos < n && white(buf[pos]))
                ++pos;
            if (pos != n) goto done;
            r->wrapper = true;
            valid = identify(r, NULL, "UUE", "", "uuencode");
            break;
        }
        for (i = 1; i < len; ++i)
            if (row[i] < 32 || row[i] > 96) goto done;
    }
done:
    xx_rt_free(buf);
    return valid;
}

static bool legacy_headers(probe *r)
{
    const uint8_t *h = r->h;
    if (r->size >= 14 && MATCH(h, "SZDD\x88\xf0\x27\x33") && h[8] == 'A' && (!le32(h + 10) || r->size > 14)) return identify(r, NULL, "SZDD", "", "LZSS");
    if (r->size >= 12 && MATCH(h, "SZ \x88\xf0\x27\x33\xd1") && (!le32(h + 8) || r->size > 12)) return identify(r, NULL, "SZDD", "", "QBasic variant");
    return false;
}

static bool fallback(probe *r)
{
    const uint8_t *h = r->h;
    xx_nfd_binary_state *state = r->state;
    const char *token = NULL;
    if (r->size >= 22 && xx_nfd_header_get(state, "ZIP")) return xx_nfd_zip_scan(state, r->pd);
    if (r->size >= 9 && xx_nfd_header_get(state, "GZIP"))
        token = "GZIP";
    else if (r->size >= 9 && xx_nfd_header_get(state, "XAR"))
        token = "XAR";
    else if (r->size >= 24 && xx_nfd_header_get(state, "LZFSE")) {
        uint64_t payload = le32(h + 8);
        uint8_t end[12];
        if (payload >= 8 && payload <= r->size - 16 && le32(h + 4) <= payload * 136 && read_at(r, payload + 4, end, 12) && end[0] == 6 &&
            (MATCH(end + 8, "bvx$") || MATCH(end + 8, "bvxn") || MATCH(end + 8, "bvx-") || MATCH(end + 8, "bvx1") || MATCH(end + 8, "bvx2")))
            token = "LZFSE";
    } else if (r->size >= 36 && xx_nfd_header_get(state, "CAB") && le32(h + 8) >= 36 && le32(h + 8) <= r->size && le32(h + 16) >= 36 &&
               le32(h + 16) <= le32(h + 8)) {
        VERSION(r, "%u.%02u", h[25], h[24]);
        DESC(r, "%u records", le16(h + 28));
        token = "CAB";
    } else if (r->size >= 30 && xx_nfd_header_get(state, "MACHOFAT")) {
        bool big = h[0] == 0xca, wide = (big ? h[3] : h[0]) == 0xbf;
        unsigned i, n = xx_data_get_u32(h, 512, 4, big), width = wide ? 32 : 20;
        if (!n || n > 4096 || !span(8, n * width, r->size)) return true;
        for (i = 0; i < n; ++i) {
            uint8_t row[32];
            uint64_t off, len;
            if (!read_at(r, 8 + i * width, row, width)) return !r->failed;
            off = wide ? xx_data_get_u64(row, width, 8, big) : xx_data_get_u32(row, width, 8, big);
            len = wide ? xx_data_get_u64(row, width, 16, big) : xx_data_get_u32(row, width, 12, big);
            if (!len || off < 8 + n * width || !span(off, len, r->size)) return true;
        }
        DESC(r, "%u records", n);
        token = "MACHOFAT";
    } else if (r->size >= 7 && MATCH(h, "RE~^") && le16(h + 4) >= 7 && le16(h + 4) <= r->size && xx_nfd_header_get(state, "RAR"))
        token = "RAR";
    else if (r->size >= 32 && xx_nfd_header_get(state, "XZ"))
        token = "XZ";
    else if (r->size >= 14 && xx_nfd_header_get(state, "BZIP2") && h[3] >= '1' && h[3] <= '9' &&
             (MATCH(h + 4, "1AY&SY") || MATCH(h + 4, "\x17\x72\x45\x38\x50\x90")))
        token = "BZIP2";
    if (!token) return true;
    state->file_type = XX_FILE_TYPE_ARCHIVE;
    return xx_nfd_put_header(state, XX_NFD_GROUP_ARCHIVE, token, *r->version ? r->version : NULL, *r->detail ? r->detail : NULL, r->pd);
}

bool xx_nfd_archive_scan(xx_nfd_binary_state *state, xx_pd_struct *pd)
{
    probe input = {0}, *r = &input;
    bool found, ok = true;
    int64_t saved;
    if (xx_pd_is_stopped(pd)) return false;
    if (state->region->size < 2) return true;
    saved = xx_io_tell(state->device);
    r->state = state;
    r->pd = pd;
    r->size = (uint64_t)state->region->size;
    r->remaining = 2 * MIB;
    r->reads = 16384;
    if (!read_at(r, 0, r->h, r->size > sizeof(r->h) ? sizeof(r->h) : (size_t)r->size)) {
        ok = false;
        goto done;
    }
    /* Outer containers own the decision even when a data fork starts with
     * another format's magic. Each stage has its own read budget. */
    found = disk_footer(r) || vhdx(r) || qcow(r) || vdi(r) || vmdk(r) || cpio(r) || ar_archive(r) || rpm(r) || database(r) || wim(r) || zlib_stream(r);
    if (!found) {
        r->remaining = 16 * MIB;
        r->reads = 65536;
        found = apple_single(r) || macbinary(r) || binhex(r) || uue(r) || disk_doubler(r) || stuffit(r) || legacy_headers(r) || kwaj(r) || arc(r) || arj(r) ||
                zoo(r) || amiga(r);
    }
    if (!found) {
        r->remaining = 2 * MIB;
        r->reads = 16384;
        found = seven_zip(r) || rar(r) || lha(r) || tar_header(r) || compression_headers(r);
    }
    if (!found) {
        r->remaining = 4 * MIB;
        r->reads = 16384;
        found = power_packer(r) || packed_stream(r) || lzma_alone(r);
    }
    if (!r->failed && !xx_pd_is_stopped(pd)) {
        if (found) {
            bool db = xx_rt_strcmp(r->token, "SQLITE") == 0;
            state->file_type = db || r->wrapper ? XX_FILE_TYPE_BINARY : XX_FILE_TYPE_ARCHIVE;
            ok = xx_nfd_pending_put(state,
                                    db           ? XX_NFD_GROUP_DATABASE
                                    : r->wrapper ? XX_NFD_GROUP_FORMAT
                                                 : XX_NFD_GROUP_ARCHIVE,
                                    r->token, db ? "Database" : "Format", r->name, r->version, r->detail, false, false, false, pd);
        } else
            ok = fallback(r);
    }
done:
    return restore_position(state->device, saved, pd) && ok && !r->failed && !(pd && pd->last_error);
}
