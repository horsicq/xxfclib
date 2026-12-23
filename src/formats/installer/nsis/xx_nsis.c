/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * Bounded NSIS1/2/3 extract-file reader. Framing facts are defined by the
 * official NSIS Source/exehead/fileform.{h,c}; command-table facts also match
 * the project's MIT XArchive/installers/xnsis.cpp. No scripts execute.
 * Modified BZip2 decoding retains its own bzip2 license in this directory. */
#include "xxfclib/formats/installer/nsis/xx_nsis.h"
/* Installers of a hundred megabytes are ordinary: the whole-file blob may
 * grow to the default memory budget. Decoded payloads live outside it. */
#define AC_MAX_BYTES (256U * 1024U * 1024U)
#include "../../xx_legacy_archive.h"
#include "xxfclib/algo/deflate/xx_deflate.h"
#include "xxfclib/algo/lzma/xx_lzma.h"
#include "nsis_bzip2.h"
#include "nsis_deflate.h"
/* Methods: 0 stored, 1 NSIS raw DEFLATE, 2 LZMA, 3 bzip2, 4 early
 * bzip2 (randomization bit), 5 wrapped zlib sync-flush, 6 raw sync-flush. */
static uint8_t *ns_sync_input(ac_blob *b, const uint8_t *in, uint32_t packed, unsigned method, uint32_t *n, bool *hard)
{
    uint32_t skip = method == 5U ? 2U : 0U;
    uint8_t *p;
    if (packed < skip + 4U || packed > AC_MAX_BYTES - 2U ||
        (skip && (in[0] != 0x78U || (((unsigned)in[0] << 8U) | in[1]) % 31U || (in[1] & 32U))) ||
        xx_rt_memcmp(in + packed - 4U, "\0\0\xff\xff", 4U)) return NULL;
    *n = packed - skip + 2U;
    p = ac_alloc(b, *n);
    if (!p) {
        *hard = true;
        return NULL;
    }
    xx_rt_memcpy(p, in + skip, packed - skip);
    /* Historical NSIS stops at Z_SYNC_FLUSH. Append an empty final block to
     * let the shared RFC1951 decoder validate the complete stored framing. */
    p[*n - 2U] = 3U;
    p[*n - 1U] = 0U;
    return p;
}
typedef struct ns_alloc {
    uint64_t size;
} ns_alloc;
static void *ns_allocate(void *opaque, int items, int bytes)
{
    ac_blob *b = (ac_blob *)opaque;
    uint64_t n;
    ns_alloc *p;
    if (items < 0 || bytes < 0 || (n = (uint64_t)(unsigned)items * (unsigned)bytes) > AC_MAX_BYTES - sizeof(*p)) return NULL;
    p = (ns_alloc *)ac_alloc(b, (uint32_t)n + sizeof(*p));
    if (!p) return NULL;
    p->size = n + sizeof(*p);
    return p + 1;
}
static void ns_free(void *opaque, void *data)
{
    ns_alloc *p;
    if (!data) return;
    p = ((ns_alloc *)data) - 1;
    ac_release((ac_blob *)opaque, (uint8_t *)p, (uint32_t)p->size);
}
static bool ns_lzma(const uint8_t *p, uint32_t n)
{
    return n >= 7U && p[0] == 0x5DU && !p[1] && !p[2] && !p[5] && !(p[6] & 128U);
}
static bool ns_decode(ac_blob *b, const uint8_t *in, uint32_t packed, uint8_t *out, uint32_t cap, uint32_t *written, unsigned method)
{
    xx_io_device *src;
    size_t n = 0;
    bool ok = false;
    if (!ac_poll(b)) return false;
    if (!method) {
        if (packed > cap) return false;
        xx_rt_memcpy(out, in, packed);
        *written = packed;
        return true;
    }
    if (method == 1U) {
        xx_io_device *dst = xx_io_mem_open(out, cap);
        uint64_t total = 0;
        if (!dst) return false;
        ok = ns_inflate(b, in, packed, dst, &total);
        xx_io_close(dst);
        if (ok && total <= cap) *written = (uint32_t)total;
        return ok && total <= cap;
    }
    if (method == 3U || method == 4U) {
        nsis_bzstream z;
        int status = BZ_OK;
        uint32_t at = 0;
        xx_mem_zero(&z, sizeof(z));
        z.bzalloc = ns_allocate;
        z.bzfree = ns_free;
        z.opaque = b;
        if ((method == 4U ? nsis_BZ2_bzDecompressInitLegacy(&z) : nsis_BZ2_bzDecompressInit(&z, 0, 0)) != BZ_OK) return false;
        z.next_in = (unsigned char *)in;
        z.avail_in = packed;
        while (status == BZ_OK) {
            uint8_t extra;
            unsigned chunk = cap - at;
            unsigned before = z.avail_in;
            bool full = !chunk;
            if (chunk > 4096U) chunk = 4096U;
            if (!ac_poll(b)) {
                break;
            }
            if (full) chunk = 1U;
            z.next_out = full ? &extra : out + at;
            z.avail_out = chunk;
            status = nsis_BZ2_bzDecompress(&z);
            if (full && z.avail_out != chunk) {
                status = BZ_OUTBUFF_FULL;
                break;
            }
            if (!full) at += chunk - z.avail_out;
            if (status == BZ_OK && before == z.avail_in && chunk == z.avail_out) break;
        }
        ok = status == BZ_STREAM_END && !z.avail_in && ac_poll(b);
        nsis_BZ2_bzDecompressEnd(&z);
        if (ok) *written = at;
        return ok;
    }
    if (method == 2U) {
        if (packed >= 8U && in[0] <= 1U && ns_lzma(in + 1U, packed - 1U)) {
            if (in[0]) return ac_error(b, "NSIS BCJ filter is unsupported");
            ++in;
            --packed;
        }
        if (packed < 5U || b->used >= b->limit || (uint64_t)xx_data_get_u32(in + 1U, 4, 0, false) + 1024U * 1024U > b->limit - b->used) return false;
    }
    if (method == 2U) {
        ok = xx_lzma_decompress_memory(in + 5, packed - 5U, in, 5, -1, out, cap, &n);
    } else {
        uint32_t framed_n = 0;
        bool hard = false;
        uint8_t *framed = ns_sync_input(b, in, packed, method, &framed_n, &hard);
        if (!framed) return false;
        src = xx_io_mem_open_ro(framed, framed_n);
        if (!src) {
            ac_release(b, framed, framed_n);
            return false;
        }
        ok = xx_deflate_unpack_device_to_memory(src, 0, framed_n, out, cap, &n, false, b->pd);
        xx_io_close(src);
        ac_release(b, framed, framed_n);
    }
    if (ok && n <= cap && ac_poll(b)) {
        *written = (uint32_t)n;
        return true;
    }
    return false;
}
static unsigned ns_method(const uint8_t *p, uint32_t n)
{
    if (ns_lzma(p, n) || (n >= 8U && p[0] <= 1U && ns_lzma(p + 1U, n - 1U))) return 2U;
    if (n >= 2U && p[0] == 0x31U && p[1] < 14U) {
        return 3U;
    }
    if (n >= 6U && p[0] == 0x78U && (((unsigned)p[0] << 8U) | p[1]) % 31U == 0U && !(p[1] & 32U) &&
        !xx_rt_memcmp(p + n - 4U, "\0\0\xff\xff", 4U)) return 5U;
    if (n >= 4U && !xx_rt_memcmp(p + n - 4U, "\0\0\xff\xff", 4U)) return 6U;
    return 1U;
}
/* Forwards a decoder's output to the store and remembers a refused write: the
 * library decoders report one like a codec rejection, whatever its size. */
