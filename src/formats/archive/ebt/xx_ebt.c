/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Loose EBT e-book files (the folder form of the xdf5ebt package that
 * archive/xdf_ebt reads):
 *
 *   h.ebt   "YBD" 02, u32 0, a 32-byte opaque block (an integrity tag), then
 *           a zlib stream holding an uncompressed SWF ("FWS") header with the
 *           book's fonts and no End tag.
 *   N.ebt   a 32-byte opaque block, then a zlib stream of SWF tags: one
 *           DefineSprite (the page) and the PlaceObject2 that shows it.
 *
 * Neither part is encrypted; the zlib streams end exactly at the end of the
 * file. The member is a playable SWF: the header gets an End tag, and a page
 * is joined with the h.ebt beside it (header + page + ShowFrame + End, one
 * frame), as the package reader does. A page whose h.ebt cannot be read is
 * given as its raw tag stream (<name>.swftags).
 */
#include "xxfclib/formats/archive/ebt/xx_ebt.h"
#include "../../xx_legacy_archive.h"
#include "xxfclib/algo/deflate/xx_deflate.h"
#include "xxfclib/io/xx_io.h"
#include "xxfclib/strings/xx_string.h"
#include <stdio.h>
#include <string.h>

#define EBT_PAGE_PREFIX 32U
#define EBT_HEADER_PREFIX 40U
#define EBT_MAX_PLAIN (256U * 1024U * 1024U)

static bool ebt_is_header(const uint8_t *p, uint32_t n)
{
    return n >= EBT_HEADER_PREFIX + 6U && p[0] == 'Y' && p[1] == 'B' && p[2] == 'D' && p[3] == 2U && !p[4] && !p[5] && !p[6] && !p[7];
}
static bool ebt_zlib_header(const uint8_t *p)
{
    return p[0] == 0x78U && !(p[1] & 0x20U) && ((((uint32_t)p[0] << 8) | p[1]) % 31U) == 0;
}
/* Inflate a whole zlib stream whose plain size is not recorded: grow only
 * when the decoder reports its output limit; the Adler-32 trailer must match. */
static bool ebt_inflate(ac_blob *b, const uint8_t *in, uint32_t n, uint8_t **out, uint32_t *out_n)
{
    uint32_t capacity = n < 2048U ? 4096U : n * 2U;
    if (n < 6U || !ebt_zlib_header(in) || !xx_zlib_stream_header_is_valid(in, n)) return false;
    for (;;) {
        size_t written = 0;
        xx_deflate_decode_status status = XX_DEFLATE_DECODE_BAD_DATA;
        uint8_t *buffer = ac_alloc(b, capacity);
        if (!buffer) return false;
        if (xx_zlib_stream_decode_memory_ex(in, n, buffer, capacity, &written, &status)) {
            if (!xx_zlib_stream_trailer_matches(in, n, buffer, written)) {
                ac_release(b, buffer, capacity);
                return false;
            }
            *out = buffer;
            *out_n = (uint32_t)written;
            return true;
        }
        ac_release(b, buffer, capacity);
        if (status != XX_DEFLATE_DECODE_LIMIT || capacity >= EBT_MAX_PLAIN / 2U || !ac_poll(b)) return false;
        capacity *= 2U;
    }
}
/* Length of the SWF header up to the first tag: 8 bytes, the RECT, the frame
 * rate and the frame count. */
