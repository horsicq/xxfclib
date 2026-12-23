/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * TInstall self-extracting setups (the Delphi TInstall component; its loader
 * says "LOADER: ... SETUP.1" and links zlib 1.0.4). The PE loader carries
 * two archives behind its image and a trailer at the end of the file:
 *
 *   trailer (last 0x38 bytes): "\x0ESELFEXTRACTING" (a Pascal string[15]),
 *     one pad byte, u32 start of the first archive, u32 start of the second
 *     archive minus one, u32 start of the second archive, u32 end of the
 *     second archive minus one; the rest is zero.  Offsets are from the start
 *     of the file.
 *   archive: u32 file count, u8 multi-partition flag (0 or 1), then the
 *     records.  The first archive holds the "pre-setup" files (the setup
 *     program the loader runs), the second the SETUP.1 the setup program
 *     installs.
 *   record at R (offsets relative to the archive):
 *     R+0x00 u32 1          R+0x04 double TDateTime   R+0x0C u32 attributes
 *     R+0x10 u32 end-1      R+0x14 string[103] (build-time full path)
 *     R+0x7C u32 end        R+0x80 u32 plain size     R+0x84 u32 data
 *     then version-dependent fields (a compressed size, a version string)
 *     up to the data; the data is one zlib stream (Adler-32 checked) that
 *     ends at "end", where the next record starts.
 *
 * Members are named "presetup/<path>" and "setup.1/<path>": the drive is
 * dropped and so is the directory every path of that archive shares.
 */
#include "xxfclib/formats/installer/tinstall/xx_tinstall.h"
#include "../../xx_legacy_archive.h"
#include "xxfclib/algo/deflate/xx_deflate.h"
#include "xxfclib/codepages/xx_codepage.h"
#include "xxfclib/strings/xx_string.h"
#include <string.h>

#define TI_TRAILER 0x38U
#define TI_RECORD_MIN 0x88U
#define TI_NAME_MAX 103U
#define TI_MAX_FILES 65535U
#define TI_PATH_MAX 512U

static const uint8_t ti_magic[16] = {0x0EU, 'S', 'E', 'L', 'F', 'E', 'X', 'T', 'R', 'A', 'C', 'T', 'I', 'N', 'G', 0};

/* Start of the trailer: at the end of the file, or in front of an
 * Authenticode blob that was appended later. 0 when there is none. */
static uint32_t ti_trailer_at(const uint8_t *p, uint32_t n)
{
    uint32_t nt, opt, dir, cert, size;
    if (n >= TI_TRAILER && !memcmp(p + n - TI_TRAILER, ti_magic, 15U)) return n - TI_TRAILER;
    if (n < 0x40U || p[0] != 'M' || p[1] != 'Z') return 0;
    nt = xx_data_get_u32(p + 0x3CU, 4, 0, false);
    if (nt < 0x40U || nt > n - 24U - 0x80U || memcmp(p + nt, "PE\0\0", 4)) return 0;
    opt = nt + 24U;
    dir = xx_data_get_u16(p + opt, 2, 0, false) == 0x20BU ? opt + 112U : opt + 96U;
    if (dir > n - 5U * 8U) return 0;
    cert = xx_data_get_u32(p + dir + 4U * 8U, 4, 0, false);
    size = xx_data_get_u32(p + dir + 4U * 8U + 4U, 4, 0, false);
    if (!size || cert < TI_TRAILER || cert > n || size > n - cert) return 0;
    /* The blob starts 8-aligned: up to 7 zero bytes may sit in front. */
    {
        uint32_t pad;
        for (pad = 0; pad < 8U && pad <= cert - TI_TRAILER; ++pad)
            if (!memcmp(p + cert - pad - TI_TRAILER, ti_magic, 15U)) return cert - pad - TI_TRAILER;
    }
    return 0;
}

