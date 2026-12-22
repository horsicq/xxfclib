/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Microsoft OneNote revision store files ([MS-ONESTORE] 2.3): sections
 * (.one, guidFileType {7B5C52E4-D88C-4DA7-AEB1-5378D02996D3}) and tables of
 * contents (.onetoc2, {43FF2FA1-EFD9-4C76-9EE2-10EA5722765F}); both carry
 * guidFileFormat {109ADD3F-911B-49F5-A5D0-1791EDC8AED8} at 0x30.
 *
 * Members are the embedded files and pictures: the FileDataStoreObjects
 * that FileDataStoreObjectReferenceFND (0x094) nodes point at. The file is
 * walked structurally, not carved:
 *   header (1024 bytes): cTransactionsInLog u32 @0x60, fcrTransactionLog
 *     @0xA0 and fcrFileNodeListRoot @0xAC (u64 stp, u32 cb),
 *     cbExpectedFileLength u64 @0xC4 (must equal the file size);
 *   transaction log: fragments of {u32 srcID, u32 switch} entries ending in a
 *     u64x32 next-fragment reference; srcID 1 closes one transaction, other
 *     entries give the node count of list srcID after it;
 *   FileNodeListFragment: u64 0xA4567AB1F5F7F4C4, u32 list id, u32 sequence,
 *     FileNodes, u64x32 next fragment, u64 footer 0x8BC215C38233BA4B;
 *     a list holds the node count its last committed transaction gives;
 *   FileNode: u32 header (id 10 bits, size 13, stp format 2, cb format 2,
 *     base type 4); base type 2 references another FileNodeList;
 *   FileDataStoreObject: GUID {BDE316E7-2665-4511-A4C4-8D4D0B7A9EAC},
 *     u64 cbLength, u32 + u64 unused, data, zero padding that aligns the
 *     footer to 8 from the object start, GUID {71FBA722-0F79-4A0B-BB13-
 *     899256426B24}; the footer ends exactly at the end of the chunk.
 * A member is named after its reference GUID; the extension comes from the
 * ObjectDeclarationFileData3RefCountFND (0x072/0x073) whose reference string
 * is "<ifndf>{guid}", else from the data's signature. The original file name
 * lives in the object property sets, which are not decoded.
 *
 * A valid file without file data (every .onetoc2, empty sections) is not
 * an archive: the parse fails with an explicit message. Members are read in
 * place (offset slices); only node list fragments are loaded.
 */
#include "xxfclib/formats/archive/onestore/xx_onestore.h"
#include "../../xx_legacy_archive.h"

#define OS_HEADER 1024U
#define OS_MAX_FRAGMENT (16U * 1024U * 1024U)
#define OS_MAX_FRAGMENTS 200000U
#define OS_MAX_DEPTH 64U
#define OS_MAX_COUNTS 65536U
#define OS_MAX_DECLS 65536U
#define OS_MAX_REFS 65535U
#define OS_NIL UINT64_C(0xFFFFFFFFFFFFFFFF)
#define OS_LIST_MAGIC UINT64_C(0xA4567AB1F5F7F4C4)
#define OS_LIST_FOOTER UINT64_C(0x8BC215C38233BA4B)

static const uint8_t os_guid_one[16] = {0xE4, 0x52, 0x5C, 0x7B, 0x8C, 0xD8, 0xA7, 0x4D, 0xAE, 0xB1, 0x53, 0x78, 0xD0, 0x29, 0x96, 0xD3};
static const uint8_t os_guid_toc[16] = {0xA1, 0x2F, 0xFF, 0x43, 0xD9, 0xEF, 0x76, 0x4C, 0x9E, 0xE2, 0x10, 0xEA, 0x57, 0x22, 0x76, 0x5F};
static const uint8_t os_guid_format[16] = {0x3F, 0xDD, 0x9A, 0x10, 0x1B, 0x91, 0xF5, 0x49, 0xA5, 0xD0, 0x17, 0x91, 0xED, 0xC8, 0xAE, 0xD8};
static const uint8_t os_guid_fdso_head[16] = {0xE7, 0x16, 0xE3, 0xBD, 0x65, 0x26, 0x11, 0x45, 0xA4, 0xC4, 0x8D, 0x4D, 0x0B, 0x7A, 0x9E, 0xAC};
static const uint8_t os_guid_fdso_foot[16] = {0x22, 0xA7, 0xFB, 0x71, 0x79, 0x0F, 0x0B, 0x4A, 0xBB, 0x13, 0x89, 0x92, 0x56, 0x42, 0x6B, 0x24};

