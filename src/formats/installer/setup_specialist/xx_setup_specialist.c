/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * TGC Setup Specialist SFX ("TGCF" records, big-endian). Layout measured on
 * the 10 samples of F:\ARC_error7\err3\SFX SetupSpecialist_err (versions
 * 0x0130, 0x0150, 0x0160; PE and NE stubs; one Authenticode-signed):
 *
 *   archive header, at the overlay:
 *     "TGCF" u16 L, u16 version, u16 0x0130, u16 0x0300, u16, u32 time,
 *     u32 time, u16, u16, u16 namelen, name ...; it is L + namelen - 4 bytes
 *   entry:
 *     "TGCF" u16, u16 version, u16 0x0130, u16 0x0300, u16 0,
 *     u16 method (0 stored, 0x0400 zlib), u32 time, u32 packed, u32 size,
 *     u32, u32 attributes, short name NUL, long name NUL, u8 0, then
 *       0x0130/0x0150: u32, the packed data; the entries follow each other
 *       0x0160:        u32 data offset (from the overlay), u32; the entries
 *                      form a directory behind the data, which starts right
 *                      behind the archive header and is contiguous
 *   trailer: "TGCF" u16 0, u32 offset of the trailer from the overlay. It
 *     ends the file, or (signed file) sits in front of the certificate,
 *     padded with zeros to 8 bytes.
 *
 * The trailer fixes the overlay; the 0x0160 directory is found by walking
 * back from the trailer, one entry at a time, each entry ending where the
 * next one begins. Nothing is executed.
 */
#include "../../xx_archive_reader_templates.h"
#include "xxfclib/formats/installer/setup_specialist/xx_setup_specialist.h"
#include "../../common/xx_carrier_helpers.h"
#include "xxfclib/algo/deflate/xx_deflate.h"
#include "xxfclib/io/xx_io.h"
#include "xxfclib/codepages/xx_codepage.h"

#ifdef SETUP_SPECIALIST
#define XX_SETUP_SPECIALIST_FILE_TYPE XX_FILE_TYPE_SETUP_SPECIALIST
#else
#define XX_SETUP_SPECIALIST_FILE_TYPE XX_FILE_TYPE_UNKNOWN
#endif

#define TGCF_TRAILER 10
#define TGCF_FIXED 0x24U
#define TGCF_NAME_MAX 260U
/* Fixed part, two names with their NULs, pad byte, up to two u32. */
#define TGCF_ENTRY_MAX (TGCF_FIXED + 2U * (TGCF_NAME_MAX + 1U) + 9U)
#define TGCF_MAX_FILES 65536U
#define TGCF_METHOD_STORE 0x0000U
#define TGCF_METHOD_ZLIB 0x0400U

static const uint8_t tgcf_magic[4] = {'T', 'G', 'C', 'F'};

typedef struct tgcf_entry_s {
    uint32_t method, packed, size, offset;
    int64_t end;     /**< Where the entry header ends (absolute). */
    size_t long_at;  /**< Long name inside the read buffer. */
    size_t long_len;
} tgcf_entry;

static uint32_t tgcf_be32(const uint8_t *p)
{
    return xx_data_get_u32(p, 4, 0, true);
}
static uint16_t tgcf_be16(const uint8_t *p)
{
    return xx_data_get_u16(p, 2, 0, true);
}

/* Counts what the inflater produces and forwards it to `destination`. */
typedef struct tgcf_sink_s {
    xx_io_device *destination;
    uint64_t total;
} tgcf_sink;

static ssize_t tgcf_sink_write(xx_io_device *self, const void *buffer, size_t n)
{
    tgcf_sink *sink = self ? (tgcf_sink *)self->priv : NULL;
    size_t done = 0;
    if (!sink || (!buffer && n)) return -1;
    while (sink->destination && done < n) {
        ssize_t w = xx_io_write(sink->destination, (const uint8_t *)buffer + done, n - done);
        if (w <= 0 || (size_t)w > n - done) return -1;
        done += (size_t)w;
    }
    sink->total += (uint64_t)n;
    return (ssize_t)n;
}
static ssize_t tgcf_sink_read(xx_io_device *self, void *buffer, size_t n)
{
    (void)self;
    (void)buffer;
    (void)n;
    return -1;
}
static int tgcf_sink_seek(xx_io_device *self, long offset, int whence)
{
    (void)self;
    (void)offset;
    (void)whence;
    return -1;
}
static int tgcf_sink_close(xx_io_device *self)
{
    (void)self;
    return 0;
}
static int64_t tgcf_sink_size(xx_io_device *self)
{
    tgcf_sink *sink = self ? (tgcf_sink *)self->priv : NULL;
    return sink ? (int64_t)sink->total : -1;
}