/* Trailer fields, checked: first < second <= end. */
static bool ti_trailer(const uint8_t *p, uint32_t n, uint32_t *first, uint32_t *second, uint32_t *end)
{
    uint32_t at = ti_trailer_at(p, n), a, m1, b, e1;
    if (!at) return false;
    a = xx_data_get_u32(p + at + 16U, 4, 0, false);
    m1 = xx_data_get_u32(p + at + 20U, 4, 0, false);
    b = xx_data_get_u32(p + at + 24U, 4, 0, false);
    e1 = xx_data_get_u32(p + at + 28U, 4, 0, false);
    if (b == 0 || m1 != b - 1U || e1 == UINT32_MAX || e1 + 1U != at || a < 0x40U || a + 5U + TI_RECORD_MIN > b || b + 5U + TI_RECORD_MIN > at) return false;
    *first = a;
    *second = b;
    *end = at;
    return true;
}

/* One record header at r inside the archive [a, limit). */
static bool ti_record(const uint8_t *p, uint32_t a, uint32_t r, uint32_t limit, uint32_t *data, uint32_t *end, uint32_t *plain)
{
    uint32_t e, d;
    if (r > limit || limit - r < TI_RECORD_MIN) return false;
    if (xx_data_get_u32(p + r, 4, 0, false) != 1U || p[r + 0x14U] > TI_NAME_MAX) return false;
    e = xx_data_get_u32(p + r + 0x7CU, 4, 0, false);
    d = xx_data_get_u32(p + r + 0x84U, 4, 0, false);
    if (!e || xx_data_get_u32(p + r + 0x10U, 4, 0, false) != e - 1U) return false;
    if (d > limit - a || e > limit - a || a + d < r + TI_RECORD_MIN || d >= e) return false;
    *data = a + d;
    *end = a + e;
    *plain = xx_data_get_u32(p + r + 0x80U, 4, 0, false);
    return true;
}

/* Number of records of the archive at a when it ends exactly at limit. */
static uint32_t ti_count(const uint8_t *p, uint32_t a, uint32_t limit)
{
    uint32_t count, k, r;
    if (a > limit || limit - a < 5U) return 0;
    count = xx_data_get_u32(p + a, 4, 0, false);
    if (!count || count > TI_MAX_FILES || p[a + 4U] > 1U) return 0;
    for (k = 0, r = a + 5U; k < count; ++k) {
        uint32_t data, end, plain;
        if (!ti_record(p, a, r, limit, &data, &end, &plain)) return 0;
        r = end;
    }
    return r == limit ? count : 0;
}

/* The path of record r split into components (drive dropped), as offsets
 * into the record's string. */
typedef struct ti_part {
    uint8_t at, len;
} ti_part;
static unsigned ti_split(const uint8_t *s, unsigned n, ti_part *parts, unsigned capacity)
{
    unsigned i = 0, count = 0;
    if (n >= 2U && s[1] == ':') i = 2U;
    while (i < n) {
        unsigned start;
        while (i < n && (s[i] == '\\' || s[i] == '/')) ++i;
        start = i;
        while (i < n && s[i] != '\\' && s[i] != '/') ++i;
        if (i > start && !(i - start == 1U && s[start] == '.')) {
            if (count == capacity) return count;
            parts[count].at = (uint8_t)start;
            parts[count].len = (uint8_t)(i - start);
            ++count;
        }
    }
    return count;
}
static bool ti_same(const uint8_t *x, unsigned xn, const uint8_t *y, unsigned yn)
{
    unsigned i;
    if (xn != yn) return false;
    for (i = 0; i < xn; ++i) {
        unsigned a = x[i], b = y[i];
        if (a >= 'a' && a <= 'z') a -= 32U;
        if (b >= 'a' && b <= 'z') b -= 32U;
        if (a != b) return false;
    }
    return true;
}

