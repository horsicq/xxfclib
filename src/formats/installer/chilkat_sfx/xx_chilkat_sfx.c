/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Chilkat ZIP Self-Extractor (the Chilkat "SFX" stub; despite the name the
 * payload is not a ZIP). Measured on 6 packages (PhotoS, PhotoToCartoon,
 * VueMinder 2.08/3.09/4.0, VEDesktop). From the end of the PE sections:
 *
 *   u8[8]  07 D2 6C BF 21 59 AB AA
 *   u32    1
 *   u16    0x0200
 *   u16 n, "xmlConfig", u16 m, m bytes of <SfxConfig> XML
 *   u16    0
 *   records, each starting with the tag 9B E5 27 6D:
 *     u8 kind   0 end, 1 directory, 2 file
 *     u16 n, UTF-8 path ('/' separated, directories end in '/')
 *     u64 FILETIME, u32 attributes
 *     file data (kind 2): chunks of u32 length + bytes, a zero length ends
 *       them; a length with bit 31 set is a stored chunk of (length & 0x7FFFFFFF)
 *       bytes, otherwise the chunk is one complete raw Deflate stream
 *       (90000 or 1 MiB of output per chunk in the samples)
 *   after the end record: the Authenticode table, if any
 *
 * There is no checksum; every deflate chunk must decode to its final block.
 * <Encryption>1</Encryption> in the configuration (not seen) would mean the
 * chunks are encrypted: such packages are refused.
 */
#include "xxfclib/formats/installer/chilkat_sfx/xx_chilkat_sfx.h"
#include "../../xx_legacy_archive.h"
#include "../../xx_archive_output_name.h"
#include "xxfclib/algo/deflate/xx_deflate.h"

#define CK_TAG_LEN 4U
#define CK_CHUNK_MAX (4U * 1024U * 1024U)
#define CK_NAME_MAX 1024U
static const uint8_t ck_magic[8] = {0x07, 0xD2, 0x6C, 0xBF, 0x21, 0x59, 0xAB, 0xAA};
static const uint8_t ck_tag[CK_TAG_LEN] = {0x9B, 0xE5, 0x27, 0x6D};

/* End of the furthest PE section's raw data. */
static bool ck_overlay(const ac_blob *b, uint32_t *overlay)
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
static bool ck_has(const uint8_t *p, uint32_t n, const char *text)
{
    uint32_t k = (uint32_t)xx_rt_strlen(text), i;
    for (i = 0; i + k <= n; ++i)
        if (p[i] == (uint8_t)text[0] && !xx_rt_memcmp(p + i, text, k)) return true;
    return false;
}
/* Walks the chunks of one file from `at`; with out NULL only sizes it.
 * scratch holds one inflated chunk while sizing. */
