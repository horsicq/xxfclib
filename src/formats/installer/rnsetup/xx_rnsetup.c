/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * RNSetup 6.0 (RealNetworks installer: RealPlayer 7/8, RealJukebox).
 *
 * The PE resource BINARY/ARCHIVE holds:
 *
 *   ".rzt"  u32be directory bytes, u32be count,
 *           count x { u8 length, name, u32be size },
 *           u32be script bytes, script text (PRODUCT / COMPONENT lines),
 *   then one or more streams:
 *           FE 49 <level>  { 01, u32le n, [u32le index, chunks] } ...  <byte != 01>
 *
 * A block of n < 512 bytes is stored. Any other block is n sorted bytes
 * (Burrows-Wheeler; `index` is the start row) written as (byte, run) events
 * by a range coder (32-bit, carry in a 7-bit shifted byte) whose bytes come
 * in chunks: u16le length, bit 15 marks the last chunk of the block.
 * The event model:
 *   - a ring of the last 32 events. An event is coded as one of three kinds
 *     (weights: 6 for each of the last six events, 1 for the older ones);
 *   - kind 0: a byte still in the ring, by the ring weights (run class of the
 *     last six events, 1 for the older ones);
 *   - kind 1: a byte in the move-to-front list of bytes that left the ring
 *     (4096 slots), by a 16-symbol adaptive model of its position;
 *   - kind 2: any other byte, by an order-0 Fenwick-tree model from which the
 *     ring bytes and the first 16 list bytes are excluded;
 *   - the run: adaptive 7-symbol model (chosen by the run class of the same
 *     byte's previous event when it was in the ring), then raw bits.
 * The unsorted bytes pass a run-length layer (A7 00 = one A7, A7 k = the
 * previous byte k more times) and form a tar-like stream: a 512-byte ustar
 * header, then the file bytes with no padding. An empty entry that is not in
 * the directory ("rnempty0", with a tag in the header's prefix field that the
 * checksum does not cover) marks a group and is not a member. Header checksums, and the
 * names and sizes of the ".rzt" directory, authenticate the result.
 *
 * Facts recovered from the installer stub; no third-party code is used.
 */
#include "xxfclib/formats/installer/rnsetup/xx_rnsetup.h"
#include "../../xx_legacy_archive.h"
#include "xxfclib/io/xx_io.h"
#include "xxfclib/codepages/xx_codepage.h"
#include "xxfclib/strings/xx_string.h"
#include <string.h>

#define RN_MAX_BLOCK (16U * 1024U * 1024U - 1U)
#define RN_RING 32U
#define RN_LIST 4096U
#define RN_FREE 0xFFFFU
#define RN_FULL 0xFFU   /* byte is coded by the order-0 model */
#define RN_LISTED 0xFEU /* byte is a validated list entry */
#define RN_FLAG 0x8000U /* order-0 frequency: excluded */
#define RN_F_MAX 0x2800

/* ---- container ---------------------------------------------------------- */

typedef struct rn_image {
    xx_io_device *device;
    int64_t base;
    const uint8_t *memory;
    uint64_t size;
    uint8_t sections[96U * 40U];
    unsigned count;
    uint32_t resource, resource_size;
} rn_image;

static uint32_t rn_le32(const uint8_t *p) { return xx_data_get_u32(p, 4, 0, false); }
static uint16_t rn_le16(const uint8_t *p) { return xx_data_get_u16(p, 2, 0, false); }
static uint32_t rn_be32(const uint8_t *p) { return xx_data_get_u32(p, 4, 0, true); }

static bool rn_read(rn_image *v, uint64_t at, void *p, size_t n)
{
    if (at > v->size || n > v->size - at) return false;
    if (v->memory) {
        memcpy(p, v->memory + (size_t)at, n);
        return true;
    }
    return at <= (uint64_t)INT64_MAX - (uint64_t)v->base && xx_io_read_at(v->device, v->base + (int64_t)at, p, n);
}
static bool rn_rva(rn_image *v, uint32_t rva, uint32_t n, uint32_t *out)
{
    unsigned i;
    for (i = 0; i < v->count; ++i) {
        const uint8_t *s = v->sections + i * 40U;
        uint32_t va = rn_le32(s + 12), size = rn_le32(s + 16), off = rn_le32(s + 20);
        uint64_t p;
        if (rva < va || rva - va > size || n > size - (rva - va)) continue;
        p = (uint64_t)off + rva - va;
        if (p > UINT32_MAX || p > v->size || n > v->size - p) return false;
        *out = (uint32_t)p;
        return true;
    }
    return false;
}
static bool rn_resource_read(rn_image *v, uint32_t at, void *p, size_t n)
{
    return at <= v->resource_size && n <= v->resource_size - at && rn_read(v, (uint64_t)v->resource + at, p, n);
}
/* One level of the resource directory: the entry with the given name
 * (ASCII, case-insensitive), or the first entry when the name is NULL. */
static bool rn_child(rn_image *v, uint32_t dir, const char *name, bool directory, uint32_t *out)
{
    uint8_t h[16], e[8], text[2U + 2U * 16U];
    uint32_t i, total;
    size_t want = name ? strlen(name) : 0;
    if (!rn_resource_read(v, dir, h, sizeof(h))) return false;
    total = (uint32_t)rn_le16(h + 12) + rn_le16(h + 14);
    if (total > 4096U || want > 16U) return false;
    for (i = 0; i < total; ++i) {
        uint32_t key, value;
        if (!rn_resource_read(v, dir + 16U + i * 8U, e, sizeof(e))) return false;
        key = rn_le32(e);
        value = rn_le32(e + 4);
        if (name) {
            size_t k;
            if (!(key & 0x80000000U)) continue;
            if (!rn_resource_read(v, key & 0x7FFFFFFFU, text, 2U) || rn_le16(text) != want || !rn_resource_read(v, key & 0x7FFFFFFFU, text, 2U + 2U * want)) continue;
            for (k = 0; k < want; ++k) {
                uint16_t c = rn_le16(text + 2U + 2U * k);
                if (c >= 'a' && c <= 'z') c = (uint16_t)(c - 32U);
                if (c != (uint8_t)name[k]) break;
            }
            if (k != want) continue;
        }
        if (((value & 0x80000000U) != 0) != directory) return false;
        *out = value & 0x7FFFFFFFU;
        return true;
    }
    return false;
}
/* BINARY/ARCHIVE/<language> -> file offset and size of the resource. */
static bool rn_locate(rn_image *v, uint32_t *offset, uint32_t *size)
{
    uint8_t dos[64], pe[24], opt[240], data[16];
    uint32_t e, dd, dir, leaf;
    uint16_t optional, magic;
    if (!rn_read(v, 0, dos, sizeof(dos)) || dos[0] != 'M' || dos[1] != 'Z') return false;
    e = rn_le32(dos + 60);
    if (!rn_read(v, e, pe, sizeof(pe)) || memcmp(pe, "PE\0\0", 4)) return false;
    v->count = rn_le16(pe + 6);
    optional = rn_le16(pe + 20);
    if (!v->count || v->count > 96U || optional < 96U + 16U * 8U) return false;
    memset(opt, 0, sizeof(opt));
    if (!rn_read(v, (uint64_t)e + 24U, opt, optional < sizeof(opt) ? optional : sizeof(opt))) return false;
    magic = rn_le16(opt);
    if (magic == 0x10BU) dd = 96U + 2U * 8U;
    else if (magic == 0x20BU) dd = 112U + 2U * 8U;
    else return false;
    if (dd + 8U > optional || dd + 8U > sizeof(opt)) return false;
    if (!rn_read(v, (uint64_t)e + 24U + optional, v->sections, v->count * 40U)) return false;
    v->resource_size = rn_le32(opt + dd + 4U);
    if (v->resource_size < 16U || !rn_rva(v, rn_le32(opt + dd), v->resource_size, &v->resource)) return false;
    if (!rn_child(v, 0, "BINARY", true, &dir) || !rn_child(v, dir, "ARCHIVE", true, &dir) || !rn_child(v, dir, NULL, false, &leaf) ||
        !rn_resource_read(v, leaf, data, sizeof(data)))
        return false;
    *size = rn_le32(data + 4);
    return *size >= 32U && rn_rva(v, rn_le32(data), *size, offset);
}
/* Directory header check with bounded reads: ".rzt", lengths inside the
 * resource, and the stream signature behind the script. */
static bool rn_check_head(rn_image *v, uint32_t at, uint32_t size, uint32_t *count, uint32_t *script_at, uint32_t *script_n, uint32_t *streams)
{
    uint8_t h[12], t[4];
    uint32_t dir, n;
    if (size < 12U + 4U + 3U || !rn_read(v, at, h, sizeof(h)) || memcmp(h, ".rzt", 4)) return false;
    dir = rn_be32(h + 4);
    n = rn_be32(h + 8);
    /* The directory length counts the count word; an entry is at least 6 bytes. */
    if (dir < 4U || dir > size - 8U - 4U - 3U || n > (dir - 4U) / 6U || n > AC_MAX_MEMBERS - 1U) return false;
    if (!rn_read(v, (uint64_t)at + 8U + dir, t, 4U)) return false;
    *script_n = rn_be32(t);
    *script_at = 8U + dir + 4U;
    if (*script_n > size - *script_at - 3U) return false;
    *streams = *script_at + *script_n;
    if (!rn_read(v, (uint64_t)at + *streams, t, 3U) || t[0] != 0xFEU || t[1] != 0x49U || !t[2]) return false;
    *count = n;
    return true;
}
bool xx_rnsetup_is_valid_device(xx_io_device *device, int64_t base)
{
    rn_image *v;
    int64_t total = device ? xx_io_total_size(device) : -1;
    uint32_t at, size, count, script_at, script_n, streams;
    bool ok;
    if (!device || base < 0 || total - base < 0x400 || total - base > (int64_t)UINT32_MAX) return false;
    v = (rn_image *)xx_mem_alloc(sizeof(*v));
    if (!v) return false;
    memset(v, 0, sizeof(*v));
    v->device = device;
    v->base = base;
    v->size = (uint64_t)(total - base);
    ok = rn_locate(v, &at, &size) && rn_check_head(v, at, size, &count, &script_at, &script_n, &streams);
    xx_mem_free(v);
    return ok;
}

/* ---- adaptive model with a search table --------------------------------- */

typedef struct rn_qs {
    int n, left, nextleft, rescale, target, incr;
    uint16_t cf[17], newf[17], search[130];
} rn_qs;
#define RN_QS_BITS 10
#define RN_QS_SHIFT 3

static bool rn_qs_rescale(rn_qs *m)
{
    int i, cf, missing;
    if (m->nextleft) {
        m->incr++;
        m->left = m->nextleft;
        m->nextleft = 0;
        return true;
    }
    if (m->rescale < m->target) {
        m->rescale <<= 1;
        if (m->rescale > m->target) m->rescale = m->target;
    }
    cf = missing = m->cf[m->n];
    for (i = m->n - 1; i; --i) {
        int t = m->newf[i];
        cf -= t;
        if (cf < 0) return false;
        m->cf[i] = (uint16_t)cf;
        t = (t >> 1) | 1;
        missing -= t;
        m->newf[i] = (uint16_t)t;
    }
    if (cf != m->newf[0]) return false;
    m->newf[0] = (uint16_t)((m->newf[0] >> 1) | 1);
    missing -= m->newf[0];
    if (missing < 0) return false;
    m->incr = missing / m->rescale;
    m->nextleft = missing % m->rescale;
    m->left = m->rescale - m->nextleft;
    i = m->n;
    while (i) {
        int start, end = (m->cf[i] - 1) >> RN_QS_SHIFT;
        --i;
        start = m->cf[i] >> RN_QS_SHIFT;
        while (start <= end) m->search[start++] = (uint16_t)i;
    }
    return true;
}
static bool rn_qs_init(rn_qs *m, int n, int target)
{
    int i, value = (1 << RN_QS_BITS) / n, end = (1 << RN_QS_BITS) % n;
    memset(m, 0, sizeof(*m));
    m->n = n;
    m->target = target;
    m->cf[n] = 1U << RN_QS_BITS;
    m->search[1 << (RN_QS_BITS - RN_QS_SHIFT)] = (uint16_t)(n - 1);
    m->rescale = (n >> 4) | 2;
    for (i = 0; i < n; ++i) m->newf[i] = (uint16_t)(i < end ? value + 1 : value);
    return rn_qs_rescale(m);
}
/* Symbol whose cumulative range holds v; false when v is outside the model. */
static bool rn_qs_symbol(const rn_qs *m, uint32_t v, unsigned *symbol)
{
    unsigned lo, hi;
    if (v >= (1U << RN_QS_BITS)) return false;
    lo = m->search[v >> RN_QS_SHIFT];
    hi = m->search[(v >> RN_QS_SHIFT) + 1U] + 1U;
    if (hi > (unsigned)m->n) hi = (unsigned)m->n;
    while (lo + 1U < hi) {
        unsigned mid = (lo + hi) >> 1;
        if (v < m->cf[mid]) hi = mid;
        else lo = mid;
    }
    if (lo >= (unsigned)m->n || v < m->cf[lo] || v >= m->cf[lo + 1U]) return false;
    *symbol = lo;
    return true;
}
static bool rn_qs_update(rn_qs *m, unsigned symbol)
{
    if (m->left <= 0 && !rn_qs_rescale(m)) return false;
    m->left--;
    m->newf[symbol] = (uint16_t)(m->newf[symbol] + m->incr);
    return true;
}

/* ---- block decoder ------------------------------------------------------ */

typedef struct rn_decoder {
    /* chunked input */
    const uint8_t *p, *end;
    uint32_t chunk;
    bool last, failed;
    /* range coder */
    uint32_t range, low;
    uint8_t byte;
    /* order-0 model */
    uint16_t freq[256], tree[257];
    int32_t total;
    /* ring */
    uint8_t ring_symbol[RN_RING], ring_weight[RN_RING], ring_class[RN_RING], ring_kind[RN_RING];
    uint8_t where[256]; /* ring index, RN_FULL or RN_LISTED */
    uint32_t current, trail, weight, kinds[3];
    /* move-to-front list */
    uint8_t list_symbol[RN_LIST];
    uint16_t list_next[RN_LIST];
    uint32_t valid, length, head;
    rn_qs position, runs[5];
} rn_decoder;

static uint8_t rn_next(rn_decoder *d)
{
    if (d->failed) return 0;
    if (!d->chunk) {
        uint32_t n;
        if (d->last || d->end - d->p < 2) {
            d->failed = true;
            return 0;
        }
        n = rn_le16(d->p);
        d->p += 2;
        if (n & 0x8000U) {
            d->last = true;
            n ^= 0x8000U;
        }
        if (!n || n > (uint32_t)(d->end - d->p)) {
            d->failed = true;
            return 0;
        }
        d->chunk = n;
    }
    d->chunk--;
    return *d->p++;
}
static bool rn_normalize(rn_decoder *d)
{
    if (!d->range) d->failed = true;
    while (!d->failed && d->range <= 0x800000U) {
        d->low = ((d->low << 1) | (d->byte & 1U)) << 7;
        d->byte = rn_next(d);
        d->low |= d->byte >> 1;
        d->range <<= 8;
    }
    return !d->failed;
}
/* Value below 1 << bits, uniform. */
static bool rn_bits(rn_decoder *d, unsigned bits, uint32_t *value)
{
    uint32_t r, v;
    if (!rn_normalize(d)) return false;
    r = d->range >> bits;
    v = d->low / r;
    if (v >> bits) return false;
    d->low -= v * r;
    d->range = r;
    *value = v;
    return true;
}
static bool rn_model(rn_decoder *d, rn_qs *m, unsigned *symbol)
{
    uint32_t r;
    if (!rn_normalize(d)) return false;
    r = d->range >> RN_QS_BITS;
    if (!rn_qs_symbol(m, d->low / r, symbol)) return false;
    d->low -= m->cf[*symbol] * r;
    d->range = (uint32_t)(m->cf[*symbol + 1U] - m->cf[*symbol]) * r;
    return rn_qs_update(m, *symbol);
}
static void rn_tree_build(rn_decoder *d)
{
    unsigned i, j, k;
    d->total = 0;
    for (i = 1; i <= 256U; i <<= 1)
        for (j = i; j <= 256U; j += 2U * i) {
            uint16_t f = d->freq[j - 1U];
            if (f & RN_FLAG) d->tree[j] = 0;
            else {
                d->tree[j] = f;
                d->total += f;
            }
            for (k = i >> 1; k; k >>= 1) d->tree[j] = (uint16_t)(d->tree[j] + d->tree[j - k]);
        }
}
static void rn_tree_add(rn_decoder *d, unsigned symbol, int32_t delta)
{
    unsigned j;
    d->total += delta;
    if (d->total > RN_F_MAX) {
        for (j = 0; j < 256U; ++j) d->freq[j] = (uint16_t)((d->freq[j] & RN_FLAG) | (((d->freq[j] & 0x7FFFU) + 1U) >> 1));
        rn_tree_build(d);
        return;
    }
    for (j = symbol + 1U; j <= 256U; j = (j | (j - 1U)) + 1U) d->tree[j] = (uint16_t)(d->tree[j] + delta);
}
static void rn_exclude(rn_decoder *d, unsigned symbol)
{
    rn_tree_add(d, symbol, -(int32_t)d->freq[symbol]);
    d->freq[symbol] |= RN_FLAG;
}
static void rn_include(rn_decoder *d, unsigned symbol)
{
    d->freq[symbol] &= 0x7FFFU;
    rn_tree_add(d, symbol, d->freq[symbol]);
}
static bool rn_init(rn_decoder *d, const uint8_t *p, const uint8_t *end)
{
    unsigned i;
    memset(d, 0, sizeof(*d));
    d->p = p;
    d->end = end;
    (void)rn_next(d); /* the coder's lead byte carries nothing */
    d->byte = rn_next(d);
    d->low = d->byte >> 1;
    d->range = 0x80U;
    for (i = 0; i < 256U; ++i) {
        d->freq[i] = 1;
        d->where[i] = RN_FULL;
    }
    rn_tree_build(d);
    for (i = 0; i < 31U; ++i) {
        unsigned symbol = 30U - i;
        d->ring_symbol[i] = (uint8_t)symbol;
        d->ring_weight[i] = 1;
        d->ring_class[i] = 1;
        d->where[symbol] = (uint8_t)i;
        rn_exclude(d, symbol);
    }
    d->ring_kind[0] = d->ring_kind[1] = d->ring_kind[25] = d->ring_kind[26] = 2;
    d->ring_kind[2] = d->ring_kind[27] = 1;
    d->current = 30;
    d->trail = 25;
    d->weight = 32;
    d->kinds[0] = 41;
    d->kinds[1] = 8;
    d->kinds[2] = 15;
    for (i = 0; i < RN_LIST; ++i) d->list_next[i] = RN_FREE;
    for (i = 0; i < 32U; ++i) {
        d->list_symbol[i] = (uint8_t)(32U + i);
        d->list_next[i] = (uint16_t)((i - 1U) & (RN_LIST - 1U));
    }
    d->length = 32;
    d->head = 31;
    if (!rn_qs_init(&d->position, 16, 400)) return false;
    for (i = 0; i < 5U; ++i)
        if (!rn_qs_init(&d->runs[i], 7, 150)) return false;
    return !d->failed;
}
/* The entry behind *link (the list head or a predecessor's link): a stale
 * entry (its byte is in the ring or listed again) is unlinked, a live one
 * becomes valid and leaves the order-0 model. Repeats while entries beyond
 * the valid ones remain. False on a broken list. */
static bool rn_validate(rn_decoder *d, uint32_t *head_link, uint16_t *link)
{
    while (d->length > d->valid) {
        uint32_t e = link ? *link : *head_link;
        unsigned symbol;
        if (e >= RN_LIST) return false;
        symbol = d->list_symbol[e];
        if (d->where[symbol] == RN_FULL) {
            rn_exclude(d, symbol);
            d->where[symbol] = RN_LISTED;
            d->valid++;
            return true;
        }
        if (link) *link = d->list_next[e];
        else *head_link = d->list_next[e];
        d->list_next[e] = RN_FREE;
        d->length--;
    }
    return true;
}
/* Entry `steps` links behind the head. */
static bool rn_walk(const rn_decoder *d, uint32_t steps, uint32_t *entry)
{
    uint32_t e = d->head;
    if (steps >= RN_LIST) return false;
    while (steps--) {
        if (e >= RN_LIST) return false;
        e = d->list_next[e];
    }
    if (e >= RN_LIST) return false;
    *entry = e;
    return true;
}
/* Kind 1: the byte at a coded list position. */
static bool rn_from_list(rn_decoder *d, unsigned *out)
{
    unsigned rank;
    uint32_t e, at;
    if (!rn_model(d, &d->position, &rank)) return false;
    if (!d->valid && !rn_validate(d, &d->head, NULL)) return false;
    if (!d->valid || !d->length) return false;
    if (!rank) {
        e = d->head;
        if (e >= RN_LIST) return false;
        d->head = d->list_next[e];
    } else {
        if (rank < d->valid) {
            if (!rn_walk(d, rank - 1U, &at)) return false;
        } else {
            if (!rn_walk(d, d->valid - 1U, &at)) return false;
            for (;;) {
                bool done = d->valid >= rank;
                uint32_t before = d->valid;
                if (!rn_validate(d, NULL, &d->list_next[at])) return false;
                if (done) break;
                if (d->valid == before) return false; /* the list is shorter than the coded position */
                at = d->list_next[at];
                if (at >= RN_LIST) return false;
            }
            if (d->valid != rank + 1U) return false;
        }
        e = d->list_next[at];
        if (e >= RN_LIST) return false;
        d->list_next[at] = d->list_next[e];
    }
    d->list_next[e] = RN_FREE;
    *out = d->list_symbol[e];
    d->valid--;
    d->length--;
    return true;
}
/* Kind 2: exactly the first 16 list entries stay out of the order-0 model. */
static bool rn_from_order0(rn_decoder *d, unsigned *out)
{
    uint32_t r, v, e, at, i, cum;
    unsigned symbol, bit;
    uint16_t f;
    if (d->valid > 16U) {
        if (d->valid > RN_LIST || !rn_walk(d, 16U, &e)) return false;
        for (i = 16U; i < d->valid; ++i) {
            unsigned listed;
            if (e >= RN_LIST) return false;
            listed = d->list_symbol[e];
            rn_include(d, listed);
            d->where[listed] = RN_FULL;
            e = d->list_next[e];
        }
        d->valid = 16U;
    } else if (d->valid < 16U) {
        if (!d->valid && !rn_validate(d, &d->head, NULL)) return false;
        if (d->valid) {
            if (!rn_walk(d, d->valid - 1U, &at)) return false;
            while (d->valid < 16U && d->length > d->valid) {
                uint32_t before = d->valid;
                if (!rn_validate(d, NULL, &d->list_next[at])) return false;
                if (d->valid == before) break;
                at = d->list_next[at];
                if (at >= RN_LIST) return false;
            }
        }
    }
    if (d->total <= 0 || !rn_normalize(d)) return false;
    r = d->range / (uint32_t)d->total;
    v = d->low / r;
    symbol = 0;
    for (bit = 256U; bit; bit >>= 1) {
        unsigned c = bit | symbol;
        if (c <= 256U && v >= d->tree[c]) {
            v -= d->tree[c];
            symbol = c;
        }
    }
    if (symbol > 255U || ((f = d->freq[symbol]) & RN_FLAG) || !f) return false;
    cum = 0;
    for (i = symbol + 1U; i; i &= i - 1U) cum += d->tree[i];
    d->low -= (cum - f) * r;
    d->range = f * r;
    /* The byte enters the ring: bumped and excluded. */
    d->freq[symbol] = (uint16_t)(((f + 2U) & 0xFFFFU) | RN_FLAG);
    rn_tree_add(d, symbol, -(int32_t)f);
    *out = symbol;
    return true;
}
/* One (byte, run) event. */
static bool rn_event(rn_decoder *d, unsigned *out_symbol, uint32_t *out_run)
{
    uint32_t r, v, a, b, run, next, t;
    unsigned symbol = 0, kind, context = 0, node = 0, code, cls, holder;
    if (!rn_normalize(d)) return false;
    r = d->range >> 6;
    v = d->low / r;
    a = d->kinds[0];
    b = d->kinds[1];
    if (v < a) {
        uint32_t total = d->weight - d->ring_weight[d->current], acc, steps = 0;
        kind = 0;
        d->range = r * a;
        d->kinds[0] = a + 6U;
        if (!total || total > 0x10000U || !rn_normalize(d)) return false;
        r = d->range / total;
        v = d->low / r;
        node = (d->current - 1U) & (RN_RING - 1U);
        acc = d->ring_weight[node];
        while (acc <= v) {
            if (++steps >= RN_RING) return false;
            node = (node - 1U) & (RN_RING - 1U);
            acc += d->ring_weight[node];
        }
        d->low -= (acc - d->ring_weight[node]) * r;
        d->range = d->ring_weight[node] * r;
        context = d->ring_class[node];
        if (context > 4U) return false;
    } else if (v < a + b) {
        kind = 1;
        d->low -= r * a;
        d->range = r * b;
        d->kinds[1] = b + 6U;
        if (!rn_from_list(d, &symbol)) return false;
    } else {
        kind = 2;
        d->low -= r * (a + b);
        d->range = r * d->kinds[2];
        d->kinds[2] += 6U;
        if (!rn_from_order0(d, &symbol)) return false;
    }
    d->current = (d->current + 1U) & (RN_RING - 1U);
    d->ring_kind[d->current] = (uint8_t)kind;
    /* run length */
    if (!rn_model(d, &d->runs[context], &code)) return false;
    if (code <= 3U) {
        run = code + 1U;
        cls = (run >> 1) + 1U;
    } else if (code == 4U) {
        if (!rn_bits(d, 2U, &v)) return false;
        run = v + 5U;
        cls = 3U;
    } else if (code == 5U) {
        if (!rn_bits(d, 3U, &v)) return false;
        run = v + 9U;
        cls = 4U;
    } else {
        if (!rn_bits(d, 5U, &v)) return false;
        cls = 4U;
        if (v > 16U) run = v;
        else {
            unsigned bits = (unsigned)v + 5U;
            if (!rn_bits(d, bits, &v)) return false;
            run = (UINT32_C(1) << bits) + v;
        }
    }
    d->ring_class[d->current] = (uint8_t)cls;
    if (!kind) {
        /* The weight moves to the new event (the order matters when the
         * oldest ring entry is the one coded). */
        d->ring_weight[d->current] = (uint8_t)(cls + d->ring_weight[node]);
        d->ring_weight[node] = 0;
        symbol = d->ring_symbol[node];
    } else d->ring_weight[d->current] = (uint8_t)cls;
    /* ring bookkeeping */
    d->where[symbol] = (uint8_t)d->current;
    d->ring_symbol[d->current] = (uint8_t)symbol;
    d->weight += cls;
    next = (d->current + 1U) & (RN_RING - 1U);
    if (!d->kinds[d->ring_kind[next]]) return false;
    d->kinds[d->ring_kind[next]]--;
    if (!d->ring_weight[next]) {
        holder = d->where[d->ring_symbol[next]];
        if (holder >= RN_RING) return false;
        d->ring_weight[holder]--;
    } else {
        /* The oldest byte leaves the ring for the head of the list. */
        unsigned leaving = d->ring_symbol[next];
        uint32_t slot = (d->head + 1U) & (RN_LIST - 1U);
        if (d->list_next[slot] == RN_FREE) {
            d->length++;
            d->valid++;
        } else if (d->valid != d->length) d->valid++;
        else {
            /* The slot is the valid tail entry: its byte returns to the order-0 model. */
            unsigned old = d->list_symbol[slot];
            d->where[old] = RN_FULL;
            rn_include(d, old);
        }
        d->list_next[slot] = (uint16_t)d->head;
        d->list_symbol[slot] = (uint8_t)leaving;
        d->where[leaving] = RN_LISTED;
        d->head = slot;
    }
    t = d->trail;
    if (d->kinds[d->ring_kind[t]] < 5U) return false;
    d->kinds[d->ring_kind[t]] -= 5U;
    d->weight -= d->ring_class[t];
    holder = d->where[d->ring_symbol[t]];
    if (holder >= RN_RING) return false;
    d->ring_weight[holder] = (uint8_t)(d->ring_weight[holder] + 1U - d->ring_class[t]);
    d->ring_class[t] = 1;
    d->trail = (t + 1U) & (RN_RING - 1U);
    *out_symbol = symbol;
    *out_run = run;
    return !d->failed;
}
/* n sorted bytes and their counts. *next is the first byte behind the block. */
static bool rn_block(ac_blob *b, rn_decoder *d, const uint8_t *p, const uint8_t *end, uint8_t *out, uint32_t n, uint32_t counts[256], const uint8_t **next)
{
    uint32_t at = 0, events = 0;
    if (!rn_init(d, p, end)) return false;
    memset(counts, 0, 256U * sizeof(counts[0]));
    while (at < n) {
        unsigned symbol;
        uint32_t run;
        if ((events & 0xFFFU) == 0 && !ac_poll(b)) return false;
        if (!rn_event(d, &symbol, &run) || run > n - at) return false;
        counts[symbol] += run;
        memset(out + at, (int)symbol, run);
        at += run;
        if (!events++) d->weight--;
    }
    /* The coder ends on a full range; the rest of the chunk is padding and
     * one more (last) chunk may follow. */
    if (!rn_normalize(d)) return false;
    d->p += d->chunk;
    d->chunk = 0;
    if (!d->last) {
        uint32_t tail;
        if (d->end - d->p < 2) return false;
        tail = rn_le16(d->p);
        d->p += 2;
        if (!(tail & 0x8000U) || (tail ^ 0x8000U) > (uint32_t)(d->end - d->p)) return false;
        d->p += tail ^ 0x8000U;
    }
    *next = d->p;
    return true;
}

/* ---- run-length layer and the tar-like stream --------------------------- */

typedef struct rn_sink {
    Abstractformat *f;
    pm_stream *s;
    ac_blob *b;
    const uint8_t *directory; /* entries of the .rzt directory */
    uint32_t directory_n, entries, index;
    uint8_t header[512];
    uint32_t header_n;
    uint8_t *member;
    uint32_t member_n, member_at;
    char name[101];
    /* run-length state */
    uint8_t previous;
    bool escape;
} rn_sink;

static bool rn_octal(const uint8_t *p, unsigned n, uint32_t *value)
{
    uint64_t v = 0;
    unsigned i = 0, digits = 0;
    while (i < n && p[i] == ' ') ++i;
    for (; i < n && p[i] >= '0' && p[i] <= '7'; ++i, ++digits) {
        v = v * 8U + (uint64_t)(p[i] - '0');
        if (v > UINT32_MAX) return false;
    }
    for (; i < n; ++i)
        if (p[i] != ' ' && p[i]) return false;
    *value = (uint32_t)v;
    return digits != 0;
}
/* A stored ANSI name as UTF-8 (Windows-1252; ASCII unchanged). */
static char *rn_utf8_name(const char *raw, size_t n)
{
    const xx_codepage *cp = xx_codepage_by_number(1252U);
    char *out = (char *)xx_mem_alloc(n * 3U + 1U);
    size_t used = 0, written = 0, i;
    if (!out) return NULL;
    if (cp && xx_codepage_to_utf8(cp, (const unsigned char *)raw, n, (unsigned char *)out, n * 3U, &used, &written) == XX_CODEPAGE_OK && used == n) {
        out[written] = 0;
        return out;
    }
    for (i = 0; i < n; ++i) out[i] = (unsigned char)raw[i] < 0x80U ? raw[i] : '_';
    out[n] = 0;
    return out;
}
static bool rn_member_done(rn_sink *k)
{
    pm_member *m;
    uint8_t *data = k->member;
    k->member = NULL;
    /* The archive is solid: a member has no packed size of its own. */
    if (!ac_memory(k->f, k->s, k->b, "member", data, k->member_n, k->member_n, 1U)) return false;
    m = &k->s->items[k->s->count - 1U];
    m->display_name = rn_utf8_name(k->name, strlen(k->name));
    if (!m->display_name) return false;
    xx_rt_snprintf(m->name, sizeof(m->name), "%s", k->name);
    k->index++;
    return true;
}
/* A complete header: checksum, then name and size against the directory. */
static bool rn_header(rn_sink *k)
{
    const uint8_t *h = k->header, *e;
    uint32_t sum = 0, tag = 0, stored, size, i, length;
    for (i = 0; i < 512U; ++i) sum += (i >= 148U && i < 156U) ? 32U : h[i];
    /* The prefix field may carry a tag that was written after the checksum. */
    for (i = 345U; i < 500U; ++i) tag += h[i];
    if (!rn_octal(h + 148, 8U, &stored) || (stored != sum && stored != sum - tag) || !rn_octal(h + 124, 12U, &size))
        return ac_error(k->b, "RNSetup member header is damaged");
    e = k->directory;
    length = k->index < k->entries && k->directory_n >= 5U ? e[0] : 0;
    if (!length || length > 100U || k->directory_n < 5U + length || memcmp(h, e + 1, length) || (length < 100U && h[length]) ||
        rn_be32(e + 1U + length) != size) {
        /* An empty entry outside the directory ("rnempty0") marks a group. */
        if (!size && h[0]) {
            k->header_n = 0;
            return true;
        }
        return ac_error(k->b, k->index >= k->entries ? "RNSetup stream holds more files than its directory" : "RNSetup member does not match the directory");
    }
    for (i = 0; i < length; ++i) {
        if (h[i] < 32U || h[i] == 127U) return false;
        k->name[i] = (char)h[i];
    }
    k->name[length] = 0;
    k->directory += 5U + length;
    k->directory_n -= 5U + length;
    k->member = ac_alloc(k->b, size);
    if (!k->member) return false;
    k->member_n = size;
    k->member_at = 0;
    k->header_n = 0;
    return size ? true : rn_member_done(k);
}
static bool rn_put(rn_sink *k, const uint8_t *p, uint32_t n)
{
    while (n) {
        uint32_t take;
        if (k->member) {
            take = k->member_n - k->member_at;
            if (take > n) take = n;
            memcpy(k->member + k->member_at, p, take);
            k->member_at += take;
            if (k->member_at == k->member_n && !rn_member_done(k)) return false;
        } else {
            take = 512U - k->header_n;
            if (take > n) take = n;
            memcpy(k->header + k->header_n, p, take);
            k->header_n += take;
            if (k->header_n == 512U && !rn_header(k)) return false;
        }
        p += take;
        n -= take;
    }
    return true;
}
static bool rn_fill(rn_sink *k, uint8_t value, uint32_t n)
{
    uint8_t run[256];
    memset(run, value, n < sizeof(run) ? n : sizeof(run));
    while (n) {
        uint32_t take = n < sizeof(run) ? n : (uint32_t)sizeof(run);
        if (!rn_put(k, run, take)) return false;
        n -= take;
    }
    return true;
}
/* Unsorted block bytes through the run-length layer. */
static bool rn_plain(rn_sink *k, const uint8_t *p, uint32_t n)
{
    uint32_t i = 0;
    while (i < n) {
        uint8_t c = p[i];
        if (k->escape) {
            k->escape = false;
            ++i;
            if (!c) {
                k->previous = 0xA7U;
                if (!rn_fill(k, 0xA7U, 1U)) return false;
            } else if (!rn_fill(k, k->previous, c)) return false;
        } else if (c == 0xA7U) {
            k->escape = true;
            ++i;
        } else {
            const uint8_t *stop = (const uint8_t *)memchr(p + i, 0xA7, n - i);
            uint32_t take = stop ? (uint32_t)(stop - (p + i)) : n - i;
            if (!rn_put(k, p + i, take)) return false;
            i += take;
            k->previous = p[i - 1U];
        }
    }
    return true;
}
/* Undo the sort: `sorted` holds the last column, `index` the start row. */
static bool rn_unsort(ac_blob *b, rn_sink *k, const uint8_t *sorted, uint32_t n, uint32_t index, const uint32_t counts[256])
{
    uint32_t start[256], *links, at, i, total = n;
    uint8_t piece[4096];
    bool ok = true;
    if (index >= n || n > AC_MAX_BYTES / 4U) return false;
    for (i = 256U; i--;) {
        if (counts[i] > total) return false;
        total -= counts[i];
        start[i] = total;
    }
    if (total) return false;
    links = (uint32_t *)(void *)ac_alloc(b, n * 4U);
    if (!links) return false;
    links[index] = start[sorted[index]]++;
    for (i = 0; i < n; ++i)
        if (i != index) links[i] = start[sorted[i]]++;
    at = index;
    for (i = 0; ok && i < n;) {
        uint32_t take = n - i < sizeof(piece) ? n - i : (uint32_t)sizeof(piece), j;
        for (j = 0; j < take; ++j) {
            piece[j] = sorted[at];
            at = links[at]; /* a permutation of 0..n-1 by construction */
        }
        i += take;
        ok = ac_poll(b) && rn_plain(k, piece, take);
    }
    ac_release(b, (uint8_t *)(void *)links, n * 4U);
    return ok && at == index;
}
static bool rn_streams(ac_blob *b, rn_sink *k, const uint8_t *p, const uint8_t *end)
{
    rn_decoder *d = (rn_decoder *)(void *)ac_alloc(b, (uint32_t)sizeof(*d));
    uint32_t counts[256];
    bool ok = true, any = false;
    if (!d) return false;
    while (ok && end - p >= 3 && p[0] == 0xFEU && p[1] == 0x49U) {
        /* The level byte sizes the packer's block buffer (level / 6 MB). */
        uint64_t limit = (uint64_t)p[2] * 500000U / 3U;
        p += 3;
        any = true;
        for (;;) {
            uint32_t n, index;
            if (p >= end) {
                ok = false;
                break;
            }
            if (*p++ != 1U) break;
            if (end - p < 4) {
                ok = false;
                break;
            }
            n = rn_le32(p);
            p += 4;
            if (n < 0x200U) {
                if (n > (uint32_t)(end - p) || !rn_plain(k, p, n)) ok = false;
                p += ok ? n : 0;
            } else {
                uint8_t *sorted;
                if (n > limit || n > RN_MAX_BLOCK || end - p < 4) {
                    ok = false;
                    break;
                }
                index = rn_le32(p);
                p += 4;
                sorted = ac_alloc(b, n);
                if (!sorted) {
                    ok = false;
                    break;
                }
                ok = rn_block(b, d, p, end, sorted, n, counts, &p) && rn_unsort(b, k, sorted, n, index, counts);
                ac_release(b, sorted, n);
            }
            if (!ok) break;
        }
    }
    ac_release(b, (uint8_t *)(void *)d, (uint32_t)sizeof(*d));
    return ok && any;
}
static bool rn_parse(Abstractformat *f, pm_stream *s, ac_blob *b)
{
    rn_image *v = (rn_image *)(void *)ac_alloc(b, (uint32_t)sizeof(*v));
    rn_sink *k;
    uint32_t at = 0, size = 0, count = 0, script_at = 0, script_n = 0, streams = 0, i, cursor;
    const uint8_t *a;
    bool ok;
    if (!v) return false;
    memset(v, 0, sizeof(*v));
    v->memory = b->p;
    v->size = b->n;
    ok = rn_locate(v, &at, &size) && rn_check_head(v, at, size, &count, &script_at, &script_n, &streams);
    ac_release(b, (uint8_t *)(void *)v, (uint32_t)sizeof(*v));
    if (!ok) return false;
    a = b->p + at;
    /* The directory must be exactly `count` entries long. */
    for (i = 0, cursor = 12U; i < count; ++i) {
        uint32_t length;
        if (cursor >= script_at - 4U) return false;
        length = a[cursor];
        if (!length || length > 100U || 5U + length > script_at - 4U - cursor) return false;
        cursor += 5U + length;
    }
    if (cursor != script_at - 4U) return false;
    k = (rn_sink *)(void *)ac_alloc(b, (uint32_t)sizeof(*k));
    if (!k) return false;
    memset(k, 0, sizeof(*k));
    k->f = f;
    k->s = s;
    k->b = b;
    k->directory = a + 12U;
    k->directory_n = script_at - 4U - 12U;
    k->entries = count;
    ok = rn_streams(b, k, a + streams, a + size);
    /* Every directory entry must have arrived, complete. */
    if (ok && (k->member || k->header_n || k->escape || k->index != count)) ok = ac_error(b, "RNSetup stream ends before its last file");
    if (k->member) ac_release(b, k->member, k->member_n);
    ac_release(b, (uint8_t *)(void *)k, (uint32_t)sizeof(*k));
    if (ok && script_n) {
        /* The install script (PRODUCT / COMPONENT lines). */
        uint8_t *text = ac_alloc(b, script_n);
        pm_member *m;
        if (!text) return false;
        memcpy(text, a + script_at, script_n);
        if (!ac_memory(f, s, b, "member", text, script_n, script_n, 0U)) return false;
        m = &s->items[s->count - 1U];
        m->display_name = xx_str_dup("[rnsetup]/script.txt");
        if (!m->display_name) return false;
        xx_rt_snprintf(m->name, sizeof(m->name), "%s", "[rnsetup]/script.txt");
    }
    return ok;
}
AC_PARSE(rn_parse)
AC_DEFINE(rnsetup, XX_FILE_TYPE_RNSETUP, "exe")