static uint32_t ebt_swf_tags_at(const uint8_t *p, uint32_t n)
{
    uint32_t bits, at;
    if (n < 9U || p[0] != 'F' || p[1] != 'W' || p[2] != 'S') return 0;
    bits = 5U + 4U * (p[8] >> 3);
    at = 8U + (bits + 7U) / 8U + 4U;
    return at <= n ? at : 0;
}
/* A page starts with a DefineSprite tag (code 39) in the long form. */
static bool ebt_is_page_plain(const uint8_t *p, uint32_t n)
{
    uint32_t length;
    if (n < 10U || p[0] != 0xFFU || p[1] != 0x09U) return false;
    length = xx_data_get_u32(p + 2, 4, 0, false);
    return length >= 4U && length <= n - 6U;
}
/* "<directory of path>/<leaf>", or NULL. */
static char *ebt_sibling(const char *path, const char *leaf)
{
    size_t i, directory = 0;
    char *result;
    for (i = 0; path[i]; ++i)
        if (path[i] == '/' || path[i] == '\\') directory = i + 1U;
    result = (char *)xx_mem_alloc(directory + strlen(leaf) + 1U);
    if (!result) return NULL;
    memcpy(result, path, directory);
    memcpy(result + directory, leaf, strlen(leaf) + 1U);
    return result;
}
/* The leaf name of path without its extension, as a member name stem. */
static void ebt_stem(const char *path, const char *fallback, char *out, size_t capacity)
{
    const char *leaf = path, *dot = NULL, *c;
    size_t n;
    if (!path) {
        xx_rt_snprintf(out, capacity, "%s", fallback);
        return;
    }
    for (c = path; *c; ++c)
        if (*c == '/' || *c == '\\') leaf = c + 1;
    for (c = leaf; *c; ++c)
        if (*c == '.') dot = c;
    n = dot && dot != leaf ? (size_t)(dot - leaf) : strlen(leaf);
    if (!n || n >= capacity) {
        xx_rt_snprintf(out, capacity, "%s", fallback);
        return;
    }
    memcpy(out, leaf, n);
    out[n] = 0;
}
/* The inflated SWF header of the h.ebt beside the page, or false. */
static bool ebt_sibling_header(Abstractformat *f, ac_blob *b, uint8_t **out, uint32_t *out_n)
{
    static const char *const leaves[] = {"h.ebt", "H.EBT", "H.ebt"};
    const char *path = f->device ? xx_io_source_path(f->device) : NULL;
    size_t k;
    if (!path) return false;
    for (k = 0; k < sizeof(leaves) / sizeof(leaves[0]); ++k) {
        char *name = ebt_sibling(path, leaves[k]);
        xx_io_device *d = name ? xx_io_file_open(name, "rb") : NULL;
        int64_t size = d ? xx_io_total_size(d) : -1;
        uint8_t *raw = NULL;
        bool ok = false;
        xx_mem_free(name);
        if (!d) continue;
        if (size > (int64_t)EBT_HEADER_PREFIX && size <= (int64_t)AC_MAX_BYTES && (raw = ac_alloc(b, (uint32_t)size)) != NULL &&
            xx_io_read_at(d, 0, raw, (size_t)size) && ebt_is_header(raw, (uint32_t)size) &&
            ebt_inflate(b, raw + EBT_HEADER_PREFIX, (uint32_t)size - EBT_HEADER_PREFIX, out, out_n)) {
            ok = ebt_swf_tags_at(*out, *out_n) != 0;
            if (!ok) ac_release(b, *out, *out_n);
        }
        if (raw) ac_release(b, raw, (uint32_t)size);
        xx_io_close(d);
        if (ok) return true;
    }
    return false;
}
static void ebt_put_u32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}
static bool ebt_emit(Abstractformat *f, pm_stream *s, ac_blob *b, const char *name, uint8_t *p, uint32_t n, uint32_t packed)
{
    pm_member *m;
    if (!ac_memory(f, s, b, "member", p, n, packed, 8U)) return false;
    m = &s->items[s->count - 1U];
    m->display_name = xx_str_dup(name);
    if (!m->display_name) return false;
    xx_rt_snprintf(m->name, sizeof(m->name), "%s", name);
    return true;
}
static bool ebt_parse(Abstractformat *f, pm_stream *s, ac_blob *b)
{
    const char *path = f->device ? xx_io_source_path(f->device) : NULL;
    char stem[256], name[300];
    uint8_t *plain = NULL, *head = NULL, *swf;
    uint32_t plain_n = 0, head_n = 0, total;
    if (ebt_is_header(b->p, b->n)) {
        /* The header: a SWF without its End tag. */
        uint32_t tags;
        if (!ebt_inflate(b, b->p + EBT_HEADER_PREFIX, b->n - EBT_HEADER_PREFIX, &plain, &plain_n)) return ac_error(b, "EBT header does not inflate");
        tags = ebt_swf_tags_at(plain, plain_n);
        if (!tags || plain_n > EBT_MAX_PLAIN || !(swf = ac_alloc(b, plain_n + 2U))) {
            ac_release(b, plain, plain_n);
            return ac_error(b, "EBT header is not a SWF header");
        }
        memcpy(swf, plain, plain_n);
        swf[plain_n] = 0;
        swf[plain_n + 1U] = 0;
        ebt_put_u32(swf + 4, plain_n + 2U);
        ac_release(b, plain, plain_n);
        ebt_stem(path, "h", stem, sizeof(stem));
        xx_rt_snprintf(name, sizeof(name), "%s.swf", stem);
        return ebt_emit(f, s, b, name, swf, plain_n + 2U, b->n);
    }
    if (b->n < EBT_PAGE_PREFIX + 6U || !ebt_zlib_header(b->p + EBT_PAGE_PREFIX)) return false;
    if (!ebt_inflate(b, b->p + EBT_PAGE_PREFIX, b->n - EBT_PAGE_PREFIX, &plain, &plain_n)) return false;
    if (!ebt_is_page_plain(plain, plain_n)) {
        ac_release(b, plain, plain_n);
        return false;
    }
    ebt_stem(path, "page", stem, sizeof(stem));
    if (!ebt_sibling_header(f, b, &head, &head_n)) {
        xx_legacy_archive_info *r = (xx_legacy_archive_info *)f;
        r->note = "h.ebt (the SWF header with the fonts) is not beside the page: the raw SWF tags are given";
        xx_rt_snprintf(name, sizeof(name), "%s.swftags", stem);
        return ebt_emit(f, s, b, name, plain, plain_n, b->n);
    }
    /* header + page + ShowFrame + End, one frame. */
    total = head_n + plain_n + 4U;
    if (head_n > EBT_MAX_PLAIN || plain_n > EBT_MAX_PLAIN - head_n || !(swf = ac_alloc(b, total))) {
        ac_release(b, head, head_n);
        ac_release(b, plain, plain_n);
        return false;
    }
    memcpy(swf, head, head_n);
    memcpy(swf + head_n, plain, plain_n);
    swf[head_n + plain_n] = 0x40U;
    swf[head_n + plain_n + 1U] = 0;
    swf[head_n + plain_n + 2U] = 0;
    swf[head_n + plain_n + 3U] = 0;
    ebt_put_u32(swf + 4, total);
    {
        uint32_t count_at = ebt_swf_tags_at(head, head_n) - 2U;
        swf[count_at] = 1U;
        swf[count_at + 1U] = 0;
    }
    ac_release(b, head, head_n);
    ac_release(b, plain, plain_n);
    xx_rt_snprintf(name, sizeof(name), "%s.swf", stem);
    return ebt_emit(f, s, b, name, swf, total, b->n);
}
AC_PARSE(ebt_parse)
AC_DEFINE(ebt, XX_FILE_TYPE_EBT, "ebt")