typedef struct ns_sink {
    xx_io_device device;
    xx_io_device *target;
    bool write_failed;
} ns_sink;
static ssize_t ns_sink_write(xx_io_device *self, const void *data, size_t n)
{
    ns_sink *sink = (ns_sink *)self->priv;
    size_t done = 0;
    while (done < n) {
        ssize_t k = sink->write_failed ? -1 : xx_io_write(sink->target, (const uint8_t *)data + done, n - done);
        if (k <= 0 || (size_t)k > n - done) {
            sink->write_failed = true;
            return -1;
        }
        done += (size_t)k;
    }
    return (ssize_t)n;
}
/* ns_decode into a device: for the solid stream and for compressed members,
 * whose decoded size is not framed, so that no fixed buffer bounds them. A
 * temporary device is RAM-backed under a memory-only scope and spills to
 * disk otherwise; the decoded bytes enter the memory budget only when they
 * are copied out as members. On failure *hard tells a refused budget, an
 * unsupported filter or a failed store (true) from input the codec rejects. */
static bool ns_decode_device_to(ac_blob *b, const uint8_t *in, uint32_t packed, xx_io_device *dst, unsigned method, uint64_t *total,
                                bool *hard)
{
    bool ok = false;
    *total = 0;
    if (!ac_poll(b)) return false;
    if (!method) {
        if (xx_io_write(dst, in, packed) != (ssize_t)packed) return false;
        *total = packed;
        return true;
    }
    if (method == 1U) return ns_inflate(b, in, packed, dst, total);
    if (method == 3U || method == 4U) {
        nsis_bzstream z;
        int status = BZ_OK;
        uint8_t chunk[4096];
        xx_mem_zero(&z, sizeof(z));
        z.bzalloc = ns_allocate;
        z.bzfree = ns_free;
        z.opaque = b;
        if ((method == 4U ? nsis_BZ2_bzDecompressInitLegacy(&z) : nsis_BZ2_bzDecompressInit(&z, 0, 0)) != BZ_OK) {
            *hard = true; /* only its allocation can fail */
            return false;
        }
        z.next_in = (unsigned char *)in;
        z.avail_in = packed;
        while (status == BZ_OK) {
            unsigned before = z.avail_in, produced;
            if (!ac_poll(b)) break;
            z.next_out = chunk;
            z.avail_out = (unsigned)sizeof(chunk);
            status = nsis_BZ2_bzDecompress(&z);
            produced = (unsigned)sizeof(chunk) - z.avail_out;
            if (produced && xx_io_write(dst, chunk, produced) != (ssize_t)produced) {
                nsis_BZ2_bzDecompressEnd(&z);
                return false;
            }
            *total += produced;
            if (status == BZ_OK && before == z.avail_in && !produced) break;
        }
        if (status == BZ_MEM_ERROR) *hard = true;
        ok = status == BZ_STREAM_END && !z.avail_in && ac_poll(b);
        nsis_BZ2_bzDecompressEnd(&z);
        return ok;
    }
    if (method == 2U) {
        if (packed >= 8U && in[0] <= 1U && ns_lzma(in + 1U, packed - 1U)) {
            if (in[0]) {
                *hard = true;
                return ac_error(b, "NSIS BCJ filter is unsupported");
            }
            ++in;
            --packed;
        }
        if (packed < 5U) return false;
        if (b->used >= b->limit || (uint64_t)xx_data_get_u32(in + 1U, 4, 0, false) + 1024U * 1024U > b->limit - b->used) {
            /* Bytes without an NSIS LZMA head declare no dictionary: that is
             * malformed input, not a refused budget. */
            if (ns_lzma(in, packed)) *hard = true;
            return false;
        }
        ok = xx_lzma_unpack_memory_to_device(in + 5, packed - 5U, in, 5, -1, dst, b->pd);
    } else {
        uint32_t framed_n = 0;
        size_t consumed = 0;
        uint8_t *framed = ns_sync_input(b, in, packed, method, &framed_n, hard);
        if (!framed) return false;
        ok = xx_deflate_unpack_memory_to_device_ex(framed, framed_n, dst, &consumed, false, b->pd) && consumed == framed_n;
        ac_release(b, framed, framed_n);
    }
    return ok && ac_poll(b);
}
static bool ns_decode_device(ac_blob *b, const uint8_t *in, uint32_t packed, xx_io_device *dst, unsigned method, uint64_t *total,
                             bool *hard)
{
    ns_sink sink;
    int64_t size, start_size = xx_io_total_size(dst);
    bool ok;
    *total = 0;
    *hard = false;
    if (start_size < 0 || xx_io_seek64(dst, 0, SEEK_END) != 0) {
        *hard = true;
        return false;
    }
    xx_mem_zero(&sink, sizeof(sink));
    sink.device.write = ns_sink_write;
    sink.device.priv = &sink;
    sink.target = dst;
    ok = ns_decode_device_to(b, in, packed, &sink.device, method, total, hard);
    if (sink.write_failed) *hard = true;
    if (!ok) return false;
    size = xx_io_total_size(dst);
    if (size < start_size) {
        *hard = true;
        return false;
    }
    *total = (uint64_t)(size - start_size);
    return true;
}
static bool ns_name(char name[96], const uint8_t *header, uint32_t strings, uint32_t end, uint32_t offset, bool unicode)
{
    uint32_t at;
    unsigned n = 0;
    if (offset > (end - strings) / (unicode ? 2U : 1U)) {
        return false;
    }
    at = strings + offset * (unicode ? 2U : 1U);
    while (at < end) {
        uint32_t value = unicode ? (at + 1U < end ? xx_data_get_u16(header + at, 2, 0, false) : UINT32_MAX) : header[at];
        at += unicode ? 2U : 1U;
        if (!value) {
            /* An empty name (a command whose target is one variable
             * instruction): a placeholder, since the member's ordinal prefix
             * keeps it distinct. */
            if (!n) xx_rt_memcpy(name, "unnamed", 8U);
            else name[n] = 0;
            return true;
        }
        if (n >= 90U) {
            /* Truncate the display leaf, but still validate termination. */
            continue;
        }
        /* Variable-expansion instructions are retained as safe placeholders;
         * output paths never execute or resolve installer variables. */
        name[n++] = (char)(value >= 32U && value <= 126U ? value : '_');
    }
    return false;
}
#include "nsis_layout.h"
/* Decoded payloads are read lazily from one temporary device per parse (the
 * solid stream, or the members decoded one after another), shared by the
 * members through a counted handle; nothing decoded enters the memory budget. */
