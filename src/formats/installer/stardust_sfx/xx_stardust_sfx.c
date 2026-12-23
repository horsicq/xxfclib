/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Stardust SFX (the self-extractor of the Stardust screensaver packages).
 * Measured on 6 packages (scenic HP, Setup x2, auspiciousaustralia,
 * christmasalight, boatingabout). From the end of the PE sections:
 *
 *   u8[8]  78 56 34 12 78 56 34 12
 *   u32    entry count
 *   then one of two header shapes, told apart by the first entry's data
 *   offset (it must point just past the entry table):
 *     A (2005+): 0x2C zero bytes, entries of 0x118 bytes:
 *          char name[260], u32 plain size, u32 stored size,
 *          u32 data offset (absolute), u32 compressed, u32 (0/1)
 *     B (1scenichp): a 0x400-byte message text from +0x38, entries of 0x13C
 *          bytes: u32 2, 16 zero bytes, a SYSTEMTIME, then the fields of A
 *   the data of every entry back to back in entry order, ending at EOF
 *
 * Compressed data is a zlib stream (Adler-32 checked); the reader requires
 * every offset to follow the previous entry and the last to end at EOF.
 */
#include "xxfclib/formats/installer/stardust_sfx/xx_stardust_sfx.h"
#include "../../xx_legacy_archive.h"
#include "../../xx_archive_output_name.h"
#include "xxfclib/algo/deflate/xx_deflate.h"

#define SD_NAME 260U
#define SD_MAX_COUNT 4096U
static const uint8_t sd_magic[8] = {0x78, 0x56, 0x34, 0x12, 0x78, 0x56, 0x34, 0x12};

static bool sd_overlay(const ac_blob *b, uint32_t *overlay)
{
    uint32_t pe, count, opt, table, i, end = 0;
    if (!ac_span(b, 0x3C, 4)) return false;
    pe = xx_data_get_u32(b->p + 0x3C, 4, 0, false);
    if (!ac_span(b, pe, 24U) || xx_rt_memcmp(b->p + pe, "PE\0\0", 4)) return false;
    count = xx_data_get_u16(b->p + pe + 6U, 2, 0, false);
    opt = xx_data_get_u16(b->p + pe + 20U, 2, 0, false);
    table = pe + 24U + opt;
    if (!count || count > 96U || !ac_span(b, table, count * 40U)) return false;
    for (i = 0; i < count; ++i) {
        const uint8_t *s = b->p + table + i * 40U;
        uint32_t size = xx_data_get_u32(s + 16, 4, 0, false), at = xx_data_get_u32(s + 20, 4, 0, false);
        if (!size) continue;
        if (!ac_span(b, at, size)) return false;
        if (at + size > end) end = at + size;
    }
    *overlay = end;
    return end != 0;
}
static bool sd_parse(Abstractformat *f, pm_stream *s, ac_blob *b)
{
    static const uint32_t heads[2] = {0x38U, 0x438U}, sizes[2] = {0x118U, 0x13CU}, prefix[2] = {0U, 0x24U};
    uint32_t ov, count, shape, first = 0, size = 0, name_at = 0, i, at;
    bool found = false;
    if (b->n < 0x400U || b->p[0] != 'M' || b->p[1] != 'Z' || !sd_overlay(b, &ov) || !ac_span(b, ov, 12U) || xx_rt_memcmp(b->p + ov, sd_magic, 8)) return false;
    count = xx_data_get_u32(b->p + ov + 8U, 4, 0, false);
    if (!count || count > SD_MAX_COUNT) return false;
    for (shape = 0; shape < 2U && !found; ++shape) {
        uint64_t table_end = (uint64_t)ov + heads[shape] + (uint64_t)count * sizes[shape];
        uint32_t field = ov + heads[shape] + prefix[shape] + SD_NAME;
        if (table_end > b->n || !ac_span(b, field, 20U)) continue;
        if (xx_data_get_u32(b->p + field + 8U, 4, 0, false) == (uint32_t)table_end) {
            first = ov + heads[shape];
            size = sizes[shape];
            name_at = prefix[shape];
            found = true;
        }
    }
    if (!found) return false;
    at = first + count * size;
    for (i = 0; i < count; ++i) {
        const uint8_t *e = b->p + first + i * size;
        const uint8_t *fld = e + name_at + SD_NAME;
        uint32_t plain = xx_data_get_u32(fld, 4, 0, false), stored = xx_data_get_u32(fld + 4, 4, 0, false);
        uint32_t offset = xx_data_get_u32(fld + 8, 4, 0, false), compressed = xx_data_get_u32(fld + 12, 4, 0, false);
        char name[SD_NAME + 1U];
        pm_member *m;
        if (!ac_poll(b) || offset != at || !ac_span(b, offset, stored) || compressed > 1U || !ac_name(name, sizeof(name), e + name_at, SD_NAME)) return false;
        if (compressed) {
            size_t written = 0, consumed = 0;
            uint8_t *out;
            if (plain > AC_MAX_BYTES) return false;
            out = ac_alloc(b, plain);
            if (!out) return false;
            if (!xx_zlib_stream_decode_memory_checked(b->p + offset, stored, out, plain ? plain : 1U, &written, &consumed, XX_ZLIB_STREAM_TRAILER_REQUIRED) ||
                written != plain || consumed != stored) {
                ac_release(b, out, plain);
                return ac_error(b, "Stardust SFX member does not inflate to its stored size");
            }
            if (!ac_memory(f, s, b, "member", out, plain, stored, 8U)) return false;
        } else {
            if (plain != stored || !ac_emit(f, s, b, "member", offset, stored)) return false;
        }
        m = &s->items[s->count - 1U];
        m->display_name = xx_str_dup(name);
        if (!m->display_name) return false;
        xx_rt_snprintf(m->name, sizeof(m->name), "%s", name);
        at = offset + stored;
    }
    return at == b->n;
}
AC_PARSE(sd_parse)
AC_DEFINE(stardust_sfx, XX_FILE_TYPE_STARDUST_SFX, "exe")
