/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Cisco ASDM / AnyConnect plug-in packages (.sgz: anyconnectprof.sgz,
 * csdm.sgz):
 *
 *   0x00  20 bytes  opaque tag (not a SHA-1 of the file or of the plain data)
 *   0x14  u16 BE    1
 *   0x16  gzip member (deflate; header flags honoured), CRC-32 + ISIZE
 *   end   5 bytes   FF FF FF FF 00 (seen on every sample; also accepted absent)
 *
 * The gzip plain data is a record stream to its end:
 *   u16 LE name length (non-zero), name (a '/'-separated path),
 *   u32 LE data length, data.
 * The first record is "SIGNATURE" (the package signature blob); the others are
 * the jar contents (classes, META-INF, resources). The gzip CRC-32 and ISIZE
 * are checked; the records must end exactly at the end of the plain data.
 */
#include "xxfclib/formats/archive/cisco_sgz/xx_cisco_sgz.h"
#include "../../xx_legacy_archive.h"
#include "../../xx_archive_output_name.h"
#include "xxfclib/algo/crc/xx_crc.h"
#include "xxfclib/algo/deflate/xx_deflate.h"
#include "xxfclib/strings/xx_string.h"
#include <string.h>

#define SGZ_GZIP_AT 22U
#define SGZ_MAX_NAME 1024U

static const uint8_t sgz_tail[5] = {0xFF, 0xFF, 0xFF, 0xFF, 0x00};

/* Offset of the deflate data after the gzip header at SGZ_GZIP_AT, or 0. */
static uint32_t sgz_deflate_at(const ac_blob *b)
{
    uint32_t at = SGZ_GZIP_AT + 10U;
    uint8_t flags;
    if (!ac_span(b, SGZ_GZIP_AT, 10U)) return 0;
    flags = b->p[SGZ_GZIP_AT + 3U];
    if (b->p[SGZ_GZIP_AT] != 0x1FU || b->p[SGZ_GZIP_AT + 1U] != 0x8BU || b->p[SGZ_GZIP_AT + 2U] != 8U || (flags & 0xE0U)) return 0;
    if (flags & 4U) {
        uint32_t extra;
        if (!ac_span(b, at, 2U)) return 0;
        extra = (uint32_t)b->p[at] | ((uint32_t)b->p[at + 1U] << 8);
        at += 2U;
        if (!ac_span(b, at, extra)) return 0;
        at += extra;
    }
    if (flags & 8U) {
        while (at < b->n && b->p[at]) ++at;
        if (at >= b->n) return 0;
        ++at;
    }
    if (flags & 16U) {
        while (at < b->n && b->p[at]) ++at;
        if (at >= b->n) return 0;
        ++at;
    }
    if (flags & 2U) {
        if (!ac_span(b, at, 2U)) return 0;
        at += 2U;
    }
    return at;
}
static bool sgz_name(const uint8_t *p, uint32_t n, char *out, size_t cap)
{
    uint32_t i;
    if (!n || n >= cap) return false;
    for (i = 0; i < n; ++i) {
        uint8_t c = p[i];
        if (c < 0x20U || c == 0x7FU) return false;
        out[i] = c == '\\' ? '/' : (char)c;
    }
    out[n] = 0;
    return xx_archive_relative_name_ok(out);
}
static bool sgz_parse(Abstractformat *f, pm_stream *s, ac_blob *b)
{
    uint32_t deflate_at, trailer_at, plain_n, crc, at = 0;
    size_t written = 0;
    xx_deflate_decode_status status = XX_DEFLATE_DECODE_BAD_DATA;
    uint8_t *plain;
    bool ok = true;
    if (b->n < SGZ_GZIP_AT + 18U || b->p[20] != 0 || b->p[21] != 1U || !(deflate_at = sgz_deflate_at(b))) return false;
    trailer_at = b->n - 8U;
    if (b->n >= SGZ_GZIP_AT + 23U && !memcmp(b->p + b->n - 5U, sgz_tail, 5U)) trailer_at = b->n - 13U;
    if (trailer_at < deflate_at) return false;
    crc = xx_data_get_u32(b->p + trailer_at, 4, 0, false);
    plain_n = xx_data_get_u32(b->p + trailer_at + 4U, 4, 0, false);
    if (!plain_n || plain_n > AC_MAX_BYTES) return ac_error(b, "SGZ plain size out of range");
    if (!(plain = ac_alloc(b, plain_n))) return false;
    if (!xx_deflate_decompress_memory_ex(b->p + deflate_at, trailer_at - deflate_at, plain, plain_n, &written, false, &status) || written != plain_n ||
        xx_crc32_calc(0, plain, plain_n) != crc) {
        ac_release(b, plain, plain_n);
        return ac_error(b, "SGZ gzip stream does not inflate or fails its CRC-32");
    }
    while (at < plain_n) {
        char name[SGZ_MAX_NAME + 1U];
        uint32_t name_n, data_n;
        uint8_t *copy;
        pm_member *m;
        if (!ac_poll(b) || plain_n - at < 2U) break;
        name_n = (uint32_t)plain[at] | ((uint32_t)plain[at + 1U] << 8);
        at += 2U;
        if (name_n > SGZ_MAX_NAME || plain_n - at < name_n || plain_n - at - name_n < 4U || !sgz_name(plain + at, name_n, name, sizeof(name))) break;
        at += name_n;
        data_n = xx_data_get_u32(plain + at, 4, 0, false);
        at += 4U;
        if (data_n > plain_n - at) break;
        if (!(copy = ac_alloc(b, data_n))) {
            ok = false;
            break;
        }
        if (data_n) memcpy(copy, plain + at, data_n);
        at += data_n;
        if (!ac_memory(f, s, b, "member", copy, data_n, data_n, 8U)) {
            ok = false;
            break;
        }
        m = &s->items[s->count - 1U];
        m->display_name = xx_str_dup(name);
        if (!m->display_name) {
            ok = false;
            break;
        }
        xx_rt_snprintf(m->name, sizeof(m->name), "%s", name);
    }
    ac_release(b, plain, plain_n);
    if (!ok) return false;
    if (at != plain_n || !s->count) return ac_error(b, "SGZ record stream is damaged");
    return true;
}
AC_PARSE(sgz_parse)
AC_DEFINE(cisco_sgz, XX_FILE_TYPE_CISCO_SGZ, "sgz")