typedef struct ns_store {
    xx_io_device *device;
    uint32_t refs;
} ns_store;
typedef struct ns_view {
    ns_store *store;
    uint64_t base;
} ns_view;
static ns_store *ns_store_open(void)
{
    ns_store *store = (ns_store *)xx_mem_calloc(1U, sizeof(*store));
    if (!store) return NULL;
    store->device = xx_io_temp_open();
    if (!store->device) {
        xx_mem_free(store);
        return NULL;
    }
    store->refs = 1U; /* the parser's own reference */
    return store;
}
static void ns_store_release(ns_store *store)
{
    if (store && --store->refs == 0U) {
        xx_io_close(store->device);
        xx_mem_free(store);
    }
}
static void ns_view_free(void *p)
{
    ns_view *v = (ns_view *)p;
    if (v) {
        ns_store_release(v->store);
        xx_mem_free(v);
    }
}
static bool ns_view_read(Abstractformat *f, pm_member *m, uint64_t position, void *buffer, size_t n, xx_pd_struct *pd)
{
    ns_view *v = (ns_view *)m->context;
    (void)f;
    if (!v || (pd && xx_pd_is_stopped(pd)) || position > (uint64_t)m->size || n > (uint64_t)m->size - position) return false;
    return n == 0U || xx_io_read_at(v->store->device, (int64_t)(v->base + position), buffer, n);
}
/* A member that is a window of the store. */
static bool ns_emit_view(Abstractformat *f, pm_stream *s, ac_blob *b, const char *name, ns_store *store, uint64_t base, uint64_t size, uint32_t packed, uint16_t method)
{
    const xx_var *v = ac_option(f, XX_META_ID_OPT_MAX_MEMBER_SIZE);
    ns_view *view;
    pm_member *m;
    if ((v && size > xx_var_get_u64(v)) || size > (uint64_t)INT64_MAX || !ac_emit(f, s, b, name, 0, 0)) return false;
    view = (ns_view *)xx_mem_calloc(1U, sizeof(*view));
    if (!view) return false;
    view->store = store;
    view->base = base;
    ++store->refs;
    m = &s->items[s->count - 1U];
    m->size = (int64_t)size;
    m->packed_size = packed;
    m->offset = -1;
    m->compression_method = method;
    m->read_range = ns_view_read;
    m->context = view;
    m->free_context = ns_view_free;
    return true;
}
/* Pre-NullsoftInst containers carry a plain header, 76-byte sections and
 * 24-byte commands. Names are NUL strings in the data block; a file frame is
 * one compression byte, a little-endian packed size and those packed bytes. */
static bool ns_parse_ancient(Abstractformat *f, pm_stream *s, ac_blob *b, uint32_t start)
{
    static const uint32_t section_offsets[2] = {0x544U, 0x8A0U};
    uint32_t header_size, following, end, expected, entries = 0, count = 0, k, i, matches = 0;
    const uint8_t *header, *data;
    uint32_t data_size;
    ns_store *store = NULL;
    bool ok = false;
    if (!ac_span(b, start, 28U)) return false;
    header_size = ns_u32(b->p + start + 20U);
    following = ns_u32(b->p + start + 24U);
    if (!header_size || header_size > 16U * 1024U * 1024U || following < header_size ||
        following > UINT32_MAX - 32U || !ac_span(b, start, following + 32U)) return false;
    end = start + 28U + following;
    expected = ns_u32(b->p + end);
    /* The ancient format uses zero to disable the outer checksum. */
    if (expected && ns_adler(b->p, end, 1U) != expected) return ac_error(b, "NSIS ancient Adler-32 mismatch");
    header = b->p + start + 28U;
    data = header + header_size;
    data_size = following - header_size;
    for (k = 0; k < 2U; ++k) {
        uint32_t section_at = section_offsets[k], sections, ee, n = 0;
        if (section_at + 4U > header_size) continue;
        sections = ns_u32(header + section_at);
        if (!sections || sections > 256U || sections > (header_size - section_at - 4U) / 76U) continue;
        ee = section_at + 4U + sections * 76U;
        for (i = 0; i < sections; ++i) {
            uint32_t c = ns_u32(header + section_at + 4U + i * 76U + 68U);
            if (c > 65535U - n) break;
            n += c;
        }
        if (i != sections || n > (header_size - ee) / 24U || ee + n * 24U != header_size) continue;
        for (i = 0; i < n; ++i)
            if (ns_u32(header + ee + i * 24U) > 100U) break;
        if (i != n) continue;
        entries = ee;
        count = n;
        ++matches;
    }
    if (matches != 1U) return false;
    for (i = 0; i < count; ++i) {
        const uint8_t *c = header + entries + i * 24U;
        uint32_t offset, packed;
        char name[96];
        if (!ac_poll(b)) goto done;
        if (ns_u32(c) != 1U) continue;
        offset = ns_u32(c + 12U);
        if (!ns_name(name, data, 0, data_size, ns_u32(c + 8U), false) ||
            offset > data_size || data_size - offset < 5U || data[offset] > 1U) goto done;
        packed = ns_u32(data + offset + 1U);
        if (packed > data_size - offset - 5U) goto done;
        if (!data[offset]) {
            if (!ac_emit(f, s, b, name, start + 28U + header_size + offset + 5U, packed)) goto done;
        } else {
            uint64_t total = 0, base;
            bool hard;
            if (!store && !(store = ns_store_open())) goto done;
            base = (uint64_t)xx_io_total_size(store->device);
            if (!ns_decode_device(b, data + offset + 5U, packed, store->device, 5U, &total, &hard) ||
                !ns_emit_view(f, s, b, name, store, base, total, packed, 5U)) goto done;
        }
    }
    ((xx_nsis *)f)->note = "Ancient NSIS extract-file commands; safe unresolved names; no installer execution";
    ok = true;
done:
    ns_store_release(store);
    return ok ? true : ac_error(b, "NSIS ancient member framing/codec invalid");
}
static bool ns_signature(const uint8_t *p)
{
    return ns_u32(p + 4U) == 0xDEADBEEFU &&
           (!xx_rt_memcmp(p + 8U, "NullsoftInst", 12U) || !xx_rt_memcmp(p + 8U, "NullSoftInst", 12U));
}
static bool ns_ancient_signature(const uint8_t *p)
{
    return ns_u32(p) == 0xDEADBEEFU && !xx_rt_memcmp(p + 4U, "nsisinstall", 12U) && ns_u32(p + 16U) == 0x0BADF00DU;
}
/* Modern (28-byte command) opcodes besides extract-file: SetOutPath is
 * CreateDirectory with a non-zero second parameter; WriteUninstaller carries
 * the name, the data offset and the patch size. */
#define NS_OP_CREATEDIR 11U
#define NS_OP_WRITEUNINSTALLER 62U
/* Two string-table offsets denote the same string. Repeat matching compares
 * at most NS_REPEAT_CHARS characters; longer equal prefixes count as
 * different (the command is then kept), so matching stays linear in the
 * number of commands. */
#define NS_REPEAT_CHARS 1024U
static bool ns_same_string(const uint8_t *h, const ns_layout *l, uint32_t a, uint32_t c)
{
    uint32_t w = l->unicode ? 2U : 1U, chars = (l->lang - l->strings) / w, i;
    if (a == c) return true;
    if (a >= chars || c >= chars) return false;
    for (i = 0; i < NS_REPEAT_CHARS && a + i < chars && c + i < chars; ++i) {
        uint32_t x = l->unicode ? xx_data_get_u16(h + l->strings + (a + i) * 2U, 2, 0, false) : h[l->strings + a + i];
        uint32_t y = l->unicode ? xx_data_get_u16(h + l->strings + (c + i) * 2U, 2, 0, false) : h[l->strings + c + i];
        if (x != y) return false;
        if (!x) return true;
    }
    return false;
}
/* A name the reference reader does not prefix with the SetOutPath directory:
 * one that starts with $INSTDIR, $EXEDIR, $TEMP or $PLUGINSDIR (variable
 * 21, 23, 25, 26; ANSI code 253 or 3 with two 7-bit digits, Unicode code 3
 * with a 7+7-bit word or Park code 0xE001 with a 15-bit word), a drive path
 * or a UNC path. */