typedef struct os_count {
    uint32_t list, nodes;
} os_count;
typedef struct os_decl {
    uint8_t guid[16];
    char ext[16];
} os_decl;
typedef struct os_ref {
    uint8_t guid[16];
    uint64_t stp, cb;
} os_ref;
typedef struct os_state {
    Abstractformat *f;
    xx_pd_struct *pd;
    uint64_t total;
    os_count *counts;
    uint32_t n_counts, cap_counts;
    uint64_t *seen; /* open-addressing set of list head offsets (0 = empty) */
    uint32_t seen_cap, n_seen, fragments;
    os_decl *decls;
    uint32_t n_decls, cap_decls;
    os_ref *refs;
    uint32_t n_refs, cap_refs;
    const char *why;
} os_state;

static uint32_t os_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static uint64_t os_u64(const uint8_t *p)
{
    return (uint64_t)os_u32(p) | ((uint64_t)os_u32(p + 4) << 32);
}
static bool os_fail(os_state *st, const char *why)
{
    if (!st->why) st->why = why;
    return false;
}
static bool os_stopped(const os_state *st)
{
    return st->pd && xx_pd_is_stopped(st->pd);
}
static bool os_chunk_ok(const os_state *st, uint64_t stp, uint64_t cb)
{
    return stp <= st->total && cb <= st->total - stp;
}
static bool os_chunk_none(uint64_t stp, uint64_t cb)
{
    return (stp == OS_NIL && !cb) || (!stp && !cb);
}
/* Reads one fragment (bounded) into a fresh buffer. */
static uint8_t *os_load(os_state *st, uint64_t stp, uint64_t cb)
{
    uint8_t *p;
    if (!os_chunk_ok(st, stp, cb) || cb > OS_MAX_FRAGMENT || ++st->fragments > OS_MAX_FRAGMENTS) {
        os_fail(st, "OneNote chunk reference outside the file");
        return NULL;
    }
    p = (uint8_t *)xx_mem_alloc(cb ? (size_t)cb : 1U);
    if (!p) return NULL;
    if (!pm_read(st->f, (int64_t)stp, p, (size_t)cb)) {
        xx_mem_free(p);
        os_fail(st, "OneNote chunk read failed");
        return NULL;
    }
    return p;
}
static bool os_count_set(os_state *st, uint32_t list, uint32_t nodes)
{
    uint32_t i;
    for (i = 0; i < st->n_counts; ++i)
        if (st->counts[i].list == list) {
            st->counts[i].nodes = nodes;
            return true;
        }
    if (st->n_counts >= OS_MAX_COUNTS) return os_fail(st, "OneNote transaction log lists too many node lists");
    if (st->n_counts == st->cap_counts) {
        uint32_t cap = st->cap_counts ? st->cap_counts * 2U : 16U;
        void *next = xx_mem_realloc(st->counts, cap * sizeof(*st->counts));
        if (!next) return false;
        st->counts = (os_count *)next;
        st->cap_counts = cap;
    }
    st->counts[st->n_counts].list = list;
    st->counts[st->n_counts].nodes = nodes;
    ++st->n_counts;
    return true;
}
static bool os_count_get(const os_state *st, uint32_t list, uint32_t *nodes)
{
    uint32_t i;
    for (i = 0; i < st->n_counts; ++i)
        if (st->counts[i].list == list) {
            *nodes = st->counts[i].nodes;
            return true;
        }
    return false;
}
/* Transaction log: node count per list after the last committed transaction. */
static bool os_read_log(os_state *st, uint64_t stp, uint64_t cb, uint32_t transactions)
{
    uint32_t done = 0;
    /* Pending entries of the open transaction: a separate small table. */
    os_count *pend = NULL;
    uint32_t n_pend = 0, cap_pend = 0;
    bool ok = true;
    while (ok && done < transactions && !os_chunk_none(stp, cb)) {
        uint8_t *p;
        uint32_t n, i;
        if (os_stopped(st)) {
            ok = false;
            break;
        }
        if (cb < 12U) {
            ok = os_fail(st, "OneNote transaction log fragment too small");
            break;
        }
        if (!(p = os_load(st, stp, cb))) {
            ok = false;
            break;
        }
        n = (uint32_t)((cb - 12U) / 8U);
        for (i = 0; ok && i < n && done < transactions; ++i) {
            uint32_t src = os_u32(p + i * 8U), sw = os_u32(p + i * 8U + 4U), k;
            if (src == 1U) {
                for (k = 0; ok && k < n_pend; ++k) ok = os_count_set(st, pend[k].list, pend[k].nodes);
                n_pend = 0;
                ++done;
            } else if (src) {
                for (k = 0; k < n_pend && pend[k].list != src; ++k) {
                }
                if (k == n_pend) {
                    if (n_pend >= OS_MAX_COUNTS) {
                        ok = os_fail(st, "OneNote transaction too large");
                        break;
                    }
                    if (n_pend == cap_pend) {
                        uint32_t cap = cap_pend ? cap_pend * 2U : 16U;
                        void *next = xx_mem_realloc(pend, cap * sizeof(*pend));
                        if (!next) {
                            ok = false;
                            break;
                        }
                        pend = (os_count *)next;
                        cap_pend = cap;
                    }
                    pend[n_pend].list = src;
                    ++n_pend;
                }
                pend[k].nodes = sw;
            }
        }
        stp = os_u64(p + n * 8U);
        cb = os_u32(p + n * 8U + 8U);
        xx_mem_free(p);
    }
    xx_mem_free(pend);
    if (ok && done < transactions) ok = os_fail(st, "OneNote transaction log is truncated");
    return ok;
}
/* true when stp was not yet visited (and records it). */
static bool os_first_visit(os_state *st, uint64_t stp)
{
    uint64_t key = stp + 1U, h;
    uint32_t i;
    if (st->n_seen * 2U >= st->seen_cap) {
        uint32_t cap = st->seen_cap ? st->seen_cap * 2U : 256U, k;
        uint64_t *next;
        if (cap > OS_MAX_FRAGMENTS * 4U) return os_fail(st, "OneNote file holds too many node lists");
        next = (uint64_t *)xx_mem_alloc(cap * sizeof(uint64_t));
        if (!next) return false;
        xx_mem_zero(next, cap * sizeof(uint64_t));
        for (k = 0; k < st->seen_cap; ++k)
            if (st->seen[k]) {
                h = (st->seen[k] * UINT64_C(0x9E3779B97F4A7C15)) >> 32;
                for (i = (uint32_t)h & (cap - 1U); next[i]; i = (i + 1U) & (cap - 1U)) {
                }
                next[i] = st->seen[k];
            }
        xx_mem_free(st->seen);
        st->seen = next;
        st->seen_cap = cap;
    }
    h = (key * UINT64_C(0x9E3779B97F4A7C15)) >> 32;
    for (i = (uint32_t)h & (st->seen_cap - 1U); st->seen[i]; i = (i + 1U) & (st->seen_cap - 1U))
        if (st->seen[i] == key) return false;
    st->seen[i] = key;
    ++st->n_seen;
    return true;
}
/* FileChunkReference in the node's stp/cb formats; *used gets its length. */
static bool os_node_ref(const uint8_t *p, uint32_t avail, uint32_t sf, uint32_t cf, uint64_t *stp, uint64_t *cb, uint32_t *used)
{
    static const uint8_t stp_len[4] = {8, 4, 2, 4}, cb_len[4] = {4, 8, 1, 2};
    uint32_t a = stp_len[sf], b = cb_len[cf];
    if (a + b > avail) return false;
    switch (sf) {
    case 0: *stp = os_u64(p); break;
    case 1: *stp = os_u32(p); if (*stp == 0xFFFFFFFFU) *stp = OS_NIL; break;
    case 2: *stp = (uint64_t)((uint32_t)p[0] | ((uint32_t)p[1] << 8)); *stp = *stp == 0xFFFFU ? OS_NIL : *stp * 8U; break;
    default: *stp = os_u32(p); *stp = *stp == 0xFFFFFFFFU ? OS_NIL : *stp * 8U; break;
    }
    p += a;
    switch (cf) {
    case 0: *cb = os_u32(p); break;
    case 1: *cb = os_u64(p); break;
    case 2: *cb = (uint64_t)p[0] * 8U; break;
    default: *cb = (uint64_t)((uint32_t)p[0] | ((uint32_t)p[1] << 8)) * 8U; break;
    }
    *used = a + b;
    return true;
}
static bool os_guid_parse(const uint16_t *w, uint32_t n, uint8_t out[16])
{
    /* "{xxxxxxxx-xxxx-xxxx-xxxx-xxxxxxxxxxxx}" -> bytes_le */
    static const uint8_t order[16] = {3, 2, 1, 0, 5, 4, 7, 6, 8, 9, 10, 11, 12, 13, 14, 15};
    uint8_t raw[16];
    uint32_t i, k = 0, nib = 0;
    if (n != 38U || w[0] != '{' || w[37] != '}') return false;
    for (i = 1; i < 37U; ++i) {
        uint16_t c = w[i];
        uint32_t v;
        if (i == 9U || i == 14U || i == 19U || i == 24U) {
            if (c != '-') return false;
            continue;
        }
        if (c >= '0' && c <= '9') v = c - '0';
        else if (c >= 'a' && c <= 'f') v = c - 'a' + 10U;
        else if (c >= 'A' && c <= 'F') v = c - 'A' + 10U;
        else return false;
        if (nib) raw[k++] |= (uint8_t)v;
        else raw[k] = (uint8_t)(v << 4);
        nib ^= 1U;
    }
    for (i = 0; i < 16U; ++i) out[i] = raw[order[i]];
    return true;
}
/* ObjectDeclarationFileData3(Large)RefCountFND: remember "<ifndf>{guid}" -> extension. */
static bool os_decl_node(os_state *st, const uint8_t *p, uint32_t n, bool large)
{
    uint32_t at = 8U + (large ? 4U : 1U), cch, cch_ext, i;
    uint16_t name[40];
    os_decl d;
    if (at + 4U > n) return os_fail(st, "OneNote file data declaration is short");
    cch = os_u32(p + at);
    at += 4U;
    if (cch > (n - at) / 2U) return os_fail(st, "OneNote file data declaration is short");
    if (cch != 45U) return true; /* "<ifndf>" + 38-character GUID; "<file>" names an outside file */
    for (i = 0; i < 7U; ++i)
        if ((uint16_t)(p[at + i * 2U] | (p[at + i * 2U + 1U] << 8)) != (uint16_t)"<ifndf>"[i]) return true;
    for (i = 0; i < 38U; ++i) name[i] = (uint16_t)(p[at + 14U + i * 2U] | (p[at + 15U + i * 2U] << 8));
    at += cch * 2U;
    if (at + 4U > n) return os_fail(st, "OneNote file data declaration is short");
    cch_ext = os_u32(p + at);
    at += 4U;
    if (cch_ext > (n - at) / 2U) return os_fail(st, "OneNote file data declaration is short");
    xx_mem_zero(&d, sizeof(d));
    if (!os_guid_parse(name, 38U, d.guid)) return true;
    if (cch_ext && cch_ext < sizeof(d.ext)) {
        for (i = 0; i < cch_ext; ++i) {
            uint16_t c = (uint16_t)(p[at + i * 2U] | (p[at + i * 2U + 1U] << 8));
            bool good = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c == '.' && !i);
            if (!good) {
                d.ext[0] = 0;
                break;
            }
            d.ext[i] = (char)c;
            d.ext[i + 1U] = 0;
        }
        if (d.ext[0] != '.') d.ext[0] = 0;
    }
    if (st->n_decls >= OS_MAX_DECLS) return true;
    if (st->n_decls == st->cap_decls) {
        uint32_t cap = st->cap_decls ? st->cap_decls * 2U : 32U;
        void *next = xx_mem_realloc(st->decls, cap * sizeof(*st->decls));
        if (!next) return false;
        st->decls = (os_decl *)next;
        st->cap_decls = cap;
    }
    st->decls[st->n_decls++] = d;
    return true;
}
static bool os_add_ref(os_state *st, const uint8_t guid[16], uint64_t stp, uint64_t cb)
{
    if (st->n_refs >= OS_MAX_REFS) return os_fail(st, "OneNote file holds too many embedded files");
    if (st->n_refs == st->cap_refs) {
        uint32_t cap = st->cap_refs ? st->cap_refs * 2U : 32U;
        void *next = xx_mem_realloc(st->refs, cap * sizeof(*st->refs));
        if (!next) return false;
        st->refs = (os_ref *)next;
        st->cap_refs = cap;
    }
    xx_rt_memcpy(st->refs[st->n_refs].guid, guid, 16U);
    st->refs[st->n_refs].stp = stp;
    st->refs[st->n_refs].cb = cb;
    ++st->n_refs;
    return true;
}
static bool os_walk(os_state *st, uint64_t stp, uint64_t cb, uint32_t depth);
static bool os_node(os_state *st, const uint8_t *p, uint32_t size, uint32_t id, uint32_t sf, uint32_t cf, uint32_t base, uint32_t depth)
{
    uint64_t rs, rc;
    uint32_t used;
    const uint8_t *body = p + 4;
    uint32_t n = size - 4U;
    if (base == 2U) {
        if (!os_node_ref(body, n, sf, cf, &rs, &rc, &used)) return os_fail(st, "OneNote node reference is short");
        return os_walk(st, rs, rc, depth + 1U);
    }
    if (id == 0x094U) {
        if (!os_node_ref(body, n, sf, cf, &rs, &rc, &used) || used + 16U > n) return os_fail(st, "OneNote file data reference is short");
        return os_add_ref(st, body + used, rs, rc);
    }
    if (id == 0x072U || id == 0x073U) return os_decl_node(st, body, n, id == 0x073U);
    return true;
}
static bool os_walk(os_state *st, uint64_t stp, uint64_t cb, uint32_t depth)
{
    uint32_t list = 0, sequence = 0, remaining = 0;
    bool first = true;
    if (depth > OS_MAX_DEPTH) return os_fail(st, "OneNote node lists nest too deeply");
    if (os_chunk_none(stp, cb)) return true;
    if (!os_first_visit(st, stp)) return !st->why;
    while (!os_chunk_none(stp, cb)) {
        uint8_t *p;
        uint32_t at, end;
        if (os_stopped(st)) return false;
        if (cb < 36U) return os_fail(st, "OneNote node list fragment too small");
        if (!(p = os_load(st, stp, cb))) return false;
        if (os_u64(p) != OS_LIST_MAGIC || os_u64(p + cb - 8U) != OS_LIST_FOOTER) {
            xx_mem_free(p);
            return os_fail(st, "OneNote node list fragment signature mismatch");
        }
        if (first) {
            list = os_u32(p + 8);
            if (!os_count_get(st, list, &remaining)) {
                xx_mem_free(p);
                return os_fail(st, "OneNote node list is not in the transaction log");
            }
            first = false;
        } else if (os_u32(p + 8) != list || os_u32(p + 12) != sequence) {
            xx_mem_free(p);
            return os_fail(st, "OneNote node list fragments are out of order");
        }
        sequence = os_u32(p + 12) + 1U;
        end = (uint32_t)cb - 20U;
        at = 16U;
        while (remaining && at + 4U <= end) {
            uint32_t h = os_u32(p + at), id = h & 0x3FFU, size = (h >> 10) & 0x1FFFU;
            if (id == 0xFFU || (!id && !size)) break;
            if (size < 4U || size > end - at) {
                xx_mem_free(p);
                return os_fail(st, "OneNote node size is out of range");
            }
            if (!os_node(st, p + at, size, id, (h >> 23) & 3U, (h >> 25) & 3U, (h >> 27) & 0xFU, depth)) {
                xx_mem_free(p);
                return false;
            }
            at += size;
            --remaining;
        }
        stp = os_u64(p + cb - 20U);
        cb = os_u32(p + cb - 12U);
        xx_mem_free(p);
        if (!remaining) return true;
    }
    return os_fail(st, "OneNote node list ends before its committed node count");
}
static const char *os_sniff(const uint8_t *h)
{
    if (h[0] == 0x89U && h[1] == 'P' && h[2] == 'N' && h[3] == 'G') return ".png";
    if (h[0] == 0xFFU && h[1] == 0xD8U) return ".jpg";
    if (!xx_rt_memcmp(h, "GIF8", 4U)) return ".gif";
    if (!xx_rt_memcmp(h, "%PDF", 4U)) return ".pdf";
    if (!xx_rt_memcmp(h, "PK\x03\x04", 4U)) return ".zip";
    if (h[0] == 0xD0U && h[1] == 0xCFU && h[2] == 0x11U && h[3] == 0xE0U) return ".ole";
    return ".bin";
}
static void os_guid_text(const uint8_t *g, char *out, size_t capacity)
{
    xx_rt_snprintf(out, capacity, "{%08x-%04x-%04x-%02x%02x-%02x%02x%02x%02x%02x%02x}", (unsigned)os_u32(g), (unsigned)(g[4] | (g[5] << 8)),
                   (unsigned)(g[6] | (g[7] << 8)), g[8], g[9], g[10], g[11], g[12], g[13], g[14], g[15]);
}
static bool os_emit(os_state *st, pm_stream *s, const os_ref *r)
{
    uint8_t head[44], foot[16];
    uint64_t length, footer_at;
    const char *ext = NULL;
    char name[64];
    uint32_t i;
    if (!os_chunk_ok(st, r->stp, r->cb) || r->cb < 52U || !pm_read(st->f, (int64_t)r->stp, head, sizeof(head)))
        return os_fail(st, "OneNote file data object outside the file");
    if (xx_rt_memcmp(head, os_guid_fdso_head, 16U)) return os_fail(st, "OneNote file data object header GUID mismatch");
    length = os_u64(head + 16);
    if (length > r->cb - 52U) return os_fail(st, "OneNote file data object length exceeds its chunk");
    footer_at = r->stp + ((36U + length + 7U) & ~(uint64_t)7U);
    if (footer_at + 16U != r->stp + r->cb || !pm_read(st->f, (int64_t)footer_at, foot, sizeof(foot)) || xx_rt_memcmp(foot, os_guid_fdso_foot, 16U))
        return os_fail(st, "OneNote file data object footer GUID mismatch");
    for (i = 0; i < st->n_decls; ++i)
        if (!xx_rt_memcmp(st->decls[i].guid, r->guid, 16U) && st->decls[i].ext[0]) {
            ext = st->decls[i].ext;
            break;
        }
    if (!ext) ext = length >= 4U ? os_sniff(head + 36) : ".bin";
    os_guid_text(r->guid, name, sizeof(name) - 16U);
    xx_rt_snprintf(name + xx_rt_strlen(name), 16U, "%s", ext);
    if (!pm_add(st->f, s, name, (int64_t)(r->stp + 36U), (int64_t)length)) return false;
    xx_rt_snprintf(s->items[s->count - 1U].name, sizeof(s->items[0].name), "%s", name);
    return true;
}
static bool pm_parse(Abstractformat *f, pm_stream *s, xx_pd_struct *pd)
{
    uint8_t h[OS_HEADER];
    xx_legacy_archive_info *r = (xx_legacy_archive_info *)f;
    int64_t total = pm_available(f);
    os_state st;
    uint32_t i;
    bool ok = false;
    r->number_of_records = 0;
    r->note = NULL;
    if (total < (int64_t)OS_HEADER || !pm_read(f, 0, h, sizeof(h))) return false;
    if ((xx_rt_memcmp(h, os_guid_one, 16U) && xx_rt_memcmp(h, os_guid_toc, 16U)) || xx_rt_memcmp(h + 0x30, os_guid_format, 16U)) return false;
    xx_mem_zero(&st, sizeof(st));
    st.f = f;
    st.pd = pd;
    st.total = (uint64_t)total;
    if (os_u64(h + 0xC4) != st.total) os_fail(&st, "OneNote file length differs from cbExpectedFileLength (truncated or extended)");
    else if (os_read_log(&st, os_u64(h + 0xA0), os_u32(h + 0xA8), os_u32(h + 0x60)) && os_walk(&st, os_u64(h + 0xAC), os_u32(h + 0xB4), 0)) {
        ok = true;
        for (i = 0; ok && i < st.n_refs; ++i) ok = os_emit(&st, s, &st.refs[i]);
        if (ok && !s->count) ok = os_fail(&st, xx_rt_memcmp(h, os_guid_toc, 16U) ? "OneNote section holds no embedded files"
                                                                                  : "OneNote table of contents holds no embedded files");
    }
    if (ok) {
        s->size = total;
        r->number_of_records = s->count;
    } else if (pd && st.why && !pd->last_error && !xx_pd_is_stopped(pd))
        xx_pd_set_error(pd, 1, st.why);
    xx_mem_free(st.counts);
    xx_mem_free(st.seen);
    xx_mem_free(st.decls);
    xx_mem_free(st.refs);
    return ok;
}
AC_DEFINE(onestore, XX_FILE_TYPE_ONESTORE, "one")
