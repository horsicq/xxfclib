/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Angelica File Package (.pck), the resource archive of the Angelica engine
 * (Perfect World Co.); format version 2.2 with 32-bit offsets.
 *
 *   0x00  u32 0x4DCA23EF
 *   0x04  u32 file size
 *   0x08  u32 0x56A089B7
 *   0x0c  member payloads, back to back
 *   T     entry table, one record per member:
 *           u32 size ^ key1, u32 size ^ key2 (both must give the same size, <= 276)
 *           size bytes: the 276-byte entry, as a zlib stream when size < 276
 *         entry: char path[260] (NUL-terminated, '\\' separators), u32 offset,
 *                u32 size, u32 packed size, u32 0
 *   EOF-280  u32 guard0, u32 version 0x00020002, u32 T ^ key1, u32 flags,
 *            char description[252], u32 guard1, u32 entry count, u32 version
 *
 * A member is a zlib stream when its packed size is below its size, and is
 * stored otherwise. The two XOR keys belong to the game build; the guard words
 * tell the builds apart. Nothing is encrypted. All little-endian.
 */
#include "xxfclib/formats/game/angelica/xx_angelica.h"
#include "../../xx_legacy_archive.h"
#include "xxfclib/algo/deflate/xx_deflate.h"
#include "xxfclib/codepages/xx_codepage.h"
#include "xxfclib/io/xx_io.h"
#include "xxfclib/strings/xx_string.h"
#include <stdio.h>
#include <string.h>

#define ANG_HEAD 12U
#define ANG_TAIL 280U
#define ANG_ENTRY 276U
#define ANG_NAME 260U
#define ANG_MAX_ENTRIES 1000000U
#define ANG_MAX_TABLE (64U * 1024U * 1024U)

typedef struct ang_keys {
    uint32_t guard0, guard1, flags_mask, flags, key1, key2;
} ang_keys;
/* guard0, guard1, then an optional flags test, then the table keys. */
static const ang_keys ang_known[] = {
    {0xFDFDFEEEU, 0xF00DBEEFU, 0xFFFFFFFFU, 0x04030201U, 0x14ABF285U, 0x4D9CB0B4U},
    {0xFDFDFEEEU, 0xF00DBEEFU, 0U, 0U, 0xA8937462U, 0xF1A43653U},
    {0x5DA82A50U, 0x79D29F4AU, 0U, 0U, 0xB6CD2509U, 0x6C9FC1B5U},
    {0x7B2A7820U, 0xA75DC142U, 0U, 0U, 0x62A4F9E1U, 0x3520C3D5U},
};

static uint32_t ang_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* A write-only device that forwards to `target` (or discards) and fails as
 * soon as more than `limit` bytes arrive. */
typedef struct ang_limit {
    xx_io_device device;
    xx_io_device *target;
    uint64_t written, limit;
} ang_limit;
static ssize_t ang_limit_write(xx_io_device *self, const void *buffer, size_t size)
{
    ang_limit *limit = (ang_limit *)self;
    size_t done = 0;
    if (size > (SIZE_MAX >> 1) || (uint64_t)size > limit->limit - limit->written) return -1;
    while (limit->target && done < size) {
        ssize_t n = xx_io_write(limit->target, (const uint8_t *)buffer + done, size - done);
        if (n <= 0 || (size_t)n > size - done) return -1;
        done += (size_t)n;
    }
    limit->written += (uint64_t)size;
    return (ssize_t)size;
}

/* A packed member: one zlib stream that must give exactly the stated size
 * and carry a matching Adler-32. */
static bool ang_inflate(Abstractformat *f, pm_member *m, xx_io_device *output, xx_pd_struct *pd)
{
    uint8_t header[2];
    ang_limit limit;
    if ((pd && xx_pd_is_stopped(pd)) || m->packed_size < 2 || !pm_read(f, m->offset - f->base_address, header, sizeof(header)) ||
        !xx_zlib_stream_header_is_valid(header, sizeof(header)))
        return false;
    xx_mem_zero(&limit, sizeof(limit));
    limit.device.write = ang_limit_write;
    limit.target = output;
    limit.limit = (uint64_t)m->size;
    return xx_zlib_stream_unpack_device_checked(f->device, m->offset, m->packed_size, &limit.device, NULL, XX_ZLIB_STREAM_TRAILER_REQUIRED, pd) &&
           limit.written == limit.limit;
}