static bool ns_absolute_name(const uint8_t *h, const ns_layout *l, uint32_t at)
{
    uint32_t w = l->unicode ? 2U : 1U, chars = (l->lang - l->strings) / w, c[3], i, var = UINT32_MAX;
    if (at >= chars || chars - at < 3U) return false;
    for (i = 0; i < 3U; ++i)
        c[i] = l->unicode ? xx_data_get_u16(h + l->strings + (at + i) * 2U, 2, 0, false) : h[l->strings + at + i];
    if (l->unicode) {
        if (c[0] == 3U && c[1]) var = (c[1] & 0x7FU) | (((c[1] >> 8U) & 0x7FU) << 7U);
        else if (c[0] == 0xE001U && c[1]) var = c[1] & 0x7FFFU;
    } else if ((c[0] == 253U || c[0] == 3U) && c[1] && c[2]) {
        var = (c[1] & 0x7FU) | ((c[2] & 0x7FU) << 7U);
    }
    if (var == 21U || var == 23U || var == 25U || var == 26U) return true;
    if (c[0] == '\\' && c[1] == '\\') return true;
    return ((c[0] >= 'a' && c[0] <= 'z') || (c[0] >= 'A' && c[0] <= 'Z')) && c[1] == ':';
}
/* The reference reader lists a file once per run of equal names on a data
 * block: it stable-sorts the commands by block offset and drops a command
 * whose name equals the one listed just before it (XArchive xnsis.cpp
 * _sortItems, lines 1671-1684), so names A, B, A on one block list A twice (measured on
 * Tencent QQPlayer 3.9: i18nu.dll, i18nu.dll.todo, i18nu.dll). Here a command
 * is a repeat when it names the same block as the previous emitted command of
 * that block key with the same name (the compiler shares identical data, e.g.
 * plug-ins extracted by several functions). The block key is the command
 * kind (extract-file or uninstaller), the block offset and, for an
 * uninstaller, the patch size, so a dropped command always has the bytes of
 * a listed member. Names compare as raw strings together with the raw string
 * of the SetOutPath in effect (UINT32_MAX: none, or an absolute name), at
 * most NS_REPEAT_CHARS characters each. An entry is recorded (replacing the
 * key's previous name) only once its member was emitted. Open addressing over
 * a mixed hash with at least twice as many slots as file commands; a lookup
 * inspects at most NS_REPEAT_PROBES slots and compares one entry, and a key
 * that finds no slot within the budget is kept and not recorded: the bound
 * can only cost a repeat, never a member. Each slot takes 20 bytes; at the
 * largest header (16 MiB, 599,186 commands) the table has 2^21 slots, 40 MiB
 * charged to the memory budget. */
#define NS_REPEAT_PROBES 64U
#define NS_KIND_FILE 1U
#define NS_KIND_UNINSTALLER 2U
typedef struct ns_seen {
    uint32_t pos, patch, name, dir, kind;
} ns_seen;
static uint32_t ns_mix(uint32_t h)
{
    h ^= h >> 16U;
    h *= 0x85EBCA6BU;
    h ^= h >> 13U;
    h *= 0xC2B2AE35U;
    h ^= h >> 16U;
    return h;
}
/* The slot holding the key, or a free slot for it; UINT32_MAX if neither is
 * within the probe budget. */
static uint32_t ns_seen_slot(const ns_seen *t, uint32_t cap, uint32_t kind, uint32_t pos, uint32_t patch)
{
    uint32_t k = ns_mix(pos ^ ns_mix(patch ^ (kind * 0x9E3779B9U))) & (cap - 1U), i;
    for (i = 0; i < NS_REPEAT_PROBES; ++i, k = (k + 1U) & (cap - 1U))
        if (!t[k].kind || (t[k].kind == kind && t[k].pos == pos && t[k].patch == patch)) return k;
    return UINT32_MAX;
}
static bool ns_seen_repeat(const ns_seen *t, uint32_t k, const uint8_t *h, const ns_layout *l, uint32_t name, uint32_t dir)
{
    return k != UINT32_MAX && t[k].kind && ns_same_string(h, l, t[k].name, name) &&
           (t[k].dir == dir || (t[k].dir != UINT32_MAX && dir != UINT32_MAX && ns_same_string(h, l, t[k].dir, dir)));
}
static void ns_seen_record(ns_seen *t, uint32_t k, uint32_t kind, uint32_t pos, uint32_t patch, uint32_t name, uint32_t dir)
{
    if (k == UINT32_MAX) return;
    t[k].kind = kind;
    t[k].pos = pos;
    t[k].patch = patch;
    t[k].name = name;
    t[k].dir = dir;
}
/* Outcome of one WriteUninstaller command: NS_SKIP, the command does not
 * reconstruct (framing, patch size, patch stream or codec) and nothing was
 * listed; NS_OK, a member was emitted; NS_FAIL, a resource, option, I/O or
 * cancellation failure that fails the parse as for any other member. */
typedef enum ns_result {
    NS_SKIP = 0,
    NS_OK = 1,
    NS_FAIL = 2
} ns_result;
/* An uninstaller patch stream is [len:u32][offset:u32][len bytes] edits
 * terminated by a zero length that must end the stream; every edit lies
 * inside the stub, which never grows. ns_patch_scan proves that grammar
 * without the stub, reading the 8-byte edit heads from memory (p) or from
 * the store (d at base); NS_FAIL only for a store read error. Both loops
 * poll cancellation every 4096 edits. Each edit read is charged to *budget,
 * the archive's remaining scan work; NS_SKIP when it is used up. */
static ns_result ns_patch_scan(ac_blob *b, const uint8_t *p, xx_io_device *d, uint64_t base, uint32_t n, uint32_t stub_n, uint32_t *budget)
{
    uint32_t at = 0, edits = 0;
    for (;;) {
        uint8_t head[8];
        uint32_t len, off, left = n - at;
        if (!(++edits & 4095U) && !ac_poll(b)) return NS_SKIP; /* the caller fails a cancellation */
        if (!*budget) return NS_SKIP;
        --*budget;
        if (left < 4U) return NS_SKIP;
        if (p) {
            xx_rt_memcpy(head, p + at, left < 8U ? 4U : 8U);
        } else if (!xx_io_read_at(d, (int64_t)(base + at), head, left < 8U ? 4U : 8U)) {
            return NS_FAIL;
        }
        len = ns_u32(head);
        if (!len) return left == 4U ? NS_OK : NS_SKIP;
        if (left < 8U) return NS_SKIP;
        off = ns_u32(head + 4U);
        if (len > left - 8U || off > stub_n || len > stub_n - off) return NS_SKIP;
        at += 8U + len;
    }
}
static bool ns_patch(ac_blob *b, uint8_t *stub, uint32_t stub_n, const uint8_t *p, uint32_t n)
{
    uint32_t edits = 0;
    for (;;) {
        uint32_t len, at;
        if (!(++edits & 4095U) && !ac_poll(b)) return false;
        if (n < 4U) return false;
        len = ns_u32(p);
        if (!len) return n == 4U;
        if (n < 8U) return false;
        at = ns_u32(p + 4U);
        p += 8U;
        n -= 8U;
        if (len > n || at > stub_n || len > stub_n - at) return false;
        xx_rt_memcpy(stub + at, p, len);
        p += len;
        n -= len;
    }
}
static bool ns_append(xx_io_device *d, const uint8_t *p, uint32_t n)
{
    return xx_io_seek64(d, 0, SEEK_END) == 0 && (!n || xx_io_write(d, p, n) == (ssize_t)n);
}
/* Copy a window of the store onto its end, in bounded chunks. */
static bool ns_copy_window(ac_blob *b, xx_io_device *d, uint64_t from, uint64_t n)
{
    uint8_t chunk[4096];
    while (n) {
        uint32_t k = n > sizeof(chunk) ? (uint32_t)sizeof(chunk) : (uint32_t)n;
        if (!ac_poll(b) || !xx_io_read_at(d, (int64_t)from, chunk, k) || !ns_append(d, chunk, k)) return false;
        from += k;
        n -= k;
    }
    return true;
}
/* The frame of one non-solid block [size:31|compressed:1][payload] at data
 * offset at: payload size and stored flag. */
