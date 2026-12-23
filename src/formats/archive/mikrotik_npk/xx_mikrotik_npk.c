/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * MikroTik RouterOS package (.npk).
 *
 *   +0  u32 0xBAD0F11E (bytes 1e f1 d0 ba)
 *   +4  u32 size of the parts that follow (the package ends at 8 + this)
 *   +8  parts: u16 type, u32 length, length bytes
 *
 * Part types used here (the others are kept out: descriptions, digests,
 * signatures, dependency lists, ...):
 *   1, 18  package header; the first 16 bytes are the NUL-padded package name
 *   21     squashfs image of the package: published as <package>/<package>.sfs
 *   4      one zlib stream (Adler-32 checked) holding file records:
 *            +0 u16 mode, +2 ..., +24 u32 size, +28 u16 name length,
 *            +30 name (ISO-8859-1), then size bytes of data
 *          regular files (mode & 0xf000 == 0x8000) are published as
 *          <package>/files/<name>; directories and links are skipped.
 *
 * The part chain must end exactly at the declared end and every file record
 * must end exactly at the end of its stream; a combined package carries one
 * header part per package, so names follow the latest header.
 */
#include "xxfclib/formats/archive/mikrotik_npk/xx_mikrotik_npk.h"
#include "../../xx_legacy_archive.h"
#include "xxfclib/algo/deflate/xx_deflate.h"
#include "xxfclib/io/xx_io.h"
#include "xxfclib/strings/xx_string.h"
#include <stdio.h>
#include <string.h>

#define NPK_MAGIC 0xBAD0F11EU
#define NPK_MAX_PARTS 100000U
#define NPK_MAX_NAME 4096U

static uint32_t npk_u16(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8);
}
static uint32_t npk_u32(const uint8_t *p)
{
    return npk_u16(p) | (npk_u16(p + 2) << 16);
}

/* "<package>/<middle><name>" with the ISO-8859-1 name turned into UTF-8,
 * leading and doubled separators dropped. NULL for an empty name or one with
 * control bytes, a "." or a ".." component. */
static char *npk_path(const char *package, const char *middle, const uint8_t *raw, size_t n)
{
    size_t lp = strlen(package), lm = strlen(middle), i, o, start;
    char *path = (char *)xx_mem_alloc(lp + 1U + lm + 2U * n + 1U);
    if (!path) return NULL;
    memcpy(path, package, lp);
    path[lp] = '/';
    memcpy(path + lp + 1U, middle, lm);
    o = start = lp + 1U + lm;
    for (i = 0; i < n; ++i) {
        uint8_t c = raw[i];
        if (c < 0x20U || c == 0x7fU) goto bad;
        if (c == '/' || c == '\\') {
            if (o > start && path[o - 1U] != '/') path[o++] = '/';
        } else if (c < 0x80U) path[o++] = (char)c;
        else {
            path[o++] = (char)(0xc0U | (c >> 6));
            path[o++] = (char)(0x80U | (c & 0x3fU));
        }
    }
    while (o > start && path[o - 1U] == '/') --o;
    if (o == start) goto bad;
    path[o] = 0;
    /* no "." or ".." component in the name part */
    for (i = start; i <= o; ++i)
        if (!path[i] || path[i] == '/') {
            size_t z = i - start;
            if ((z == 1U && path[start] == '.') || (z == 2U && path[start] == '.' && path[start + 1U] == '.')) goto bad;
            start = i + 1U;
        }
    return path;
bad:
    xx_mem_free(path);
    return NULL;
}

static bool npk_package_name(char out[17], const uint8_t *p, uint32_t n)
{
    uint32_t i;
    for (i = 0; i < 16U && i < n && p[i]; ++i) {
        uint8_t c = p[i];
        if (c <= 0x20U || c >= 0x7fU || c == '/' || c == '\\' || c == ':') return false;
        out[i] = (char)c;
    }
    out[i] = 0;
    return i != 0 && !(i == 1U && out[0] == '.') && !(i == 2U && out[0] == '.' && out[1] == '.');
}

/* Inflate one zlib part into a buffer of the blob's budget; grows the buffer
 * while the output fills it. */
static uint8_t *npk_inflate(ac_blob *b, const uint8_t *in, uint32_t n, uint32_t *size, uint32_t *allocated)
{
    uint64_t cap = (uint64_t)n * 2U + 65536U;
    if (cap > AC_MAX_BYTES) cap = AC_MAX_BYTES;
    for (;;) {
        size_t written = 0, consumed = 0;
        uint8_t *out = ac_alloc(b, (uint32_t)cap);
        if (!out) return NULL;
        if (xx_zlib_stream_decode_memory_checked(in, n, out, (size_t)cap, &written, &consumed, XX_ZLIB_STREAM_TRAILER_REQUIRED) && consumed == n &&
            written < cap) {
            *size = (uint32_t)written;
            *allocated = (uint32_t)cap;
            return out;
        }
        ac_release(b, out, (uint32_t)cap);
        if (written < cap || cap >= AC_MAX_BYTES || !ac_poll(b)) return NULL;
        cap *= 2U;
        if (cap > AC_MAX_BYTES) cap = AC_MAX_BYTES;
    }
}