/* Inflate one zlib member into `out` (NULL verifies); the Adler-32, the
 * packed length and the recorded size must all hold. */
static bool tgcf_read_all(Abstractformat *f, pm_member *m, xx_io_device *out, xx_pd_struct *pd)
{
    tgcf_sink sink;
    xx_io_device device;
    int64_t consumed = 0;
    if (!f || !m || m->packed_size < 6 || m->size < 0) return false;
    xx_mem_zero(&sink, sizeof(sink));
    sink.destination = out;
    xx_mem_zero(&device, sizeof(device));
    device.read = tgcf_sink_read;
    device.write = tgcf_sink_write;
    device.seek = tgcf_sink_seek;
    device.close = tgcf_sink_close;
    device.total_size = tgcf_sink_size;
    device.get_total_size = tgcf_sink_size;
    device.size = tgcf_sink_size;
    device.priv = &sink;
    if (!xx_zlib_stream_unpack_device_checked(f->device, m->offset, m->packed_size, &device, &consumed, 0U, pd)) return false;
    return consumed == m->packed_size && sink.total == (uint64_t)m->size && !(pd && xx_pd_is_stopped(pd));
}

/* Parse the entry at `at` (absolute) from buffer `b` holding `n` bytes of
 * it. Names must be NUL-terminated within TGCF_NAME_MAX bytes. */
static bool tgcf_entry_parse(const uint8_t *b, size_t n, int64_t at, uint16_t version, tgcf_entry *e)
{
    size_t p, q;
    if (n < TGCF_FIXED + 2U + 5U || xx_rt_memcmp(b, tgcf_magic, 4) != 0 || tgcf_be16(b + 6) != version || tgcf_be16(b + 8) != 0x0130U ||
        tgcf_be16(b + 10) != 0x0300U || (version != 0x0130U && tgcf_be16(b + 4) != 0x0048U))
        return false;
    e->method = tgcf_be16(b + 14);
    e->packed = tgcf_be32(b + 20);
    e->size = tgcf_be32(b + 24);
    if (e->method != TGCF_METHOD_STORE && e->method != TGCF_METHOD_ZLIB) return false;
    if (e->method == TGCF_METHOD_STORE && e->packed != e->size) return false;
    for (p = TGCF_FIXED; p < n && b[p]; ++p)
        if (p - TGCF_FIXED >= TGCF_NAME_MAX) return false;
    if (p >= n) return false;
    q = p + 1U;
    e->long_at = q;
    for (; q < n && b[q]; ++q)
        if (b[q] < 0x20U || q - e->long_at >= TGCF_NAME_MAX) return false;
    if (q >= n || q == e->long_at) return false;
    e->long_len = q - e->long_at;
    ++q; /* NUL */
    if (q >= n || b[q] != 0) return false;
    ++q; /* pad byte */
    if (version == 0x0160U) {
        if (q + 8U > n) return false;
        e->offset = tgcf_be32(b + q);
        q += 8U;
    } else {
        if (q + 4U > n) return false;
        e->offset = 0;
        q += 4U;
    }
    e->end = at + (int64_t)q;
    return true;
}

/* The trailer, at the end of the file or in front of an Authenticode blob
 * that ends the file. Returns its absolute position, or -1. */