static bool ns_frame(const uint8_t *data, uint32_t data_size, uint32_t at, uint32_t *packed, bool *stored)
{
    uint32_t field;
    if (at > data_size || data_size - at < 4U) return false;
    field = ns_u32(data + at);
    *packed = field & 0x7FFFFFFFU;
    *stored = !(field & 0x80000000U);
    return *packed <= data_size - at - 4U;
}
/* One non-solid block at data offset at. A stored payload stays in the file
 * (*base is data-relative); a compressed one is decoded onto the end of the
 * store. *next follows the block. NS_SKIP: bad framing or a codec rejection.
 * NS_FAIL: the memory budget refuses the decoder, its filter is unsupported,
 * or the store cannot be written. */
static ns_result ns_block(ac_blob *b, const uint8_t *data, uint32_t data_size, uint32_t at, unsigned method, ns_store **store,
                          bool *stored, uint64_t *base, uint64_t *total, uint32_t *packed, uint32_t *next, unsigned *used)
{
    bool hard = false;
    if (!ns_frame(data, data_size, at, packed, stored)) return NS_SKIP;
    *next = at + 4U + *packed;
    if (*stored) {
        *base = (uint64_t)at + 4U;
        *total = *packed;
        return NS_OK;
    }
    *used = method ? method : ns_method(data + at + 4U, *packed);
    if (!*store && !(*store = ns_store_open())) return NS_FAIL;
    *base = (uint64_t)xx_io_total_size((*store)->device);
    if (ns_decode_device(b, data + at + 4U, *packed, (*store)->device, *used, total, &hard)) return NS_OK;
    return hard ? NS_FAIL : NS_SKIP;
}
/* Per-parse uninstaller state. A reconstruction (one data offset and patch
 * size) is written to the store once; further commands naming the same
 * block (several WriteUninstaller names) list views of it. Three bounds, all
 * leaving later commands unlisted without an error: at most
 * NS_MAX_UNINSTALLERS reconstructions start (counted once the patch stream
 * and the tail framing are proven; after the last one no further patch is
 * looked at), at most NS_MAX_UNINSTALLER_DECODES compressed first blocks are
 * decoded to look for a patch stream, and at most NS_MAX_PATCH_EDITS edits
 * are read by all patch scans together, also in stored and solid blocks. */
#define NS_MAX_UNINSTALLERS 16U
#define NS_MAX_UNINSTALLER_DECODES 64U
#define NS_MAX_PATCH_EDITS (1024U * 1024U)
typedef struct ns_rebuilt {
    uint64_t base, size;
    uint32_t at, patch, packed;
    unsigned method;
} ns_rebuilt;
typedef struct ns_uninstallers {
    ns_rebuilt done[NS_MAX_UNINSTALLERS];
    uint32_t count, decodes, started, edits; /* edits: scan budget left */
} ns_uninstallers;
/* WriteUninstaller. With a zero patch size the block at the data offset is
 * the uninstaller itself. Otherwise that block is the patch stream (exactly
 * patch-size bytes) for a copy of the installer's PE stub, the bytes in front
 * of the first header, and the next block is the uninstaller's own archive,
 * appended after the patched stub. In a solid stream the second block must
 * not be empty. The structure (patch size, patch grammar, tail framing) is
 * proven before anything is allocated, counted or checked against options,
 * so a command that is no uninstaller is skipped under any options. Then the
 * maximum member size is checked before the stub and the tail are written
 * (for a compressed non-solid tail, whose size is known only once decoded,
 * the stub alone first, the whole member when it is listed); the stub copy
 * and the patch are the only allocations and stay within the budget. */
static ns_result ns_uninstaller(Abstractformat *f, pm_stream *s, ac_blob *b, const char *name, uint32_t start, uint32_t frame,
                                const uint8_t *data, uint32_t data_size, uint32_t at, uint32_t patch_size, bool non_solid,
                                unsigned method, ns_store **store, uint64_t solid_total, ns_uninstallers *u)
{
    const xx_var *v = ac_option(f, XX_META_ID_OPT_MAX_MEMBER_SIZE);
    uint64_t max = v ? xx_var_get_u64(v) : UINT64_MAX;
    uint8_t *owned = NULL, *stub = NULL;
    const uint8_t *patch = NULL;
    uint64_t patch_base = 0, patch_n = 0, tail_base = 0, tail_n = 0, base;
    uint32_t packed = 0, tail_packed = 0, tail_frame = 0, next = 0, i;
    bool stored = false, tail_stored = false;
    unsigned used = method;
    ns_result r;
    for (i = 0; i < u->count; ++i) {
        const ns_rebuilt *d = &u->done[i];
        if (d->at == at && d->patch == patch_size)
            return ns_emit_view(f, s, b, name, *store, d->base, d->size, d->packed, (uint16_t)d->method) ? NS_OK : NS_FAIL;
    }
    if (patch_size && u->started >= NS_MAX_UNINSTALLERS) return NS_SKIP;
    /* The first block: in the file, in the solid stream, or decoded. */
    if (non_solid) {
        if (!ns_frame(data, data_size, at, &packed, &stored)) return NS_SKIP;
        if (!stored) {
            if (u->decodes >= NS_MAX_UNINSTALLER_DECODES) return NS_SKIP;
            ++u->decodes;
        }
        r = ns_block(b, data, data_size, at, method, store, &stored, &patch_base, &patch_n, &packed, &next, &used);
        if (r != NS_OK) return r;
        if (!patch_size) {
            if (stored) return ac_emit(f, s, b, name, start + frame + (uint32_t)patch_base, packed) ? NS_OK : NS_FAIL;
            return ns_emit_view(f, s, b, name, *store, patch_base, patch_n, packed, (uint16_t)used) ? NS_OK : NS_FAIL;
        }
    } else {
        uint8_t declared[4];
        if ((uint64_t)at > solid_total || solid_total - at < 4U) return NS_SKIP;
        if (!xx_io_read_at((*store)->device, at, declared, 4U)) return NS_FAIL;
        patch_n = ns_u32(declared);
        patch_base = (uint64_t)at + 4U;
        if (patch_n > solid_total - patch_base) return NS_SKIP;
        if (!patch_size) return ns_emit_view(f, s, b, name, *store, patch_base, patch_n, 0U, (uint16_t)method) ? NS_OK : NS_FAIL;
    }
    /* Structural proof. A bare script stream (no stub) has nothing to patch. */
    if (patch_n != patch_size || !start) return NS_SKIP;
    if (stored) patch = data + patch_base;
    r = ns_patch_scan(b, patch, *store ? (*store)->device : NULL, patch_base, patch_size, start, &u->edits);
    if (r != NS_OK) return r;
    if (non_solid) {
        if (!ns_frame(data, data_size, next, &tail_frame, &tail_stored)) return NS_SKIP;
    } else {
        uint8_t declared[4];
        uint64_t second = patch_base + patch_n;
        if (solid_total - second < 4U) return NS_SKIP;
        if (!xx_io_read_at((*store)->device, (int64_t)second, declared, 4U)) return NS_FAIL;
        tail_n = ns_u32(declared);
        tail_base = second + 4U;
        if (!tail_n || tail_n > solid_total - tail_base) return NS_SKIP;
    }
    /* A reconstruction starts: count it, then apply options and budget. */
    ++u->started;
    if (start > max || (!non_solid && tail_n > max - start) || (non_solid && tail_stored && tail_frame > max - start)) return NS_FAIL;
    r = NS_FAIL;
    if (!stored) {
        if (!(owned = ac_alloc(b, patch_size))) return NS_FAIL;
        if (!xx_io_read_at((*store)->device, (int64_t)patch_base, owned, patch_size)) goto done;
        patch = owned;
    }
    if (!(stub = ac_alloc(b, start))) goto done;
    xx_rt_memcpy(stub, b->p, start);
    if (!ns_patch(b, stub, start, patch, patch_size)) goto done; /* proven: only a cancellation */
    if (!*store && !(*store = ns_store_open())) goto done;
    base = (uint64_t)xx_io_total_size((*store)->device);
    if (!ns_append((*store)->device, stub, start)) goto done;
    if (non_solid) {
        uint64_t decoded_at;
        r = ns_block(b, data, data_size, next, method, store, &tail_stored, &decoded_at, &tail_n, &tail_packed, &next, &used);
        if (r != NS_OK) goto done;
        r = NS_FAIL;
        if (tail_stored) {
            if (!ns_append((*store)->device, data + decoded_at, (uint32_t)tail_n)) goto done;
        } else if (decoded_at != base + start) {
            goto done;
        }
    } else if (!ns_copy_window(b, (*store)->device, tail_base, tail_n)) {
        goto done;
    }
    /* After a reconstruction, a refused member (size option, member count,
     * memory) fails the parse like any other member. */
    if (!ns_emit_view(f, s, b, name, *store, base, (uint64_t)start + tail_n, packed + tail_packed, (uint16_t)used)) goto done;
    u->done[u->count].base = base;
    u->done[u->count].size = (uint64_t)start + tail_n;
    u->done[u->count].at = at;
    u->done[u->count].patch = patch_size;
    u->done[u->count].packed = packed + tail_packed;
    u->done[u->count].method = used;
    ++u->count;
    r = NS_OK;
done:
    ac_release(b, stub, start);
    ac_release(b, owned, patch_size);
    return r;
}
/* The data after the header is a chain of [length][bytes] blocks (non-solid:
 * [size:31|compressed:1][payload] in the file; solid: in the decoded stream).
 * True when the chain from at ends exactly at end. At most NS_MAX_TILE_BLOCKS
 * blocks are walked. */