static bool ang_utf8(const uint8_t *p, size_t n)
{
    size_t i = 0;
    while (i < n) {
        uint8_t c = p[i];
        size_t more = c < 0x80U ? 0U : (c & 0xe0U) == 0xc0U && c >= 0xc2U ? 1U : (c & 0xf0U) == 0xe0U ? 2U : (c & 0xf8U) == 0xf0U && c <= 0xf4U ? 3U : 4U;
        if (more == 4U || more > n - i - 1U) return false;
        while (more--)
            if ((p[++i] & 0xc0U) != 0x80U) return false;
        ++i;
    }
    return true;
}

/* The stored path becomes a relative '/' path in UTF-8. Paths are GBK in the
 * Chinese builds; a byte that cannot be converted becomes '_'. Rooted paths,
 * "." / ".." components and control bytes are refused. */
static char *ang_path(const uint8_t *raw, size_t n)
{
    char *name = (char *)xx_mem_alloc(n * 3U + 1U);
    size_t out = 0, i, start = 0;
    if (!name || !n) goto bad;
    if (ang_utf8(raw, n)) {
        memcpy(name, raw, n);
        out = n;
    } else {
        const xx_codepage *cp = xx_codepage_by_number(936U);
        size_t used = 0, written = 0;
        if (cp && xx_codepage_to_utf8(cp, raw, n, (unsigned char *)name, n * 3U, &used, &written) == XX_CODEPAGE_OK && used == n) out = written;
        else
            for (i = 0; i < n; ++i) name[out++] = raw[i] < 0x80U ? (char)raw[i] : '_';
    }
    name[out] = 0;
    for (i = 0; i <= out; ++i) {
        unsigned char c = (unsigned char)name[i];
        if (c == '\\') name[i] = '/';
        if (c && (c < 32U || c == ':')) goto bad;
        if (!c || name[i] == '/') {
            size_t z = i - start;
            if (!z || (z == 1U && name[start] == '.') || (z == 2U && name[start] == '.' && name[start + 1U] == '.')) goto bad;
            start = i + 1U;
        }
    }
    return name;
bad:
    xx_mem_free(name);
    return NULL;
}

static bool ang_table(Abstractformat *f, pm_stream *s, const uint8_t *table, uint32_t table_size, uint32_t count, const ang_keys *keys, uint32_t payload_end,
                      uint64_t limit, xx_pd_struct *pd)
{
    uint8_t entry[ANG_ENTRY];
    uint32_t at = 0, index;
    uint64_t used = sizeof(pm_stream) + (uint64_t)table_size;
    for (index = 0; index < count; ++index) {
        uint32_t size, check, offset, plain, packed;
        size_t written = 0, consumed = 0, length = 0;
        const uint8_t *record;
        char *name;
        pm_member *m;
        if ((pd && xx_pd_is_stopped(pd)) || table_size - at < 8U) return false;
        size = ang_u32(table + at) ^ keys->key1;
        check = ang_u32(table + at + 4U) ^ keys->key2;
        at += 8U;
        if (size != check || !size || size > ANG_ENTRY || size > table_size - at) return false;
        if (size == ANG_ENTRY) record = table + at;
        else {
            if (!xx_zlib_stream_decode_memory_checked(table + at, size, entry, sizeof(entry), &written, &consumed, XX_ZLIB_STREAM_TRAILER_REQUIRED) ||
                written != ANG_ENTRY || consumed != size)
                return false;
            record = entry;
        }
        at += size;
        while (length < ANG_NAME && record[length]) ++length;
        offset = ang_u32(record + 260U);
        plain = ang_u32(record + 264U);
        packed = ang_u32(record + 268U);
        if (length == ANG_NAME || offset < ANG_HEAD || offset > payload_end || packed > payload_end - offset || (!packed && plain)) return false;
        used += (s->count == s->capacity ? (uint64_t)(s->capacity ? s->capacity : 8U) * sizeof(pm_member) : 0U) + length * 3U + 1U;
        if (used > limit || !(name = ang_path(record, length))) return false;
        if (!pm_add(f, s, "member", (int64_t)offset, (int64_t)packed)) {
            xx_mem_free(name);
            return false;
        }
        m = &s->items[s->count - 1U];
        m->display_name = name;
        m->size = plain;
        if (packed < plain) {
            m->compression_method = 8U;
            m->read_all = ang_inflate;
        }
    }
    return at == table_size;
}

