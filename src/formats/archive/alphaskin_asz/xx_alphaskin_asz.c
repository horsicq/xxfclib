/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * AlphaControls skin packages (.asz; also seen renamed to N.bin), the packed
 * form of a skin folder (Options.dat INI plus its bitmaps). All fields are
 * little endian:
 *
 *   0x00  "ASzf"
 *   0x04  u32  member count (non-zero)
 *   then per member:
 *         u32  name length (1..1024)
 *         name (no terminator)
 *         u32  unpacked size
 *         zlib stream (78 01/5E/9C/DA ... Adler-32)
 *
 * The packed length is not stored: a member ends where its zlib stream ends,
 * so the stream is decoded with the checked decoder, which reports how much
 * input it used and verifies the Adler-32. The decoded length must equal the
 * unpacked size and the last member must end at the end of the file.
 */
#include "xxfclib/formats/archive/alphaskin_asz/xx_alphaskin_asz.h"
#include "../../xx_legacy_archive.h"
#include "../../xx_archive_output_name.h"
#include "xxfclib/algo/deflate/xx_deflate.h"
#include "xxfclib/strings/xx_string.h"
#include <string.h>

#define ASZ_MAX_NAME 1024U

static bool asz_zlib_header(const uint8_t *p)
{
    return p[0] == 0x78U && !(p[1] & 0x20U) && ((((uint32_t)p[0] << 8) | p[1]) % 31U) == 0;
}

static bool asz_parse(Abstractformat *f, pm_stream *s, ac_blob *b)
{
    uint32_t count, i, at = 8;
    if (b->n < 8U + 4U + 1U + 4U + 6U || memcmp(b->p, "ASzf", 4)) return false;
    count = xx_data_get_u32(b->p + 4, 4, 0, false);
    if (!count || count > AC_MAX_MEMBERS || count > (b->n - 8U) / 15U) return false;
    for (i = 0; i < count; ++i) {
        uint32_t name_n, plain;
        size_t written = 0, consumed = 0;
        char name[ASZ_MAX_NAME + 1U];
        uint8_t *out;
        pm_member *m;
        if (!ac_poll(b) || !ac_span(b, at, 4U)) return false;
        name_n = xx_data_get_u32(b->p + at, 4, 0, false);
        at += 4U;
        if (!name_n || name_n > ASZ_MAX_NAME || !ac_span(b, at, name_n + 4U + 6U)) return false;
        if (!ac_name(name, sizeof(name), b->p + at, name_n) || strlen(name) != name_n) return false;
        xx_archive_flat_name(name);
        at += name_n;
        plain = xx_data_get_u32(b->p + at, 4, 0, false);
        at += 4U;
        if (plain > AC_MAX_BYTES || !asz_zlib_header(b->p + at)) return ac_error(b, "ASZ member is not a zlib stream");
        out = ac_alloc(b, plain);
        if (!out) return false;
        if (!xx_zlib_stream_decode_memory_checked(b->p + at, b->n - at, out, plain ? plain : 1U, &written, &consumed, XX_ZLIB_STREAM_TRAILER_REQUIRED) ||
            written != plain || !consumed || consumed > b->n - at) {
            ac_release(b, out, plain);
            return ac_error(b, "ASZ member does not inflate to its stored size");
        }
        if (!ac_memory(f, s, b, "member", out, plain, (uint32_t)consumed, 8U)) return false;
        m = &s->items[s->count - 1U];
        m->display_name = xx_str_dup(name);
        if (!m->display_name) return false;
        xx_rt_snprintf(m->name, sizeof(m->name), "%s", name);
        at += (uint32_t)consumed;
    }
    /* Nothing follows the last member in the packages seen; trailing bytes
     * would mean the count or a stream was misread. */
    if (at != b->n) return ac_error(b, "ASZ data after the last member");
    return s->count != 0;
}
AC_PARSE(asz_parse)
AC_DEFINE(alphaskin_asz, XX_FILE_TYPE_ALPHASKIN_ASZ, "asz")