#define NS_MAX_TILE_BLOCKS (1024U * 1024U)
static bool ns_blocks_tile(ac_blob *b, const uint8_t *data, xx_io_device *d, uint64_t at, uint64_t end, bool non_solid)
{
    uint32_t steps = 0;
    while (at < end) {
        uint8_t word[4];
        uint32_t n;
        if (++steps > NS_MAX_TILE_BLOCKS || (!(steps & 4095U) && !ac_poll(b)) || end - at < 4U) return false;
        if (non_solid) {
            n = ns_u32(data + at) & 0x7FFFFFFFU;
        } else {
            if (!d || !xx_io_read_at(d, (int64_t)at, word, 4U)) return false;
            n = ns_u32(word);
        }
        if (n > end - at - 4U) return false;
        at += 4U + n;
    }
    return at == end;
}
/* The 32-byte-command fork names its files through a variable set just
 * before ($R0 = "$COMMONFILES\\AOL\\x.dll"). For display names only, the last
 * plain StrCpy (opcode 25, no length or start) of each of the first
 * NS_TRACKED_VARS variables is followed in script order; no code runs. */
#define NS_TRACKED_VARS 32U
#define NS_OP_ASSIGNVAR 25U
/* The variable a string consists of (ANSI code 253 and two 7-bit digits), or
 * UINT32_MAX. */