static int64_t tgcf_trailer(Abstractformat *f, int64_t total)
{
    uint8_t b[TGCF_TRAILER + 8], h[64];
    int64_t cert_at;
    uint32_t pe, cert, cert_size, k;
    uint16_t magic;
    if (total < TGCF_TRAILER) return -1;
    if (pm_read(f, total - TGCF_TRAILER, b, TGCF_TRAILER) && !xx_rt_memcmp(b, tgcf_magic, 4) && !b[4] && !b[5]) return total - TGCF_TRAILER;
    if (!pm_read(f, 0, h, 64) || xx_rt_memcmp(h, "MZ", 2) != 0) return -1;
    pe = xx_data_get_u32(h + 60, 4, 0, false);
    if (pe < 64U || (int64_t)pe + 24 + 160 > total || !pm_read(f, pe, h, 26) || xx_rt_memcmp(h, "PE\0\0", 4) != 0) return -1;
    magic = xx_data_get_u16(h + 24, 2, 0, false);
    if (magic != 0x10BU && magic != 0x20BU) return -1;
    if (!pm_read(f, (int64_t)pe + 24 + (magic == 0x10BU ? 128 : 144), h, 8)) return -1;
    cert = xx_data_get_u32(h, 4, 0, false);
    cert_size = xx_data_get_u32(h + 4, 4, 0, false);
    if (!cert || (int64_t)cert + (int64_t)cert_size != total || cert < TGCF_TRAILER + 8U) return -1;
    cert_at = (int64_t)cert;
    if (!pm_read(f, cert_at - TGCF_TRAILER - 8, b, TGCF_TRAILER + 8)) return -1;
    for (k = 0; k < 8U; ++k) {
        const uint8_t *t = b + 8U - k;
        uint32_t z;
        bool zero = true;
        if (xx_rt_memcmp(t, tgcf_magic, 4) != 0 || t[4] || t[5]) continue;
        for (z = 0; z < k; ++z)
            if (b[TGCF_TRAILER + 8U - k + z]) zero = false;
        if (zero) return cert_at - (int64_t)k - TGCF_TRAILER;
    }
    return -1;
}

/* A stored ANSI name as UTF-8 (Windows-1252; ASCII unchanged). */
static char *tgcf_utf8_name(const char *raw, size_t n)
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
static bool tgcf_add(Abstractformat *f, pm_stream *s, const uint8_t *b, const tgcf_entry *e, int64_t data)
{
    char *name = (char *)xx_mem_alloc(e->long_len + 1U);
    const uint8_t *t = b + e->long_at;
    size_t i = 0, at = 0;
    pm_member *m;
    if (!name) return false;
    if (e->long_len >= 2U && t[1] == ':') i = 2U;
    while (i < e->long_len && (t[i] == '\\' || t[i] == '/')) ++i;
    for (; i < e->long_len; ++i) name[at++] = t[i] == '\\' ? '/' : (char)t[i];
    name[at] = 0;
    if (!at || !pm_add(f, s, name, data, e->packed)) {
        xx_mem_free(name);
        return false;
    }
    m = &s->items[s->count - 1U];
    m->display_name = tgcf_utf8_name(name, at);
    xx_mem_free(name);
    if (!m->display_name) return false;
    m->size = e->size;
    if (e->method == TGCF_METHOD_ZLIB) {
        m->compression_method = 8U;
        m->read_all = tgcf_read_all;
    }
    return true;
}