/* Directory components every record of the archive shares. */
static unsigned ti_common(const uint8_t *p, uint32_t a, uint32_t count)
{
    ti_part first[TI_NAME_MAX], parts[TI_NAME_MAX];
    const uint8_t *s0 = p + a + 5U + 0x15U;
    unsigned common, k, n0, i;
    uint32_t r = a + 5U;
    n0 = ti_split(s0, p[a + 5U + 0x14U], first, TI_NAME_MAX);
    common = n0 ? n0 - 1U : 0;
    for (k = 0; k < count && common; ++k) {
        const uint8_t *s = p + r + 0x15U;
        unsigned n = ti_split(s, p[r + 0x14U], parts, TI_NAME_MAX);
        unsigned dirs = n ? n - 1U : 0;
        if (dirs < common) common = dirs;
        for (i = 0; i < common; ++i)
            if (!ti_same(s0 + first[i].at, first[i].len, s + parts[i].at, parts[i].len)) {
                common = i;
                break;
            }
        r = a + xx_data_get_u32(p + r + 0x7CU, 4, 0, false);
    }
    return common;
}

/* "<prefix>/<components after skip>", in UTF-8 from code page 1252; ".."
 * becomes "_". */
static bool ti_path(const uint8_t *s, unsigned n, unsigned skip, const char *prefix, char *out, size_t capacity)
{
    ti_part parts[TI_NAME_MAX];
    const xx_codepage *cp = xx_codepage_by_number(1252);
    unsigned count = ti_split(s, n, parts, TI_NAME_MAX), i;
    size_t at;
    if (!cp || count <= skip) return false;
    at = (size_t)xx_rt_snprintf(out, capacity, "%s", prefix);
    if (at >= capacity) return false;
    for (i = skip; i < count; ++i) {
        size_t used = 0, written = 0;
        if (at + 2U >= capacity) return false;
        if (at) out[at++] = '/';
        if (parts[i].len == 2U && s[parts[i].at] == '.' && s[parts[i].at + 1U] == '.') {
            out[at++] = '_';
            continue;
        }
        if (xx_codepage_to_utf8(cp, s + parts[i].at, parts[i].len, (unsigned char *)out + at, capacity - at - 1U, &used, &written) != XX_CODEPAGE_OK ||
            used != parts[i].len)
            return false;
        at += written;
    }
    out[at] = 0;
    return true;
}

/* A name not used yet in this archive: "<stem> (N)<ext>". */
static bool ti_unique(pm_stream *s, size_t from, char *name, size_t capacity)
{
    char base[TI_PATH_MAX];
    unsigned copy;
    for (copy = 2U; copy < 1000U; ++copy) {
        size_t i;
        bool taken = false;
        for (i = from; i < s->count && !taken; ++i) {
            const char *other = s->items[i].display_name;
            taken = other && xx_str_icmp(other, name) == 0;
        }
        if (!taken) return true;
        if (copy == 2U) xx_rt_snprintf(base, sizeof(base), "%s", name);
        {
            const char *slash = strrchr(base, '/'), *dot = strrchr(base, '.');
            size_t stem = dot && (!slash || dot > slash + 1) ? (size_t)(dot - base) : strlen(base);
            if (stem >= capacity) return false;
            memcpy(name, base, stem);
            if ((size_t)xx_rt_snprintf(name + stem, capacity - stem, " (%u)%s", copy, base + stem) >= capacity - stem) return false;
        }
    }
    return false;
}