static bool pm_parse(Abstractformat *f, pm_stream *s, xx_pd_struct *pd)
{
    xx_legacy_archive_info *r = (xx_legacy_archive_info *)f;
    uint8_t head[ANG_HEAD], tail[ANG_TAIL];
    uint8_t *table = NULL;
    const xx_var *v;
    uint64_t limit = UINT64_C(256) * 1024U * 1024U;
    int64_t n = pm_available(f);
    uint32_t count, flags, table_at_masked;
    size_t k;
    bool ok = false;
    r->incomplete = false;
    r->note = NULL;
    r->number_of_records = 0;
    if ((pd && xx_pd_is_stopped(pd)) || n < (int64_t)(ANG_HEAD + ANG_TAIL + 8U) || n > (int64_t)UINT32_MAX || !pm_read(f, 0, head, sizeof(head)) ||
        ang_u32(head) != 0x4DCA23EFU || ang_u32(head + 8U) != 0x56A089B7U || ang_u32(head + 4U) != (uint32_t)n ||
        !pm_read(f, n - (int64_t)ANG_TAIL, tail, sizeof(tail)) || ang_u32(tail + 4U) != 0x00020002U || ang_u32(tail + 276U) != 0x00020002U)
        return false;
    v = ac_option(f, XX_META_ID_OPT_MEMORY_LIMIT);
    if (v) limit = xx_var_get_u64(v);
    table_at_masked = ang_u32(tail + 8U);
    flags = ang_u32(tail + 12U);
    count = ang_u32(tail + 272U);
    if (!count || count > ANG_MAX_ENTRIES) return false;
    for (k = 0; k < sizeof(ang_known) / sizeof(ang_known[0]) && !ok; ++k) {
        const ang_keys *keys = &ang_known[k];
        uint32_t table_at, table_size, payload_end = (uint32_t)n - ANG_TAIL;
        if (keys->guard0 != ang_u32(tail) || keys->guard1 != ang_u32(tail + 268U) || (flags & keys->flags_mask) != keys->flags) continue;
        table_at = table_at_masked ^ keys->key1;
        if (table_at < ANG_HEAD || table_at > payload_end) continue;
        table_size = payload_end - table_at;
        /* Every record takes its two size words and at least a short zlib stream. */
        if (table_size > ANG_MAX_TABLE || (uint64_t)count * 16U > table_size || (uint64_t)table_size + sizeof(pm_stream) > limit) continue;
        if (!table && !(table = (uint8_t *)xx_mem_alloc(ANG_MAX_TABLE < payload_end ? ANG_MAX_TABLE : payload_end))) return false;
        if (!pm_read(f, (int64_t)table_at, table, table_size)) break;
        ok = ang_table(f, s, table, table_size, count, keys, table_at, limit, pd);
        if (!ok) {
            /* Another build's keys may still fit: drop what this try added. */
            while (s->count) {
                pm_member *m = &s->items[--s->count];
                xx_mem_free(m->display_name);
                m->display_name = NULL;
            }
            if (pd && xx_pd_is_stopped(pd)) break;
        }
    }
    xx_mem_free(table);
    if (ok) {
        s->size = n;
        r->number_of_records = s->count;
    } else if (pd && !pd->last_error && !xx_pd_is_stopped(pd)) xx_pd_set_error(pd, 1, "Angelica package: the entry table does not hold up under any known key pair");
    return ok;
}
AC_DEFINE(angelica, XX_FILE_TYPE_ANGELICA, "pck")
