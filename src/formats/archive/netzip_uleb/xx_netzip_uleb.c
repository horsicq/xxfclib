/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Netzip "XZipSFX" self-extractors with a ULEB106 solid archive (NetZIP
 * Classic; the stub says "Netzip Win 95/98/NT XZipSFX", "Melting %s",
 * "defrosting blocks"). Layout, recovered from the stub's own extractor:
 *
 *   PE stub, then at the end of the last section
 *     "Win_Sfx_For_Windows_95_98_NT_(0xA001B2X3AAE660KKL567BABE)" (57 bytes)
 *     u32 len1, u32 len2, u32, u8 flags (0x30: keep the stored folders), 3 bytes
 *     char[len1] target folder, char[len2] command to run
 *   header, 36 bytes: "ULEB106\0", u32, u32 0x6A, u8 0, u8 0xFA, ...,
 *     +0x1E u8: bits 2..3 solid mode, bits 4..7 level; +0x20 CRC-32 of the
 *     first 32 bytes
 *   directory: u32 files, u16 low half of the CRC-32 of the packed bytes,
 *     u32 packed size, packed bytes = order-1 splay-tree prefix code
 *     (256 trees of 256 leaves, bits LSB first, the tree is chosen by the
 *     previous byte). Record: u32 time_t, u32 size, u8 name length,
 *     u8 attributes, 6 bytes, name (the packer's temporary path; the part
 *     after "TemporaryPathForXZIP\" is the member path)
 *   blocks until one is marked last, each
 *     10 bytes: b0 bits 0..4 = used bits of the last flag byte (+9 in the
 *       last block), b0 bit 5/6/7 and b1 bit 0/1 = "range coded" for the
 *       five streams, +6 u32 CRC-32 chain over the decoded streams
 *     five streams (flags, literals, lengths, distance high bytes, distance
 *       middle bytes), each u32 count, u32 stored size (<= 0xE3E8), bytes
 *     distance low bits: (level - 1) bits per match, MSB first in 16-bit
 *       big-endian words (absent for level 1)
 *   One LZ77 stream over all files in directory order: a flag bit of 1 is
 *   a literal, 0 a match of length byte + 4 (0xFF: u16 follows) from
 *   position - distance - 1 in a window of 32 KiB << level.
 *   The range coder is carry-less, 25 bits, with adaptive frequency tables:
 *   one class symbol (16 symbols, increment 12), then for classes 2..12 a
 *   second symbol that selects the byte inside the class.
 *
 * Everything is decoded at open time; every block CRC must match, the
 * stream must give exactly the bytes the directory declares.
 */
#include "xxfclib/formats/archive/netzip_uleb/xx_netzip_uleb.h"
#include "../../xx_legacy_archive.h"
#include "xxfclib/algo/crc/xx_crc.h"
#include "xxfclib/codepages/xx_codepage.h"
#include "xxfclib/strings/xx_string.h"
#include <string.h>

#define NU_MARK_SIZE 57U
#define NU_SFX_RECORD 16U
#define NU_SFX_TEXT_MAX 0x30CU
#define NU_HEADER 0x24U
#define NU_SCAN 0x3D2A7U
#define NU_STREAM_MAX 0x10000U
#define NU_PACKED_MAX 0xE3E8U
#define NU_DIR_RECORD 16U
#define NU_DIR_ROOM 0x114U
#define NU_MIN_MATCH 4U
#define NU_PATH_MAX 1024U
#define NU_RANGE_SLACK 8U
#define NU_METHOD 0x554CU

static const char nu_mark[NU_MARK_SIZE + 1U] = "Win_Sfx_For_Windows_95_98_NT_(0xA001B2X3AAE660KKL567BABE)";
static const char nu_temp[] = "TemporaryPathForXZIP\\";

/* End of the PE sections from the first bytes of the file. */
static bool nu_overlay(const uint8_t *p, uint32_t n, uint64_t total, uint32_t *overlay)
{
    uint32_t nt, sections, table, i;
    uint64_t end = 0;
    if (n < 0x40U || p[0] != 'M' || p[1] != 'Z') return false;
    nt = xx_data_get_u32(p + 0x3CU, 4, 0, false);
    if (nt < 0x40U || nt > n - 24U || n - nt < 24U || memcmp(p + nt, "PE\0\0", 4)) return false;
    sections = xx_data_get_u16(p + nt + 6U, 2, 0, false);
    table = nt + 24U + xx_data_get_u16(p + nt + 20U, 2, 0, false);
    if (!sections || sections > 96U || table > n || sections * 40U > n - table) return false;
    for (i = 0; i < sections; ++i) {
        uint64_t raw = xx_data_get_u32(p + table + i * 40U + 16U, 4, 0, false), at = xx_data_get_u32(p + table + i * 40U + 20U, 4, 0, false);
        if (raw && at + raw > end) end = at + raw;
    }
    if (!end || end >= total || end > UINT32_MAX) return false;
    *overlay = (uint32_t)end;
    return true;
}

/* The 36-byte archive header. */
static bool nu_header(const uint8_t *h)
{
    return !memcmp(h, "ULEB1", 5U) && h[7] == 0 && h[0x11] == 0xFAU && xx_crc32_calc(0, h, 0x20U) == xx_data_get_u32(h + 0x20U, 4, 0, false);
}

/* Offset of the archive header behind the marker at "at"; 0 when the SFX
 * record does not lead to one. */
static uint32_t nu_after_marker(const uint8_t *p, uint32_t n, uint32_t at, uint8_t *flags)
{
    uint32_t l1, l2, h;
    if (at > n || n - at < NU_MARK_SIZE + NU_SFX_RECORD + NU_HEADER || memcmp(p + at, nu_mark, NU_MARK_SIZE)) return 0;
    at += NU_MARK_SIZE;
    l1 = xx_data_get_u32(p + at, 4, 0, false);
    l2 = xx_data_get_u32(p + at + 4U, 4, 0, false);
    if (l1 > NU_SFX_TEXT_MAX || l2 > NU_SFX_TEXT_MAX) return 0;
    h = at + NU_SFX_RECORD + l1 + l2;
    if (h > n || n - h < NU_HEADER || !nu_header(p + h)) return 0;
    *flags = p[at + 12U];
    return h;
}

static uint32_t nu_locate(const uint8_t *p, uint32_t n, uint8_t *flags)
{
    uint32_t overlay, h, i, seen = 0, limit;
    if (nu_overlay(p, n < 4096U ? n : 4096U, n, &overlay) && (h = nu_after_marker(p, n, overlay, flags)) != 0) return h;
    /* The stub itself takes the second copy of the marker (the first one is
     * its own constant) in the leading NU_SCAN bytes. */
    limit = n < NU_SCAN ? n : NU_SCAN;
    for (i = 0x40U; i + NU_MARK_SIZE <= limit; ++i) {
        if (p[i] != 'W' || memcmp(p + i, nu_mark, NU_MARK_SIZE)) continue;
        if (++seen == 2U) return nu_after_marker(p, n, i, flags);
        i += NU_MARK_SIZE - 1U;
    }
    return 0;
}

/* ---- directory: order-1 splay-tree prefix code ---- */
typedef struct nu_splay {
    uint16_t left[512], right[512], up[512];
} nu_splay;

static void nu_splay_init(nu_splay *t)
{
    unsigned k, j;
    for (k = 0; k < 256U; ++k) {
        xx_mem_zero(&t[k], sizeof(t[k]));
        for (j = 1U; j < 256U; ++j) {
            t[k].left[j] = (uint16_t)(2U * j);
            t[k].right[j] = (uint16_t)(2U * j + 1U);
        }
        for (j = 2U; j < 512U; ++j) t[k].up[j] = (uint16_t)(j >> 1U);
    }
}

/* Semi-splay of the leaf c toward the root (node 1). */
static void nu_splay_update(nu_splay *t, unsigned c)
{
    unsigned guard = 512U;
    while (c != 1U && guard--) {
        unsigned p = t->up[c], gp, uncle;
        if (p == 1U) break;
        gp = t->up[p];
        if (t->right[gp] == p) {
            uncle = t->left[gp];
            t->left[gp] = (uint16_t)c;
        } else {
            uncle = t->right[gp];
            t->right[gp] = (uint16_t)c;
        }
        if (t->left[p] == c) t->left[p] = (uint16_t)uncle;
        else t->right[p] = (uint16_t)uncle;
        t->up[uncle] = (uint16_t)p;
        t->up[c] = (uint16_t)gp;
        c = gp;
    }
}

static uint32_t nu_splay_decode(nu_splay *trees, const uint8_t *in, uint32_t n, uint8_t *out, uint32_t cap)
{
    nu_splay *t = &trees[0];
    unsigned cur = 1U;
    uint32_t i, at = 0;
    for (i = 0; i < n && at < cap; ++i) {
        unsigned b = in[i], k;
        for (k = 0; k < 8U && at < cap; ++k, b >>= 1U) {
            cur = (b & 1U) ? t->right[cur] : t->left[cur];
            if (cur >= 256U) {
                nu_splay_update(t, cur);
                out[at++] = (uint8_t)(cur - 256U);
                t = &trees[cur - 256U];
                cur = 1U;
            } else if (!cur) return 0;
        }
    }
    return at;
}

/* ---- streams: carry-less range coder with adaptive frequency tables ---- */
typedef struct nu_class {
    uint8_t symbols, increment, direct, value, base;
} nu_class;
/* Class k of the first symbol: a byte value, or a second table. Table j of
 * the coder has the alphabet and increment of row j + 1. */
static const nu_class nu_classes[14] = {{0, 0, 1, 0, 0},    {16, 12, 1, 1, 0},  {2, 4, 0, 0, 2},    {4, 4, 0, 0, 4},   {8, 4, 0, 0, 8},
                                        {32, 4, 0, 0, 16},  {32, 3, 0, 0, 48},  {32, 3, 0, 0, 64},  {32, 3, 0, 0, 96}, {32, 3, 0, 0, 128},
                                        {32, 2, 0, 0, 160}, {32, 2, 0, 0, 192}, {32, 2, 0, 0, 224}, {0, 0, 1, 255, 0}};
typedef struct nu_model {
    uint32_t symbols, total, increment;
    uint32_t freq[34];
} nu_model;
typedef struct nu_range {
    const uint8_t *p;
    uint32_t n, pos, over;
    uint32_t range, code;
    unsigned mask, byte;
    nu_model model[12];
} nu_range;

static uint32_t nu_range_bit(nu_range *r)
{
    r->mask >>= 1U;
    if (!r->mask) {
        if (r->pos < r->n) r->byte = r->p[r->pos++];
        else {
            r->byte = 0;
            ++r->over;
        }
        r->mask = 0x80U;
    }
    return (r->byte & r->mask) ? 1U : 0U;
}

static void nu_range_init(nu_range *r, const uint8_t *p, uint32_t n)
{
    unsigned j, i;
    xx_mem_zero(r, sizeof(*r));
    r->p = p;
    r->n = n;
    for (j = 0; j < 12U; ++j) {
        nu_model *m = &r->model[j];
        m->symbols = nu_classes[j + 1U].symbols;
        m->increment = nu_classes[j + 1U].increment;
        m->total = m->symbols * m->increment;
        for (i = 1U; i <= m->symbols; ++i) m->freq[i] = m->increment;
    }
    r->range = 0x2000000U;
    /* The top bit of the first byte is never used. */
    r->mask = 0x80U;
    if (n) r->byte = p[0];
    else r->over = 1U;
    r->pos = 1U;
    for (i = 0; i < 25U; ++i) r->code = (r->code << 1U) | nu_range_bit(r);
}

/* One symbol, 1-based; 0 on a damaged stream. */
static unsigned nu_range_symbol(nu_range *r, nu_model *m)
{
    uint32_t q, v, cum = 0, f, low;
    unsigned i = 0, j;
    if (!m->total || r->over > NU_RANGE_SLACK) return 0;
    q = r->range / m->total;
    if (!q) return 0;
    v = r->code / q;
    if (v > m->total - 1U) v = m->total - 1U;
    do {
        if (++i > m->symbols) return 0;
        cum += m->freq[i];
    } while (cum <= v);
    f = m->freq[i];
    low = cum - f;
    r->code -= low * q;
    if (cum < m->total) r->range = f * q;
    else r->range -= low * q;
    if (!r->range) return 0;
    while (r->range <= 0x1000000U) {
        r->range <<= 1U;
        r->code = (r->code << 1U) | nu_range_bit(r);
    }
    m->freq[i] += m->increment;
    m->total += m->increment;
    if (m->total > 1000U) {
        m->total = 0;
        for (j = 1U; j <= m->symbols; ++j) {
            m->freq[j] = (m->freq[j] + 1U) >> 1U;
            m->total += m->freq[j];
        }
    }
    return i;
}

static bool nu_range_decode(nu_range *r, const uint8_t *in, uint32_t n, uint8_t *out, uint32_t count)
{
    uint32_t i;
    nu_range_init(r, in, n);
    for (i = 0; i < count; ++i) {
        unsigned k = nu_range_symbol(r, &r->model[0]);
        if (!k || k > 14U) return false;
        --k;
        if (nu_classes[k].direct) out[i] = nu_classes[k].value;
        else {
            unsigned s = nu_range_symbol(r, &r->model[k - 1U]);
            if (!s) return false;
            out[i] = (uint8_t)(s + nu_classes[k].base - 1U);
        }
    }
    return r->over <= NU_RANGE_SLACK;
}

/* ---- archive ---- */
typedef struct nu_entry {
    uint32_t size, name_at;
    uint8_t name_size;
    uint8_t *data;
} nu_entry;
typedef struct nu_state {
    ac_blob *b;
    uint32_t pos;
    nu_entry *entries;
    uint32_t count, index, at;
    uint64_t left;
    uint8_t *window;
    uint32_t window_size, wpos, flushed;
    uint8_t *streams; /* 5 streams of NU_STREAM_MAX bytes, then the low words */
    uint32_t counts[5];
    nu_range *range;
    uint32_t crc;
} nu_state;

/* Decoded bytes into the members, in directory order. */
static bool nu_put(nu_state *st, const uint8_t *p, uint32_t n)
{
    while (n) {
        nu_entry *e;
        uint32_t take;
        while (st->index < st->count && st->at == st->entries[st->index].size) {
            ++st->index;
            st->at = 0;
        }
        if (st->index == st->count) return ac_error(st->b, "Netzip ULEB stream is longer than its directory");
        e = &st->entries[st->index];
        if (!e->data && !(e->data = ac_alloc(st->b, e->size))) return false;
        take = e->size - st->at;
        if (take > n) take = n;
        xx_rt_memcpy(e->data + st->at, p, take);
        st->at += take;
        p += take;
        n -= take;
    }
    return true;
}
static bool nu_flush(nu_state *st)
{
    bool ok = st->wpos == st->flushed || nu_put(st, st->window + st->flushed, st->wpos - st->flushed);
    if (st->wpos == st->window_size) st->wpos = 0;
    st->flushed = st->wpos;
    return ok;
}

/* One stream of a block into slot k; the CRC chain covers the decoded bytes
 * (the stored bytes of a stream that is not range coded). */
static bool nu_stream(nu_state *st, unsigned k, bool packed)
{
    const ac_blob *b = st->b;
    uint32_t count, size;
    uint8_t *out = st->streams + k * NU_STREAM_MAX;
    if (!ac_span(b, st->pos, 8U)) return false;
    count = xx_data_get_u32(b->p + st->pos, 4, 0, false);
    size = xx_data_get_u32(b->p + st->pos + 4U, 4, 0, false);
    st->pos += 8U;
    if (count > NU_STREAM_MAX || size > NU_PACKED_MAX || !ac_span(b, st->pos, size)) return false;
    if (packed) {
        if (!nu_range_decode(st->range, b->p + st->pos, size, out, count)) return false;
        st->crc = xx_crc32_calc(~st->crc, out, count);
    } else {
        if (count > size) return false;
        xx_rt_memcpy(out, b->p + st->pos, size);
        st->crc = xx_crc32_calc(~st->crc, out, size);
    }
    st->pos += size;
    st->counts[k] = count;
    return true;
}

/* The distance low bits: "bits" per match, MSB first in big-endian words;
 * a new word is fetched only while more matches follow. */
static bool nu_low_bits(nu_state *st, unsigned bits, uint32_t matches)
{
    const ac_blob *b = st->b;
    uint8_t *low = st->streams + 5U * NU_STREAM_MAX;
    uint32_t word, i;
    unsigned have = 16U;
    if (!ac_span(b, st->pos, 2U)) return false;
    word = xx_data_get_u16(b->p + st->pos, 2, 0, true);
    st->pos += 2U;
    for (i = 0; i < matches; ++i) {
        uint32_t v;
        if (have >= bits) {
            v = word >> (have - bits);
            if (have == bits && i + 1U < matches) {
                if (!ac_span(b, st->pos, 2U)) return false;
                word = xx_data_get_u16(b->p + st->pos, 2, 0, true);
                st->pos += 2U;
                have = 16U;
            } else {
                have -= bits;
                word &= (1U << have) - 1U;
            }
        } else {
            v = word;
            if (!ac_span(b, st->pos, 2U)) return false;
            word = xx_data_get_u16(b->p + st->pos, 2, 0, true);
            st->pos += 2U;
            v = ((v << (bits - have)) | (word >> (have + 16U - bits))) & 0xFFFFU;
            have += 16U - bits;
            word &= (1U << have) - 1U;
        }
        low[2U * i] = (uint8_t)v;
        low[2U * i + 1U] = (uint8_t)(v >> 8U);
    }
    st->crc = xx_crc32_calc(~st->crc, low, 2U * (size_t)matches);
    return true;
}

/* One block; *last is set by the block that ends the stream. */
static bool nu_block(nu_state *st, unsigned low_bits, bool *last)
{
    const ac_blob *b = st->b;
    const uint8_t *h, *flags = st->streams, *literals = st->streams + NU_STREAM_MAX, *lengths = st->streams + 2U * NU_STREAM_MAX;
    const uint8_t *high = st->streams + 3U * NU_STREAM_MAX, *middle = st->streams + 4U * NU_STREAM_MAX, *low = st->streams + 5U * NU_STREAM_MAX;
    uint32_t want, tail_bits, i, lit = 0, len = 0, match = 0, mask = st->window_size - 1U;
    if (!ac_poll(b) || !ac_span(b, st->pos, 10U)) return false;
    h = b->p + st->pos;
    st->pos += 10U;
    tail_bits = h[0] & 0x1FU;
    want = xx_data_get_u32(h + 6U, 4, 0, false);
    st->crc = UINT32_MAX;
    if (!nu_stream(st, 0, (h[0] & 0x20U) != 0) || !nu_stream(st, 1, (h[0] & 0x40U) != 0) || !nu_stream(st, 2, (h[0] & 0x80U) != 0) ||
        !nu_stream(st, 3, (h[1] & 1U) != 0) || !nu_stream(st, 4, (h[1] & 2U) != 0))
        return ac_error(st->b, "Netzip ULEB block does not decode");
    if (st->counts[4] < st->counts[3]) return ac_error(st->b, "Netzip ULEB block does not decode");
    if (low_bits > 8U) {
        if (!nu_low_bits(st, low_bits - 8U, st->counts[3])) return ac_error(st->b, "Netzip ULEB block does not decode");
    } else xx_mem_zero(st->streams + 5U * NU_STREAM_MAX, 2U * NU_STREAM_MAX);
    if (st->crc != want) return ac_error(st->b, "Netzip ULEB block CRC mismatch");
    if (tail_bits > 8U) {
        tail_bits -= 9U;
        *last = true;
    }
    if (tail_bits > 8U) return false;
    for (i = 0; i < st->counts[0]; ++i) {
        unsigned bits = i + 1U == st->counts[0] && tail_bits ? tail_bits : 8U, v = flags[i];
        if ((i & 255U) == 0 && !ac_poll(b)) return false;
        for (; bits; --bits, v >>= 1U) {
            if (v & 1U) {
                if (lit >= st->counts[1] || !st->left) return ac_error(st->b, "Netzip ULEB block is damaged");
                st->window[st->wpos++] = literals[lit++];
                --st->left;
                if (st->wpos == st->window_size && !nu_flush(st)) return false;
            } else {
                uint32_t distance, length, from;
                if (match >= st->counts[3] || len >= st->counts[2]) return ac_error(st->b, "Netzip ULEB block is damaged");
                distance = ((uint32_t)high[match] << low_bits) | ((uint32_t)middle[match] << (low_bits - 8U)) | low[2U * match];
                ++match;
                length = lengths[len++];
                if (length == 0xFFU) {
                    if (st->counts[2] - len < 2U) return ac_error(st->b, "Netzip ULEB block is damaged");
                    length = lengths[len] | ((uint32_t)lengths[len + 1U] << 8U);
                    len += 2U;
                }
                length += NU_MIN_MATCH;
                if (length > st->left) return ac_error(st->b, "Netzip ULEB stream is longer than its directory");
                st->left -= length;
                from = (st->wpos - distance - 1U) & mask;
                while (length--) {
                    st->window[st->wpos++] = st->window[from];
                    from = (from + 1U) & mask;
                    if (st->wpos == st->window_size && !nu_flush(st)) return false;
                }
            }
        }
    }
    return nu_flush(st);
}

/* Member path from the stored name: the part after the packer's temporary
 * folder when the SFX keeps folders, the file name otherwise. UTF-8 from
 * code page 1252; ".." becomes "_". */
static bool nu_path(const uint8_t *s, unsigned n, bool keep, char *out, size_t capacity)
{
    const xx_codepage *cp = xx_codepage_by_number(1252);
    unsigned i = 0, k, marker = (unsigned)sizeof(nu_temp) - 1U;
    size_t at = 0;
    if (!cp) return false;
    for (k = 0; k + marker <= n; ++k)
        if (!memcmp(s + k, nu_temp, marker)) {
            i = k + marker;
            break;
        }
    if (!keep)
        for (k = i; k < n; ++k)
            if (s[k] == '\\' || s[k] == '/') i = k + 1U;
    if (n - i >= 2U && s[i + 1U] == ':') i += 2U;
    while (i < n) {
        unsigned start;
        size_t used = 0, written = 0;
        while (i < n && (s[i] == '\\' || s[i] == '/')) ++i;
        start = i;
        while (i < n && s[i] != '\\' && s[i] != '/') {
            if (s[i] < 32U) return false;
            ++i;
        }
        if (i == start || (i - start == 1U && s[start] == '.')) continue;
        if (at + 2U >= capacity) return false;
        if (at) out[at++] = '/';
        if (i - start == 2U && s[start] == '.' && s[start + 1U] == '.') {
            out[at++] = '_';
            continue;
        }
        if (xx_codepage_to_utf8(cp, s + start, i - start, (unsigned char *)out + at, capacity - at - 1U, &used, &written) != XX_CODEPAGE_OK || used != i - start)
            return false;
        at += written;
    }
    out[at] = 0;
    return at != 0;
}

/* A name not used yet: "<stem> (N)<ext>". */
static bool nu_unique(pm_stream *s, char *name, size_t capacity)
{
    char base[NU_PATH_MAX];
    unsigned copy;
    for (copy = 2U; copy < 1000U; ++copy) {
        size_t i;
        bool taken = false;
        for (i = 0; i < s->count && !taken; ++i) {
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

static bool nu_decode(Abstractformat *f, pm_stream *s, nu_state *st, const uint8_t *dir, unsigned low_bits, bool keep)
{
    bool last = false;
    uint32_t i;
    while (!last)
        if (!nu_block(st, low_bits, &last)) return false;
    if (st->left) return ac_error(st->b, "Netzip ULEB stream is shorter than its directory");
    for (i = 0; i < st->count; ++i) {
        nu_entry *e = &st->entries[i];
        char path[NU_PATH_MAX];
        pm_member *m;
        uint8_t *data = e->data;
        if (!data && !(data = ac_alloc(st->b, 0))) return false;
        e->data = NULL;
        if (!nu_path(dir + e->name_at, e->name_size, keep, path, sizeof(path))) xx_rt_snprintf(path, sizeof(path), "file%05u.bin", (unsigned)i);
        if (!nu_unique(s, path, sizeof(path))) {
            ac_release(st->b, data, e->size);
            return false;
        }
        if (!ac_memory(f, s, st->b, "member", data, e->size, 0, NU_METHOD)) return false;
        m = &s->items[s->count - 1U];
        m->display_name = xx_str_dup(path);
        if (!m->display_name) return false;
        xx_rt_snprintf(m->name, sizeof(m->name), "%s", path);
    }
    return true;
}

static bool nu_parse(Abstractformat *f, pm_stream *s, ac_blob *b)
{
    nu_state st;
    nu_splay *trees = NULL;
    uint8_t *dir = NULL, flags = 0, mode;
    uint32_t h, files, packed, room = 0, got, at, i, tables;
    unsigned level;
    uint64_t total = 0;
    bool ok = false;
    xx_mem_zero(&st, sizeof(st));
    st.b = b;
    h = nu_locate(b->p, b->n, &flags);
    if (!h) return false;
    mode = b->p[h + 0x1EU];
    level = mode >> 4U;
    if (!(mode & 0x0CU)) return ac_error(b, "Netzip ULEB archive is not solid: unsupported");
    /* Level 0 would take 7 distance bits from the middle byte; the stub's
     * own arithmetic does not work for it. */
    if (level < 1U || level > 8U) return ac_error(b, "Netzip ULEB level is not supported");
    st.pos = h + NU_HEADER;
    if (!ac_span(b, st.pos, 10U)) return false;
    files = xx_data_get_u32(b->p + st.pos, 4, 0, false);
    packed = xx_data_get_u32(b->p + st.pos + 6U, 4, 0, false);
    if (!files || files > AC_MAX_MEMBERS || packed > files * NU_DIR_ROOM || !ac_span(b, st.pos + 10U, packed)) return false;
    if ((xx_crc32_calc(0, b->p + st.pos + 10U, packed) & 0xFFFFU) != xx_data_get_u16(b->p + st.pos + 4U, 2, 0, false))
        return ac_error(b, "Netzip ULEB directory CRC mismatch");
    room = files * NU_DIR_ROOM;
    tables = 256U * (uint32_t)sizeof(nu_splay);
    trees = (nu_splay *)ac_alloc(b, tables);
    dir = ac_alloc(b, room);
    st.entries = (nu_entry *)ac_alloc(b, files * (uint32_t)sizeof(nu_entry));
    if (!trees || !dir || !st.entries) goto done;
    xx_mem_zero(st.entries, files * sizeof(nu_entry));
    st.count = files;
    nu_splay_init(trees);
    got = nu_splay_decode(trees, b->p + st.pos + 10U, packed, dir, room);
    st.pos += 10U + packed;
    for (i = 0, at = 0; i < files; ++i) {
        nu_entry *e = &st.entries[i];
        if (got - at < NU_DIR_RECORD || !dir[at + 8U] || got - at - NU_DIR_RECORD < dir[at + 8U]) {
            ac_error(b, "Netzip ULEB directory is damaged");
            goto done;
        }
        e->size = xx_data_get_u32(dir + at + 4U, 4, 0, false);
        e->name_size = dir[at + 8U];
        e->name_at = at + NU_DIR_RECORD;
        if (e->size > AC_MAX_BYTES) {
            ac_error(b, "Netzip ULEB member exceeds archive memory limit");
            goto done;
        }
        total += e->size;
        at += NU_DIR_RECORD + e->name_size;
    }
    st.left = total;
    st.window_size = 0x8000U << level;
    st.window = ac_alloc(b, st.window_size);
    st.streams = ac_alloc(b, 7U * NU_STREAM_MAX);
    st.range = (nu_range *)ac_alloc(b, (uint32_t)sizeof(nu_range));
    if (!st.window || !st.streams || !st.range) goto done;
    xx_mem_zero(st.window, st.window_size);
    ok = nu_decode(f, s, &st, dir, 7U + level, (flags & 0x30U) != 0) && s->count != 0;
done:
    if (st.entries)
        for (i = 0; i < st.count; ++i) ac_release(b, st.entries[i].data, st.entries[i].size);
    ac_release(b, (uint8_t *)st.range, (uint32_t)sizeof(nu_range));
    ac_release(b, st.streams, 7U * NU_STREAM_MAX);
    ac_release(b, st.window, st.window_size);
    ac_release(b, (uint8_t *)st.entries, files * (uint32_t)sizeof(nu_entry));
    ac_release(b, dir, room);
    ac_release(b, (uint8_t *)trees, tables);
    return ok;
}

/* Detection over the device: the marker at the end of the PE sections, the
 * SFX record, and the archive header with its CRC-32. */
bool xx_netzip_uleb_is_valid_device(xx_io_device *device, int64_t base)
{
    uint8_t head[4096], record[NU_MARK_SIZE + NU_SFX_RECORD], header[NU_HEADER];
    int64_t total = device ? xx_io_total_size(device) : -1;
    uint32_t overlay, l1, l2, n;
    if (!device || base < 0 || total - base < (int64_t)(0x200U + sizeof(record) + NU_HEADER + 10U) || total - base > (int64_t)AC_MAX_BYTES) return false;
    n = (uint32_t)(total - base);
    if (!xx_io_read_at(device, base, head, sizeof(head) < n ? sizeof(head) : n) || !nu_overlay(head, sizeof(head) < n ? (uint32_t)sizeof(head) : n, n, &overlay)) return false;
    if (n - overlay < sizeof(record) + NU_HEADER || !xx_io_read_at(device, base + overlay, record, sizeof(record)) || memcmp(record, nu_mark, NU_MARK_SIZE)) return false;
    l1 = xx_data_get_u32(record + NU_MARK_SIZE, 4, 0, false);
    l2 = xx_data_get_u32(record + NU_MARK_SIZE + 4U, 4, 0, false);
    if (l1 > NU_SFX_TEXT_MAX || l2 > NU_SFX_TEXT_MAX || n - overlay - sizeof(record) - NU_HEADER < l1 + l2) return false;
    return xx_io_read_at(device, base + overlay + sizeof(record) + l1 + l2, header, sizeof(header)) && nu_header(header);
}

AC_PARSE(nu_parse)
AC_DEFINE(netzip_uleb, XX_FILE_TYPE_NETZIP_ULEB, "exe")
