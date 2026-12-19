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
static uint8_t *ns_sync_input(ac_blob *b, const uint8_t *in, uint32_t packed, unsigned method, uint32_t *n)
{
    uint32_t skip = method == 5U ? 2U : 0U;
    uint8_t *p;
    if (packed < skip + 4U || packed > AC_MAX_BYTES - 2U ||
        (skip && (in[0] != 0x78U || (((unsigned)in[0] << 8U) | in[1]) % 31U || (in[1] & 32U))) ||
        xx_rt_memcmp(in + packed - 4U, "\0\0\xff\xff", 4U)) return NULL;
    *n = packed - skip + 2U;
    p = ac_alloc(b, *n);
    if (!p) return NULL;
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
        uint8_t *framed = ns_sync_input(b, in, packed, method, &framed_n);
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
/* ns_decode into a device: for the solid stream and for compressed members,
 * whose decoded size is not framed, so that no fixed buffer bounds them. A
 * temporary device is RAM-backed under a memory-only scope and spills to
 * disk otherwise; the decoded bytes enter the memory budget only when they
 * are copied out as members. */
static bool ns_decode_device(ac_blob *b, const uint8_t *in, uint32_t packed, xx_io_device *dst, unsigned method, uint64_t *total)
{
    bool ok = false;
    int64_t size, start_size = xx_io_total_size(dst);
    *total = 0;
    if (start_size < 0 || xx_io_seek64(dst, 0, SEEK_END) != 0 || !ac_poll(b)) return false;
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
        if ((method == 4U ? nsis_BZ2_bzDecompressInitLegacy(&z) : nsis_BZ2_bzDecompressInit(&z, 0, 0)) != BZ_OK) return false;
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
        ok = status == BZ_STREAM_END && !z.avail_in && ac_poll(b);
        nsis_BZ2_bzDecompressEnd(&z);
        return ok;
    }
    if (method == 2U) {
        if (packed >= 8U && in[0] <= 1U && ns_lzma(in + 1U, packed - 1U)) {
            if (in[0]) return ac_error(b, "NSIS BCJ filter is unsupported");
            ++in;
            --packed;
        }
        if (packed < 5U || b->used >= b->limit || (uint64_t)xx_data_get_u32(in + 1U, 4, 0, false) + 1024U * 1024U > b->limit - b->used) return false;
        ok = xx_lzma_unpack_memory_to_device(in + 5, packed - 5U, in, 5, -1, dst, b->pd);
    } else {
        uint32_t framed_n = 0;
        size_t consumed = 0;
        uint8_t *framed = ns_sync_input(b, in, packed, method, &framed_n);
        if (!framed) return false;
        ok = xx_deflate_unpack_memory_to_device_ex(framed, framed_n, dst, &consumed, false, b->pd) && consumed == framed_n;
        ac_release(b, framed, framed_n);
    }
    if (!ok || !ac_poll(b)) return false;
    size = xx_io_total_size(dst);
    if (size < start_size) return false;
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
            if (!store && !(store = ns_store_open())) goto done;
            base = (uint64_t)xx_io_total_size(store->device);
            if (!ns_decode_device(b, data + offset + 5U, packed, store->device, 5U, &total) ||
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
static bool ns_parse(Abstractformat *f, pm_stream *s, ac_blob *b)
{
    uint32_t start = 0, flags, size, header_size, data_size, pos = 0, header_packed, header_n = 0, i, frame = 28U, header_at = 0;
    uint64_t solid_total = 0;
    ns_store *store = NULL;
    uint8_t *header = NULL;
    bool non_solid, crc = false, tail, extended = false;
    unsigned method = 0;
    const uint8_t *data;
    ns_layout layout;
    const char *failure = "NSIS header layout invalid/unsupported";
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
            header_n != header_size || !ns_header_layout(header, header_n, &layout) || layout.modern || layout.width != 24U || layout.opcode != 14U) goto fail;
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
            bool decoded = false;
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
                if (!ns_decode_device(b, data, data_size - cut, store->device, method, &solid_total) ||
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
            failure = "NSIS archive checksum mismatch";
            goto fail;
        }
    }
    for (i = 0; i < layout.count; ++i) {
        const uint8_t *command = header + layout.entries + i * layout.width;
        char name[96];
        uint32_t offset, packed, n, at;
        failure = "NSIS extract-file command/name/payload invalid";
        if (!ac_poll(b)) goto fail;
        if (ns_u32(command) != layout.opcode) continue;
        if (!ns_name(name, header, layout.strings, layout.lang, ns_u32(command + 8U), layout.unicode)) goto fail;
        offset = ns_u32(command + 12U);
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
                unsigned member_method = method ? method : ns_method(data + at + 4U, n);
                if (!store && !(store = ns_store_open())) goto fail;
                base = (uint64_t)xx_io_total_size(store->device);
                if (!ns_decode_device(b, data + at + 4U, n, store->device, member_method, &total) ||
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
    ns_store_release(store);
    ac_release(b, header, header_size);
    /* A fully validated uninstall script may contain no extract-file commands. */
    return true;
fail:
    ns_store_release(store);
    ac_release(b, header, header_size);
    return ac_error(b, failure);
}
AC_PARSE(ns_parse)
AC_DEFINE(nsis, XX_FILE_TYPE_NSIS, "exe")