static uint32_t ns_single_var(const uint8_t *h, const ns_layout *l, uint32_t at)
{
    const uint8_t *p;
    if (l->unicode || at >= l->lang - l->strings || l->lang - l->strings - at < 4U) return UINT32_MAX;
    p = h + l->strings + at;
    if (p[0] != 253U || !(p[1] & 0x80U) || !(p[2] & 0x80U) || p[3]) return UINT32_MAX;
    return (p[1] & 0x7FU) | ((uint32_t)(p[2] & 0x7FU) << 7U);
}
static bool ns_parse(Abstractformat *f, pm_stream *s, ac_blob *b)
{
    uint32_t start = 0, flags, size, header_size, data_size, pos = 0, header_packed, header_n = 0, i, frame = 28U, header_at = 0;
    uint64_t solid_total = 0;
    ns_store *store = NULL;
    uint8_t *header = NULL;
    ns_seen *seen = NULL;
    ns_uninstallers uninstallers;
    uint32_t seen_cap = 0, dir = UINT32_MAX;
    bool non_solid, crc = false, tail, extended = false, script, crc_mismatch = false;
    uint32_t vars[NS_TRACKED_VARS];
    unsigned method = 0;
    const uint8_t *data;
    ns_layout layout;
    const char *failure = "NSIS header layout invalid/unsupported";
    xx_mem_zero(&uninstallers, sizeof(uninstallers));
    uninstallers.edits = NS_MAX_PATCH_EDITS;
    if (b->n < 32U) return false;
    if (b->p[0] == 'M' && b->p[1] == 'Z') {
        bool found = false;
        for (start = 512U; start <= b->n - 32U; start += 512U) {
            if (!ac_poll(b)) return false;
            if (ns_signature(b->p + start) || ns_ancient_signature(b->p + start)) {
                found = true;
                break;
            }
        }
        if (!found) return false;
    }
    if (ns_ancient_signature(b->p + start)) return ns_parse_ancient(f, s, b, start);
    if (!ns_signature(b->p + start)) return false;
    flags = ns_u32(b->p + start);
    header_size = ns_u32(b->p + start + 20U);
    size = ns_u32(b->p + start + 24U);
    tail = b->p[start + 12U] == 'S';
    if (flags & ~15U) return false;
    if (tail) {
        frame = 32U;
        header_at = size;
        size = ns_u32(b->p + start + 28U);
    }
    if (size < 32U || !header_size || header_size > 16U * 1024U * 1024U || !ac_span(b, start, size)) return false;
    data = b->p + start + frame;
    data_size = size - frame;
    if (data_size < 4U) return false;
    header_packed = ns_u32(data);
    /* An observed LZMA fork inserts an opaque word at +20. Authenticate both
     * shifted lengths, the decoded modern header, and the ordinary CRC. */
    if (!tail && data_size >= 12U && !ns_lzma(data, data_size) && ns_lzma(data + 4U, data_size - 4U) &&
        !(header_packed & 0x80000000U) && header_packed != header_size) {
        header_size = size;
        size = ns_u32(b->p + start + 28U);
        frame = 32U;
        if (!header_size || header_size > 16U * 1024U * 1024U || size < 36U || !ac_span(b, start, size)) return false;
        data = b->p + start + frame;
        data_size = size - frame;
        header_packed = ns_u32(data);
        extended = true;
    }
    header = ac_alloc(b, header_size);
    if (!header) return false;
    if (tail) {
        crc = (flags & 1U) != 0U;
        if (crc) {
            if (data_size < 4U) goto fail;
            data_size -= 4U;
        }
        if (header_at > data_size || data_size - header_at < 4U) goto fail;
        header_packed = ns_u32(data + header_at);
        if (!(header_packed & 0x80000000U) || (header_packed & 0x7FFFFFFFU) != data_size - header_at - 4U) goto fail;
        method = 5U;
        if (!ns_decode(b, data + header_at + 4U, header_packed & 0x7FFFFFFFU, header, header_size, &header_n, method) ||
            header_n != header_size || !ns_header_layout(header, header_n, &layout) || layout.modern || layout.width != 24U ||
            (layout.opcode != 14U && layout.opcode != 5U)) goto fail;
        non_solid = true;
    } else {
        /* Solid LZMA properties and either bzip2 grammar take precedence over
         * the framing high bit, which may also occur in these signatures. */
        non_solid = header_packed == header_size ||
            ((header_packed & 0x80000000U) && !ns_lzma(data, data_size) &&
             !(data_size >= 8U && data[0] <= 1U && ns_lzma(data + 1U, data_size - 1U)) &&
             !(data[0] == 0x31U && data[1] < 14U));
        if (non_solid) {
            uint32_t packed = header_packed & 0x7FFFFFFFU;
            if (packed > data_size - 4U) goto fail;
            method = ns_method(data + 4U, packed);
            if (!(header_packed & 0x80000000U)) method = 0U;
            if (!ns_decode(b, data + 4U, packed, header, header_size, &header_n, method)) {
                if (method != 3U || !ns_decode(b, data + 4U, packed, header, header_size, &header_n, 4U)) goto fail;
                method = 4U;
            }
            if (header_n != header_size || !ns_header_layout(header, header_n, &layout)) goto fail;
            pos = 4U + packed;
            crc = layout.modern ? ((flags & 8U) || !(flags & 4U)) : ((flags & 1U) != 0U);
        } else {
            unsigned attempt;
            bool decoded = false, hard;
            for (attempt = 0; attempt < 4U; ++attempt) {
                uint32_t cut = attempt < 2U ? 4U : 0U;
                uint8_t declared[4];
                if (data_size <= cut || !ac_poll(b)) continue;
                method = ns_method(data, data_size - cut);
                if (attempt & 1U) {
                    if (method != 3U) continue;
                    method = 4U;
                }
                ns_store_release(store);
                store = ns_store_open();
                if (!store) goto fail;
                if (!ns_decode_device(b, data, data_size - cut, store->device, method, &solid_total, &hard) ||
                    solid_total < 4U + (uint64_t)header_size || solid_total > UINT32_MAX ||
                    !xx_io_read_at(store->device, 0, declared, 4U) || ns_u32(declared) != header_size ||
                    !xx_io_read_at(store->device, 4, header, header_size) || !ns_header_layout(header, header_size, &layout)) continue;
                crc = layout.modern ? ((flags & 8U) || !(flags & 4U)) : ((flags & 1U) != 0U);
                if (cut != (crc ? 4U : 0U)) continue;
                decoded = true;
                break;
            }
            if (!decoded) {
                failure = "NSIS solid stream decode failed";
                goto fail;
            }
            header_n = header_size;
            pos = 4U + header_size;
        }
        if (crc) {
            if (data_size < 4U) goto fail;
            data_size -= 4U;
        }
    }
    if ((!layout.modern && (flags & ~7U)) || (method == 6U && !layout.sync) ||
        (extended && (!layout.modern || non_solid || method != 2U || !crc))) goto fail;
    if (crc) {
        uint32_t expected = ns_u32(b->p + start + size - 4U), actual;
        uint32_t check_start = start ? 512U : 0U;
        actual = method == 5U ? ns_adler(b->p, start + size - 4U, 0U) :
            (ac_crc32(b->p + check_start, start + size - 4U - check_start, UINT32_MAX) ^ UINT32_MAX);
        /* An uninstaller (FH_FLAGS_UNINSTALL, bit 0 of a modern first header)
         * is not written by the compiler but by the installer at install
         * time, from the installer's own PE stub plus patch blocks, and it is
         * often changed again afterwards (re-signed, resources edited), so its
         * stored CRC can disagree with the bytes in front of it while the
         * script and every member still decode and verify.  Two such corpus
         * uninstallers carry the same data and the same stored CRC, and neither
         * matches any plain range of the file.  The reference reader does not
         * check this CRC at all.  For an uninstaller the mismatch is tolerated;
         * the decoded header layout and the member framing and codecs below
         * still have to hold.  An installer's CRC stays authoritative. */
        if (actual != expected && !(layout.modern && (flags & 1U))) {
            /* A modern installer whose PE stub was edited after the build
             * (PortableApps.com launchers get their icons replaced) keeps the
             * old CRC. It is accepted only on structural proof, checked once
             * the members are listed: every listed compressed block has
             * decoded and the length-prefixed blocks after the header tile
             * the data exactly (ns_blocks_tile), which damaged or truncated
             * data does not do. Legacy layouts and the LZMA fork above keep
             * the checksum authoritative, and so do non-solid installers: a
             * changed byte in one of their blocks (stored, or LZMA, which has
             * no check of its own) would pass unseen. */
            if (!layout.modern || extended || non_solid) {
                failure = "NSIS archive checksum mismatch";
                goto fail;
            }
            crc_mismatch = true;
        }
    }
    for (i = 0; i < NS_TRACKED_VARS; ++i) vars[i] = UINT32_MAX;
    /* The reference command set (28-byte commands, extract-file opcode 20)
     * adds the uninstaller and lists each data block once per name. */
    script = layout.modern && (layout.width == 28U || layout.width == 32U) && layout.opcode == 20U;
    if (script) {
        uint32_t files = 0;
        for (i = 0; i < layout.count; ++i) {
            uint32_t op = ns_u32(header + layout.entries + i * layout.width);
            if (!(i & 4095U) && !ac_poll(b)) goto fail;
            if (op == layout.opcode || op == NS_OP_WRITEUNINSTALLER) ++files;
        }
        seen_cap = 16U;
        while (seen_cap < 2U * files + 1U) seen_cap *= 2U;
        failure = "NSIS file-command table exceeds the memory limit";
        if (files && !(seen = (ns_seen *)(void *)ac_alloc(b, seen_cap * (uint32_t)sizeof(ns_seen)))) goto fail;
        if (seen) xx_mem_zero(seen, seen_cap * sizeof(ns_seen));
    }
    for (i = 0; i < layout.count; ++i) {
        const uint8_t *command = header + layout.entries + i * layout.width;
        char name[96];
        uint32_t offset, packed, n, at, op = ns_u32(command);
        failure = "NSIS extract-file command/name/payload invalid";
        if (!ac_poll(b)) goto fail;
        if (script && op == NS_OP_CREATEDIR) {
            if (ns_u32(command + 8U)) dir = ns_u32(command + 4U);
            continue;
        }
        if (script && op == NS_OP_WRITEUNINSTALLER) {
            /* Builds with a shifted opcode table (logging, Park variants)
             * reuse 62 for other commands; the reference reader then lists a
             * member it cannot unpack. An uninstaller that does not
             * reconstruct (name, framing, patch size, patch stream or codec)
             * is skipped and leaves no repeat entry and no error; resource,
             * option, I/O and cancellation failures fail the parse. */
            uint32_t name_at = ns_u32(command + 4U), patch = ns_u32(command + 12U), key_dir, k;
            ns_result r;
            offset = ns_u32(command + 8U);
            if (!ns_name(name, header, layout.strings, layout.lang, name_at, layout.unicode) ||
                (non_solid ? pos > data_size || offset > data_size - pos : (uint64_t)offset > solid_total - pos)) continue;
            key_dir = ns_absolute_name(header, &layout, name_at) ? UINT32_MAX : dir;
            k = ns_seen_slot(seen, seen_cap, NS_KIND_UNINSTALLER, offset, patch);
            if (ns_seen_repeat(seen, k, header, &layout, name_at, key_dir)) continue;
            failure = "NSIS uninstaller reconstruction failed";
            r = ns_uninstaller(f, s, b, name, start, frame, data, data_size, pos + offset, patch, non_solid, method, &store,
                               solid_total, &uninstallers);
            if (r == NS_SKIP && !ac_poll(b)) r = NS_FAIL;
            if (r == NS_FAIL) goto fail;
            if (r == NS_OK) ns_seen_record(seen, k, NS_KIND_UNINSTALLER, offset, patch, name_at, key_dir);
            continue;
        }
        if (layout.width == 32U && op == NS_OP_ASSIGNVAR && ns_u32(command + 4U) < NS_TRACKED_VARS && !ns_u32(command + 12U) && !ns_u32(command + 16U)) {
            uint32_t from = ns_single_var(header, &layout, ns_u32(command + 8U));
            vars[ns_u32(command + 4U)] = from == UINT32_MAX ? ns_u32(command + 8U) : from < NS_TRACKED_VARS ? vars[from] : UINT32_MAX;
            continue;
        }
        if (op != layout.opcode) continue;
        {
            uint32_t name_at = ns_u32(command + 8U), var = layout.width == 32U ? ns_single_var(header, &layout, name_at) : UINT32_MAX;
            if (var < NS_TRACKED_VARS && vars[var] != UINT32_MAX && vars[var] < layout.lang - layout.strings && header[layout.strings + vars[var]] &&
                ns_name(name, header, layout.strings, layout.lang, vars[var], false)) {
                /* resolved through the tracked variable */
            } else if (!ns_name(name, header, layout.strings, layout.lang, name_at, layout.unicode)) goto fail;
        }
        offset = ns_u32(command + 12U);
        if (script) {
            /* An extract-file member that is not emitted fails the parse, so
             * recording it here is the same as recording it after emission. */
            uint32_t name_at = ns_u32(command + 8U), key_dir = ns_absolute_name(header, &layout, name_at) ? UINT32_MAX : dir;
            uint32_t k = ns_seen_slot(seen, seen_cap, NS_KIND_FILE, offset, 0U);
            if (ns_seen_repeat(seen, k, header, &layout, name_at, key_dir)) continue;
            ns_seen_record(seen, k, NS_KIND_FILE, offset, 0U, name_at, key_dir);
        }
        if (non_solid) {
            if (pos > data_size || offset > data_size - pos || data_size - pos - offset < 4U) goto fail;
            at = pos + offset;
            packed = ns_u32(data + at);
            n = packed & 0x7FFFFFFFU;
            if (n > data_size - at - 4U) goto fail;
            if (!(packed & 0x80000000U)) {
                if (!ac_emit(f, s, b, name, start + frame + at + 4U, n)) goto fail;
                continue;
            }
            {
                uint64_t total = 0, base;
                bool hard;
                unsigned member_method = method ? method : ns_method(data + at + 4U, n);
                if (!store && !(store = ns_store_open())) goto fail;
                base = (uint64_t)xx_io_total_size(store->device);
                if (!ns_decode_device(b, data + at + 4U, n, store->device, member_method, &total, &hard) ||
                    !ns_emit_view(f, s, b, name, store, base, total, n, (uint16_t)member_method)) goto fail;
            }
        } else {
            uint8_t declared[4];
            if ((uint64_t)offset > solid_total - pos || solid_total - pos - offset < 4U) goto fail;
            at = pos + offset;
            if (!xx_io_read_at(store->device, at, declared, 4U)) goto fail;
            n = ns_u32(declared);
            if ((uint64_t)n > solid_total - at - 4U ||
                !ns_emit_view(f, s, b, name, store, (uint64_t)at + 4U, n, 0U, (uint16_t)method)) goto fail;
        }
    }
    /* The 236-byte legacy header can reserve a bitmap before any script file
     * frames. A script consisting only of setup/logging commands still owns
     * that payload. Expose it when there are no extract-file members; keep
     * the established member set for scripts that already extract files. */
    if (!s->count && !non_solid && !layout.modern && layout.width == 24U && layout.opcode == 20U &&
        header_size >= 236U && layout.entries == 236U + ns_u32(header + 224U) * 20U &&
        ns_u32(header + 212U) && ns_u32(header + 216U)) {
        uint8_t declared[4], dib[40];
        uint32_t n;
        char name[96];
        failure = "NSIS reserved bitmap framing invalid";
        if (solid_total < pos || solid_total - pos < 4U ||
            !xx_io_read_at(store->device, pos, declared, 4U)) goto fail;
        n = ns_u32(declared);
        if (n != ns_u32(header + 216U) || n < sizeof(dib) || n > solid_total - pos - 4U ||
            !xx_io_read_at(store->device, (uint64_t)pos + 4U, dib, sizeof(dib)) ||
            ns_u32(dib) != 40U || !ns_u32(dib + 4U) || !ns_u32(dib + 8U) ||
            xx_data_get_u16(dib + 12U, 2, 0, false) != 1U ||
            (xx_data_get_u16(dib + 14U, 2, 0, false) != 1U &&
             xx_data_get_u16(dib + 14U, 2, 0, false) != 4U &&
             xx_data_get_u16(dib + 14U, 2, 0, false) != 8U &&
             xx_data_get_u16(dib + 14U, 2, 0, false) != 24U &&
             xx_data_get_u16(dib + 14U, 2, 0, false) != 32U) ||
            !ns_name(name, header, layout.strings, layout.lang, 0U, false) ||
            !ns_emit_view(f, s, b, name, store, (uint64_t)pos + 4U, n, 0U, (uint16_t)method)) goto fail;
    }
    ((xx_nsis *)f)->note = "NSIS1/2/3 files and legacy reserved bitmap; validated framing/codecs; safe unresolved names; no installer execution";
    if (crc_mismatch) {
        /* See the checksum test. */
        if (!ns_blocks_tile(b, data, store ? store->device : NULL, pos, non_solid ? (uint64_t)data_size : solid_total, non_solid)) {
            failure = "NSIS archive checksum mismatch";
            goto fail;
        }
        ((xx_nsis *)f)->note = "NSIS installer CRC mismatch (the stub was changed after the build); the listed blocks decoded and the data blocks tile the data exactly";
    }
    ns_store_release(store);
    ac_release(b, (uint8_t *)seen, seen_cap * (uint32_t)sizeof(ns_seen));
    ac_release(b, header, header_size);
    /* A fully validated uninstall script may contain no extract-file commands. */
    return true;
fail:
    ns_store_release(store);
    ac_release(b, (uint8_t *)seen, seen_cap * (uint32_t)sizeof(ns_seen));
    ac_release(b, header, header_size);
    return ac_error(b, failure);
}
AC_PARSE(ns_parse)
AC_DEFINE(nsis, XX_FILE_TYPE_NSIS, "exe")