static bool ti_archive(Abstractformat *f, pm_stream *s, ac_blob *b, uint32_t a, uint32_t limit, uint32_t count, const char *prefix)
{
    unsigned skip = ti_common(b->p, a, count);
    uint32_t k, r = a + 5U;
    size_t from = s->count;
    for (k = 0; k < count; ++k) {
        uint32_t data, end, plain;
        uint8_t *out;
        size_t written = 0, consumed = 0;
        char path[TI_PATH_MAX];
        pm_member *m;
        if (!ac_poll(b) || !ti_record(b->p, a, r, limit, &data, &end, &plain)) return false;
        if (!ti_path(b->p + r + 0x15U, b->p[r + 0x14U], skip, prefix, path, sizeof(path))) xx_rt_snprintf(path, sizeof(path), "%s/file%05u.bin", prefix, (unsigned)k);
        if (!ti_unique(s, from, path, sizeof(path))) return false;
        if (plain > AC_MAX_BYTES || end - data < 6U || !xx_zlib_stream_header_is_valid(b->p + data, end - data)) return ac_error(b, "TInstall member is not a zlib stream");
        out = ac_alloc(b, plain);
        if (!out) return false;
        if (!xx_zlib_stream_decode_memory_checked(b->p + data, end - data, out, plain ? plain : 1U, &written, &consumed, XX_ZLIB_STREAM_TRAILER_REQUIRED) ||
            written != plain || consumed != end - data) {
            ac_release(b, out, plain);
            return ac_error(b, "TInstall member does not decode");
        }
        if (!ac_memory(f, s, b, "member", out, plain, end - data, 8U)) return false;
        m = &s->items[s->count - 1U];
        m->display_name = xx_str_dup(path);
        if (!m->display_name) return false;
        xx_rt_snprintf(m->name, sizeof(m->name), "%s", path);
        r = end;
    }
    return r == limit;
}

static bool ti_parse(Abstractformat *f, pm_stream *s, ac_blob *b)
{
    uint32_t first, second, end, presetup, setup;
    if (!ti_trailer(b->p, b->n, &first, &second, &end)) return false;
    presetup = ti_count(b->p, first, second);
    setup = ti_count(b->p, second, end);
    if (!presetup || !setup) return false;
    return ti_archive(f, s, b, first, second, presetup, "presetup") && ti_archive(f, s, b, second, end, setup, "setup.1") && s->count != 0;
}

/* Detection over the device: the trailer at the end of the file and the
 * first record of both archives. */
bool xx_tinstall_is_valid_device(xx_io_device *device, int64_t base)
{
    uint8_t tail[TI_TRAILER], head[5U + TI_RECORD_MIN];
    int64_t total = device ? xx_io_total_size(device) : -1;
    uint32_t a, m1, bb, e1, n;
    if (!device || base < 0 || total - base < (int64_t)(0x40U + 2U * (5U + TI_RECORD_MIN) + TI_TRAILER) || total - base > (int64_t)UINT32_MAX) return false;
    n = (uint32_t)(total - base);
    if (!xx_io_read_at(device, base + n - TI_TRAILER, tail, sizeof(tail)) || memcmp(tail, ti_magic, 15U)) return false;
    a = xx_data_get_u32(tail + 16U, 4, 0, false);
    m1 = xx_data_get_u32(tail + 20U, 4, 0, false);
    bb = xx_data_get_u32(tail + 24U, 4, 0, false);
    e1 = xx_data_get_u32(tail + 28U, 4, 0, false);
    if (bb == 0 || m1 != bb - 1U || e1 + 1U != n - TI_TRAILER || a < 0x40U || a + 5U + TI_RECORD_MIN > bb || bb + 5U + TI_RECORD_MIN > n - TI_TRAILER) return false;
    if (!xx_io_read_at(device, base + a, head, sizeof(head)) || !xx_data_get_u32(head, 4, 0, false) || head[4] > 1U || xx_data_get_u32(head + 5U, 4, 0, false) != 1U)
        return false;
    if (!xx_io_read_at(device, base + bb, head, sizeof(head)) || !xx_data_get_u32(head, 4, 0, false) || head[4] > 1U || xx_data_get_u32(head + 5U, 4, 0, false) != 1U)
        return false;
    return true;
}

AC_PARSE(ti_parse)
AC_DEFINE(tinstall, XX_FILE_TYPE_TINSTALL, "exe")
