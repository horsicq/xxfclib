/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * myBase / WinNyfLauncher database (.nyf; wjjsoft "SSG" structured storage).
 * Layout, all little-endian (found from samples; no public description):
 *
 *   header, 0x80 bytes
 *     +00  "uT1" 01 01
 *     +05  u32 data offset (0x80)
 *     +09  u32 index offset (= data offset + data length)
 *     +0D  u32 file size
 *     +22  u32 block count      +26  u32 data length
 *     +2A  u32 bytes in free blocks
 *     +2E  u32 folders (without the root)   +32  u32 files
 *   data area: the streams, as fragments
 *   index
 *     E0 "T1" 01, u8 01, u32 next block id, u32 block count
 *     block[count], 26 bytes: u8 1, u8 free, u32 start, u32 end (file
 *       offsets), u32 previous id, u32 id, u32 next id (FFFFFFFF = none), u32 0
 *     E0 "T1" 01, then the root folder record:
 *       folder: 01 01, STR name, STR title, 8 bytes, FILETIME created,
 *               FILETIME modified, u32 n, u32[n], u32, u32 subfolders,
 *               folder[subfolders], u32 files, file[files]
 *       file:   01 01, STR name, STR title, u32 attributes, u32,
 *               FILETIME created, FILETIME modified, u32, u32 first block id,
 *               u32 size, u32 packing (0 = zlib, FFFFFFFF = stored), u32 9,
 *               u32 checksum
 *       STR:    u8 key, u32 length, bytes XOR key
 *     E0 "T1" 01
 *
 * A stream is the concatenation of its block chain. The checksum is Adler-32
 * with a zero start value over the stream as stored (the packed bytes). No
 * encrypted database was seen. A ".ssgindex" file is the same file with the
 * data area removed (the file size field still counts it): it holds names
 * only, so it is refused with a message.
 *
 * Members are named by the storage path under the root ("Organizer/data/0/
 * _~_~_notes.rtf"); the folder titles (the outline captions) are not used.
 */
#include "xxfclib/formats/archive/nyf/xx_nyf.h"
#include "../../xx_legacy_archive.h"
#include "xxfclib/algo/deflate/xx_deflate.h"
#include "xxfclib/strings/xx_string.h"
#include <string.h>

#define NYF_HEADER 0x80U
#define NYF_BLOCK 26U
#define NYF_MAX_DEPTH 64U
#define NYF_MAX_PATH 1024U
#define NYF_NONE 0xFFFFFFFFU

typedef struct nyf_block {
    uint32_t id, start, end, next;
    bool free;
} nyf_block;
typedef struct nyf_state {
    Abstractformat *f;
    pm_stream *s;
    ac_blob *b;
    nyf_block *blocks;
    uint32_t count, at, budget;
    char path[NYF_MAX_PATH];
} nyf_state;

static uint32_t nyf_u32(const ac_blob *b, uint32_t at)
{
    return xx_data_get_u32(b->p + at, 4, 0, false);
}
static bool nyf_magic(const ac_blob *b, uint32_t at)
{
    return ac_span(b, at, 4U) && b->p[at] == 0xE0U && b->p[at + 1U] == 'T' && b->p[at + 2U] == '1' && b->p[at + 3U] == 1U;
}
static bool nyf_take_u32(nyf_state *st, uint32_t *v)
{
    if (!ac_span(st->b, st->at, 4U)) return false;
    *v = nyf_u32(st->b, st->at);
    st->at += 4U;
    return true;
}
static bool nyf_skip(nyf_state *st, uint32_t n)
{
    if (!ac_span(st->b, st->at, n)) return false;
    st->at += n;
    return true;
}
static bool nyf_tag(nyf_state *st)
{
    if (!ac_span(st->b, st->at, 2U) || st->b->p[st->at] != 1U || st->b->p[st->at + 1U] != 1U) return false;
    st->at += 2U;
    return true;
}
/* STR: the key, the length and the masked bytes. *text points into the blob. */
static bool nyf_string(nyf_state *st, const uint8_t **text, uint32_t *length, uint8_t *key)
{
    uint32_t n;
    if (!ac_span(st->b, st->at, 5U)) return false;
    *key = st->b->p[st->at];
    n = nyf_u32(st->b, st->at + 1U);
    if (n > 0x10000U || !ac_span(st->b, st->at + 5U, n)) return false;
    *text = st->b->p + st->at + 5U;
    *length = n;
    st->at += 5U + n;
    return true;
}
static bool nyf_utf8_ok(const uint8_t *p, uint32_t n)
{
    uint32_t i = 0, k, more;
    while (i < n) {
        uint8_t c = p[i++];
        if (c < 0x80U) continue;
        if (c >= 0xC2U && c <= 0xDFU) more = 1U;
        else if (c >= 0xE0U && c <= 0xEFU) more = 2U;
        else if (c >= 0xF0U && c <= 0xF4U) more = 3U;
        else return false;
        if (more > n - i) return false;
        for (k = 0; k < more; ++k)
            if ((p[i++] & 0xC0U) != 0x80U) return false;
    }
    return true;
}
/* Append "/name" to the path; bytes above 0x7F that are not UTF-8 are taken
 * as Latin-1, control characters and separators become '_'. */
static bool nyf_push(nyf_state *st, uint32_t base, const uint8_t *text, uint32_t n, uint8_t key, uint32_t *end)
{
    uint32_t i, at = base;
    bool utf8;
    uint8_t plain[256];
    if (!n || n > sizeof(plain)) return false;
    for (i = 0; i < n; ++i) plain[i] = (uint8_t)(text[i] ^ key);
    utf8 = nyf_utf8_ok(plain, n);
    if (at) {
        if (at + 1U >= NYF_MAX_PATH) return false;
        st->path[at++] = '/';
    }
    for (i = 0; i < n; ++i) {
        uint8_t c = plain[i];
        if (at + 3U >= NYF_MAX_PATH) return false;
        if (c < 32U || c == 127U || c == '/' || c == '\\' || c == ':') c = '_';
        if (c < 0x80U || utf8) st->path[at++] = (char)c;
        else {
            st->path[at++] = (char)(0xC0U | (c >> 6));
            st->path[at++] = (char)(0x80U | (c & 0x3FU));
        }
    }
    if (n <= 2U && plain[0] == '.' && plain[n - 1U] == '.') st->path[at - 1U] = '_';
    st->path[at] = 0;
    *end = at;
    return true;
}
static const nyf_block *nyf_find(const nyf_state *st, uint32_t id)
{
    uint32_t lo = 0, hi = st->count;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2U;
        if (st->blocks[mid].id < id) lo = mid + 1U;
        else hi = mid;
    }
    return lo < st->count && st->blocks[lo].id == id ? &st->blocks[lo] : NULL;
}
static void nyf_sort(nyf_block *v, uint32_t n)
{
    uint32_t gap, i, j;
    for (gap = n / 2U; gap; gap /= 2U)
        for (i = gap; i < n; ++i) {
            nyf_block t = v[i];
            for (j = i; j >= gap && v[j - gap].id > t.id; j -= gap) v[j] = v[j - gap];
            v[j] = t;
        }
}
/* One file: join the chain, check the stored checksum, unpack. */
static bool nyf_file(nyf_state *st, uint32_t id, uint32_t size, uint32_t packing, uint32_t sum)
{
    ac_blob *b = st->b;
    const nyf_block *k;
    uint32_t total = 0, steps = 0, at = 0, a = 0, c = 0, i, cur;
    uint8_t *raw, *plain;
    pm_member *m;
    if (packing && packing != NYF_NONE) return ac_error(b, "NYF: unknown packing");
    for (cur = id; cur != NYF_NONE; cur = k->next) {
        k = nyf_find(st, cur);
        if (!k || k->free || ++steps > st->count || k->end - k->start > AC_MAX_BYTES - total) return ac_error(b, "NYF: broken block chain");
        total += k->end - k->start;
    }
    if (total > st->budget) return ac_error(b, "NYF: streams overlap");
    st->budget -= total;
    if (!(raw = ac_alloc(b, total))) return false;
    for (cur = id; cur != NYF_NONE; cur = k->next) {
        k = nyf_find(st, cur);
        memcpy(raw + at, b->p + k->start, k->end - k->start);
        at += k->end - k->start;
    }
    for (i = 0; i < total; ++i) {
        a += raw[i];
        if (a >= 65521U) a -= 65521U;
        c += a;
        if (c >= 65521U) c -= 65521U;
    }
    if (((c << 16) | a) != sum) {
        ac_release(b, raw, total);
        return ac_error(b, "NYF: stream checksum mismatch");
    }
    if (packing == NYF_NONE) {
        if (size != total) {
            ac_release(b, raw, total);
            return ac_error(b, "NYF: stored size mismatch");
        }
        plain = raw;
    } else {
        size_t written = 0;
        xx_deflate_decode_status status = XX_DEFLATE_DECODE_BAD_DATA;
        if (!(plain = ac_alloc(b, size))) {
            ac_release(b, raw, total);
            return false;
        }
        if (!xx_zlib_stream_decode_memory_ex(raw, total, plain, size, &written, &status) || written != size ||
            !xx_zlib_stream_trailer_matches(raw, total, plain, written)) {
            ac_release(b, raw, total);
            ac_release(b, plain, size);
            return ac_error(b, "NYF: stream does not inflate");
        }
        ac_release(b, raw, total);
    }
    if (!ac_memory(st->f, st->s, b, "member", plain, size, total, packing == NYF_NONE ? 0U : 8U)) return false;
    m = &st->s->items[st->s->count - 1U];
    m->display_name = xx_str_dup(st->path);
    if (!m->display_name) return false;
    xx_rt_snprintf(m->name, sizeof(m->name), "%s", st->path);
    return true;
}
static bool nyf_folder(nyf_state *st, uint32_t base, uint32_t depth)
{
    const uint8_t *text;
    uint32_t n, i, extra, unused, subfolders, files, end = base;
    uint8_t key;
    if (depth > NYF_MAX_DEPTH || !ac_poll(st->b) || !nyf_tag(st) || !nyf_string(st, &text, &n, &key)) return false;
    if (depth && !nyf_push(st, base, text, n, key, &end)) return false;
    if (!nyf_string(st, &text, &n, &key) || !nyf_skip(st, 24U) || !nyf_take_u32(st, &extra) || extra > 4096U || !nyf_skip(st, extra * 4U) ||
        !nyf_take_u32(st, &unused) || !nyf_take_u32(st, &subfolders))
        return false;
    for (i = 0; i < subfolders; ++i)
        if (!nyf_folder(st, end, depth + 1U)) return false;
    if (!nyf_take_u32(st, &files)) return false;
    for (i = 0; i < files; ++i) {
        uint32_t file_end, id, size, packing, sum;
        if (!ac_poll(st->b) || !nyf_tag(st) || !nyf_string(st, &text, &n, &key) || !nyf_push(st, end, text, n, key, &file_end)) return false;
        if (!nyf_string(st, &text, &n, &key) || !ac_span(st->b, st->at, 48U)) return false;
        id = nyf_u32(st->b, st->at + 28U);
        size = nyf_u32(st->b, st->at + 32U);
        packing = nyf_u32(st->b, st->at + 36U);
        sum = nyf_u32(st->b, st->at + 44U);
        st->at += 48U;
        if (!nyf_file(st, id, size, packing, sum)) return false;
    }
    st->path[end] = 0;
    return true;
}
static bool nyf_parse(Abstractformat *f, pm_stream *s, ac_blob *b)
{
    nyf_state *st;
    uint32_t data_at, index_at, file_size, data_n, count, i, at;
    bool ok = false;
    if (b->n < NYF_HEADER + 21U || b->p[0] != 'u' || b->p[1] != 'T' || b->p[2] != '1' || b->p[3] != 1U) return false;
    data_at = nyf_u32(b, 5U);
    index_at = nyf_u32(b, 9U);
    file_size = nyf_u32(b, 13U);
    count = nyf_u32(b, 0x22U);
    data_n = nyf_u32(b, 0x26U);
    if (data_at != NYF_HEADER || index_at < data_at || index_at - data_at != data_n || file_size < index_at) return false;
    if (file_size != b->n) {
        if (file_size - data_n == b->n && nyf_magic(b, NYF_HEADER)) return ac_error(b, "NYF index without its data area (.ssgindex): names only, nothing to extract");
        return false;
    }
    if (!nyf_magic(b, index_at) || !ac_span(b, index_at, 13U) || nyf_u32(b, index_at + 9U) != count || count > (b->n - index_at - 13U) / NYF_BLOCK) return false;
    if (b->used > b->limit || sizeof(*st) + (uint64_t)count * sizeof(nyf_block) > b->limit - b->used) return ac_error(b, "archive memory limit exceeded");
    st = (nyf_state *)xx_mem_alloc(sizeof(*st));
    if (!st) return false;
    xx_mem_zero(st, sizeof(*st));
    st->blocks = (nyf_block *)xx_mem_alloc((size_t)(count ? count : 1U) * sizeof(nyf_block));
    if (!st->blocks) goto done;
    st->f = f;
    st->s = s;
    st->b = b;
    st->count = count;
    st->budget = data_n;
    at = index_at + 13U;
    for (i = 0; i < count; ++i, at += NYF_BLOCK) {
        nyf_block *k = &st->blocks[i];
        k->free = b->p[at + 1U] != 0;
        k->start = nyf_u32(b, at + 2U);
        k->end = nyf_u32(b, at + 6U);
        k->id = nyf_u32(b, at + 14U);
        k->next = nyf_u32(b, at + 18U);
        if (k->start < data_at || k->end < k->start || k->end > index_at) goto done;
    }
    nyf_sort(st->blocks, count);
    if (!nyf_magic(b, at)) goto done;
    st->at = at + 4U;
    ok = nyf_folder(st, 0, 0) && nyf_magic(b, st->at) && s->count != 0;
done:
    xx_mem_free(st->blocks);
    xx_mem_free(st);
    return ok;
}
AC_PARSE(nyf_parse)
AC_DEFINE(nyf, XX_FILE_TYPE_NYF, "nyf")