static bool npk_files(Abstractformat *f, pm_stream *s, ac_blob *b, const char *package, const uint8_t *u, uint32_t n)
{
    uint32_t q = 0;
    while (q < n) {
        uint32_t mode, size, name_size;
        if (!ac_poll(b) || n - q < 30U) return false;
        mode = npk_u16(u + q);
        size = npk_u32(u + q + 24);
        name_size = npk_u16(u + q + 28);
        if (name_size > n - q - 30U || size > n - q - 30U - name_size || name_size > NPK_MAX_NAME) return false;
        if ((mode & 0xf000U) == 0x8000U) {
            char *path = npk_path(package, "files/", u + q + 30, name_size);
            uint8_t *copy;
            if (!path) return false;
            copy = ac_alloc(b, size);
            if (!copy) {
                xx_mem_free(path);
                return false;
            }
            memcpy(copy, u + q + 30 + name_size, size);
            if (!ac_memory(f, s, b, "file", copy, size, size, 0U)) {
                xx_mem_free(path);
                return false;
            }
            s->items[s->count - 1U].display_name = path;
        }
        q += 30U + name_size + size;
    }
    return true;
}

static bool pm_parse(Abstractformat *f, pm_stream *s, xx_pd_struct *pd)
{
    xx_legacy_archive_info *r = (xx_legacy_archive_info *)f;
    const xx_var *v;
    ac_blob b;
    uint8_t head[8];
    char package[17] = "main";
    int64_t n = pm_available(f), end, at = 8;
    uint32_t parts = 0;
    bool ok = false;
    r->incomplete = false;
    r->note = NULL;
    r->number_of_records = 0;
    xx_mem_zero(&b, sizeof(b));
    b.pd = pd;
    b.limit = UINT64_C(256) * 1024U * 1024U;
    v = ac_option(f, XX_META_ID_OPT_MEMORY_LIMIT);
    if (v) b.limit = xx_var_get_u64(v);
    b.used = sizeof(pm_stream);
    if ((pd && xx_pd_is_stopped(pd)) || n < 14 || !pm_read(f, 0, head, sizeof(head)) || npk_u32(head) != NPK_MAGIC) return false;
    end = 8 + (int64_t)npk_u32(head + 4);
    if (end > n || end < 14) return false;
    while (end - at >= 6) {
        uint8_t ph[6];
        uint32_t type, length;
        int64_t body;
        if (!ac_poll(&b) || ++parts > NPK_MAX_PARTS || !pm_read(f, at, ph, sizeof(ph))) goto done;
        type = npk_u16(ph);
        length = npk_u32(ph + 2);
        body = at + 6;
        if ((int64_t)length > end - body) goto done;
        if (type == 1U || type == 18U) {
            uint8_t name[16];
            uint32_t take = length < 16U ? length : 16U;
            xx_mem_zero(name, sizeof(name));
            if (!pm_read(f, body, name, take) || !npk_package_name(package, name, take)) goto done;
        } else if (type == 21U && length) {
            char *path = npk_path(package, "", (const uint8_t *)package, strlen(package));
            char *full = path ? xx_str_concat3(path, ".", "sfs") : NULL;
            uint64_t growth = s->count == s->capacity ? (uint64_t)(s->capacity ? s->capacity : 8U) * sizeof(pm_member) : 0U;
            xx_mem_free(path);
            if (!full) goto done;
            if (s->count >= AC_MAX_MEMBERS || b.used + growth > b.limit || !pm_add(f, s, "image", body, (int64_t)length)) {
                xx_mem_free(full);
                goto done;
            }
            b.used += growth;
            s->items[s->count - 1U].display_name = full;
        } else if (type == 4U && length) {
            uint8_t *packed, *plain;
            uint32_t plain_size = 0, plain_cap = 0;
            bool walked;
            if (length > AC_MAX_BYTES || !(packed = ac_alloc(&b, length))) goto done;
            if (!pm_read(f, body, packed, length)) {
                ac_release(&b, packed, length);
                goto done;
            }
            plain = npk_inflate(&b, packed, length, &plain_size, &plain_cap);
            ac_release(&b, packed, length);
            if (!plain) goto done;
            walked = npk_files(f, s, &b, package, plain, plain_size);
            ac_release(&b, plain, plain_cap);
            if (!walked) goto done;
        }
        at = body + (int64_t)length;
    }
    ok = at == end && s->count > 0;
done:
    if (ok) {
        s->size = end;
        r->number_of_records = s->count;
    } else if (pd && !pd->last_error && !xx_pd_is_stopped(pd)) xx_pd_set_error(pd, 1, "MikroTik NPK part chain does not hold up");
    return ok;
}
AC_DEFINE(mikrotik_npk, XX_FILE_TYPE_MIKROTIK_NPK, "npk")