static bool ck_chunks(ac_blob *b, uint32_t at, uint8_t *out, uint32_t cap, uint8_t *scratch, uint32_t *produced, uint32_t *next)
{
    uint64_t total = 0;
    for (;;) {
        uint32_t length;
        if (!ac_poll(b) || !ac_span(b, at, 4U)) return false;
        length = xx_data_get_u32(b->p + at, 4, 0, false);
        at += 4U;
        if (!length) break;
        if (length & 0x80000000U) {
            length &= 0x7FFFFFFFU;
            if (!length || length > CK_CHUNK_MAX || !ac_span(b, at, length)) return false;
            if (out) {
                if (length > cap - total) return false;
                xx_rt_memcpy(out + total, b->p + at, length);
            }
            total += length;
        } else {
            size_t written = 0;
            if (length > CK_CHUNK_MAX || !ac_span(b, at, length)) return false;
            if (out) {
                if (total > cap ||
                    !xx_deflate_decompress_memory_flags(b->p + at, length, out + total, (size_t)(cap - total), &written, false, XX_DEFLATE_UNPACK_ZLIB_STRICT))
                    return false;
            } else if (!xx_deflate_decompress_memory_flags(b->p + at, length, scratch, CK_CHUNK_MAX, &written, false, XX_DEFLATE_UNPACK_ZLIB_STRICT))
                return false;
            total += written;
        }
        if (total > AC_MAX_BYTES) return false;
        at += length;
    }
    *produced = (uint32_t)total;
    *next = at;
    return true;
}
static bool ck_parse(Abstractformat *f, pm_stream *s, ac_blob *b)
{
    uint32_t at, n, m;
    uint8_t *scratch;
    bool ok = false;
    if (b->n < 0x400U || b->p[0] != 'M' || b->p[1] != 'Z' || !ck_overlay(b, &at) || !ac_span(b, at, 8U + 4U + 2U + 2U) || xx_rt_memcmp(b->p + at, ck_magic, 8)) return false;
    if (xx_data_get_u32(b->p + at + 8U, 4, 0, false) != 1U || b->p[at + 12U] != 0 || b->p[at + 13U] != 2U) return false;
    at += 14U;
    n = xx_data_get_u16(b->p + at, 2, 0, false);
    if (n != 9U || !ac_span(b, at + 2U, n + 2U) || xx_rt_memcmp(b->p + at + 2U, "xmlConfig", 9)) return false;
    at += 2U + n;
    m = xx_data_get_u16(b->p + at, 2, 0, false);
    at += 2U;
    if (!ac_span(b, at, m + 2U)) return false;
    if (!ck_has(b->p + at, m, "<Encryption>0</Encryption>")) return ac_error(b, "Chilkat SFX payload is encrypted");
    {
        pm_member *c;
        if (!ac_emit(f, s, b, "member", at, m)) return false;
        c = &s->items[s->count - 1U];
        c->display_name = xx_str_dup("_sfx_config.xml");
        if (!c->display_name) return false;
        xx_rt_snprintf(c->name, sizeof(c->name), "%s", "_sfx_config.xml");
    }
    at += m;
    if (b->p[at] != 0 || b->p[at + 1U] != 0) return false;
    at += 2U;
    scratch = ac_alloc(b, CK_CHUNK_MAX);
    if (!scratch) return false;
    for (;;) {
        uint8_t kind;
        uint32_t length, size, check, next, end;
        uint8_t *out;
        char name[CK_NAME_MAX + 1U];
        pm_member *e;
        if (!ac_poll(b) || !ac_span(b, at, CK_TAG_LEN + 1U) || xx_rt_memcmp(b->p + at, ck_tag, CK_TAG_LEN)) goto done;
        kind = b->p[at + 4U];
        if (kind == 0) break;
        if (kind > 2U || !ac_span(b, at + 5U, 2U)) goto done;
        length = xx_data_get_u16(b->p + at + 5U, 2, 0, false);
        if (!length || length > CK_NAME_MAX || !ac_span(b, at + 7U, length + 12U) || !ac_name(name, sizeof(name), b->p + at + 7U, length)) goto done;
        at += 7U + length + 12U;
        if (kind == 1U) continue;
        if (!ck_chunks(b, at, NULL, 0, scratch, &size, &next)) goto done;
        out = ac_alloc(b, size);
        if (!out) goto done;
        if (!ck_chunks(b, at, out, size, scratch, &check, &end) || check != size || end != next) {
            ac_release(b, out, size);
            goto done;
        }
        if (!ac_memory(f, s, b, "member", out, size, next - at, 8U)) goto done;
        e = &s->items[s->count - 1U];
        e->display_name = xx_str_dup(name);
        if (!e->display_name) goto done;
        xx_rt_snprintf(e->name, sizeof(e->name), "%s", name);
        at = next;
    }
    ok = s->count > 1U;
done:
    ac_release(b, scratch, CK_CHUNK_MAX);
    return ok;
}
AC_PARSE(ck_parse)
AC_DEFINE(chilkat_sfx, XX_FILE_TYPE_CHILKAT_SFX, "exe")