static bool pm_parse(Abstractformat *f, pm_stream *s, xx_pd_struct *pd)
{
    uint8_t b[TGCF_ENTRY_MAX];
    int64_t total = pm_available(f), trailer, overlay, header, q;
    uint32_t rel, length, namelen;
    uint16_t version;
    tgcf_entry e;
    if (total < 64 || (trailer = tgcf_trailer(f, total)) < 0 || !pm_read(f, trailer + 6, b, 4)) return false;
    rel = tgcf_be32(b);
    overlay = trailer - (int64_t)rel;
    if (overlay < 0 || !pm_read(f, overlay, b, 28) || xx_rt_memcmp(b, tgcf_magic, 4) != 0) return false;
    length = tgcf_be16(b + 4);
    version = tgcf_be16(b + 6);
    namelen = tgcf_be16(b + 26);
    if ((version != 0x0130U && version != 0x0150U && version != 0x0160U) || tgcf_be16(b + 8) != 0x0130U || namelen > TGCF_NAME_MAX ||
        length + namelen < 4U + 28U + namelen)
        return false;
    header = (int64_t)length + namelen - 4;
    if (overlay + header > trailer) return false;
    if (version != 0x0160U) {
        /* Entries and data follow each other up to the trailer. */
        for (q = overlay + header; q < trailer;) {
            size_t n = (size_t)(trailer - q < (int64_t)sizeof(b) ? trailer - q : (int64_t)sizeof(b));
            if (carrier_stop(pd) || s->count >= TGCF_MAX_FILES || !pm_read(f, q, b, n) || !tgcf_entry_parse(b, n, q, version, &e) ||
                e.end + (int64_t)e.packed > trailer || !tgcf_add(f, s, b, &e, e.end))
                return false;
            q = e.end + (int64_t)e.packed;
        }
        if (q != trailer) return false;
    } else {
        /* Walk the directory back from the trailer, then check that the
         * data offsets tile [header, directory) in order. */
        int64_t next = trailer, *starts = NULL, cursor;
        size_t count = 0, capacity = 0, i;
        bool ok = false;
        for (;;) {
            int64_t low = next - (int64_t)TGCF_ENTRY_MAX, c, found = -1;
            size_t n;
            if (low < overlay + header) low = overlay + header;
            if (next - low < (int64_t)TGCF_FIXED + 9 || carrier_stop(pd) || count >= TGCF_MAX_FILES) break;
            n = (size_t)(next - low);
            if (!pm_read(f, low, b, n)) goto v160_done;
            for (c = next - (int64_t)TGCF_FIXED - 9; c >= low; --c) {
                size_t o = (size_t)(c - low);
                if (b[o] != 'T' || !tgcf_entry_parse(b + o, n - o, c, version, &e)) continue;
                if (e.end == next) {
                    found = c;
                    break;
                }
            }
            if (found < 0) break;
            if (count == capacity) {
                size_t grow = capacity ? capacity * 2U : 64U;
                int64_t *bigger = (int64_t *)xx_mem_alloc(grow * sizeof(*bigger));
                if (!bigger) goto v160_done;
                if (starts) {
                    xx_rt_memcpy(bigger, starts, count * sizeof(*starts));
                    xx_mem_free(starts);
                }
                starts = bigger;
                capacity = grow;
            }
            starts[count++] = found;
            next = found;
        }
        if (!count) goto v160_done;
        cursor = header;
        for (i = count; i-- > 0;) {
            int64_t at = starts[i];
            size_t n = (size_t)(trailer - at < (int64_t)sizeof(b) ? trailer - at : (int64_t)sizeof(b));
            if (carrier_stop(pd) || !pm_read(f, at, b, n) || !tgcf_entry_parse(b, n, at, version, &e) || (int64_t)e.offset != cursor ||
                overlay + cursor + (int64_t)e.packed > next || !tgcf_add(f, s, b, &e, overlay + cursor))
                goto v160_done;
            cursor += (int64_t)e.packed;
        }
        ok = overlay + cursor == next;
    v160_done:
        xx_mem_free(starts);
        if (!ok) return false;
    }
    s->size = trailer + TGCF_TRAILER;
    return s->count > 0 && !(pd && xx_pd_is_stopped(pd));
}

void xx_setup_specialist_init(xx_setup_specialist *r, xx_io_device *d, int64_t b)
XX_PAYLOAD_INIT_BODY(r, d, b, XX_SETUP_SPECIALIST_FILE_TYPE, "exe")
xx_setup_specialist *xx_setup_specialist_create(xx_io_device *d, int64_t b)
XX_ARCHIVE_CREATE_BODY(xx_setup_specialist, r, xx_setup_specialist_init, d, b)
void xx_setup_specialist_destroy(xx_setup_specialist *r)
{
    if (r) xx_format_cleanup_extra_parameters(&r->format);
}
void xx_setup_specialist_free(xx_setup_specialist *r)
{
    if (r) {
        xx_setup_specialist_destroy(r);
        xx_mem_free(r);
    }
}
bool xx_setup_specialist_check_is_valid(Abstractformat *f, xx_pd_struct *pd)
{
    return pm_valid(f, pd);
}
bool xx_setup_specialist_handle_base_info(Abstractformat *f, xx_pd_struct *pd)
{
    return pm_handle(f, pd);
}
