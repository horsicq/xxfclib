/* Copyright (c) 2026 hors<horsicq@gmail.com>. SPDX-License-Identifier: MIT
 * Private Tarma InstallMate 9 reader. Included after xx_tarma_legacy.h: it
 * shares the pm_* member adapter, the PE limits and the tz_lzma decoder.
 *
 * Layout (InstallMate 9.x setup.exe):
 *   PE sections ".tsustub" (the setup runtime) and ".tsuarch" (the package).
 *   .tsuarch raw data is one container, zero padded to SizeOfRawData:
 *     +0x00  u8[16]  opaque
 *     +0x10  char[4] "tiz2" (zlib) or "tiz3" (LZMA), u8 build tag ('z' in the
 *            first samples; 0x0E, 0x13, 0x1C, 0x59, 0x79 seen as well, the same
 *            in .tsustub and .tsuarch), u8 0, u16 LE version (9)
 *     +0x20  u64 LE  container length
 *     +0x30  u8[16]  package GUID, repeated in every DiskNNNN.tiz volume
 *     +0x40  u8[8]   framing / checksum
 *     +0x48  tiz2z: zlib stream (RFC 1950)
 *            tiz3z: u8[5] LZMA properties, then a raw LZMA stream ending
 *                   with an end marker
 *   Every byte after the end of the stream up to the end of the container
 *   must be zero.
 *   The decoded data is a run of "tzf3" blocks (64-byte header, u32 LE data
 *   size at +0x10, then the data). The first block is the "tin9" setup
 *   database; its "file" records (name, size, folder id) and "fldr" records
 *   (folder id tree) name the payload. A file is the first unused block of
 *   the declared size, from the section or from the DiskNNNN.tiz volumes
 *   next to the executable that carry the same GUID; a plain-file-tree
 *   package keeps it as a loose file under the folder tree next to the
 *   executable. Every declared file must resolve, or nothing is published.
 * Nothing is executed; only the PE section table is parsed.
 *
 * Memory: one pool per parse (the memory-limit option, at most 256 MiB, less
 * the legacy TL_WORK reserve for the inflater and the copy chunk) is charged
 * before every allocation: the package tables, the LZMA model and window,
 * each decoded container, each loose file, the names and the member records.
 * Members are views into the decoded containers (no second copy); the
 * package stays alive until the last member view is released. */

#include "../../xx_archive_name_policy.h"

#define T9_MAX_CONTAINER (INT64_C(256) << 20)
#define T9_MAX_SOURCE (INT64_C(512) << 20)
#define T9_MAX_VOLUMES 1024U
#define T9_MAX_BLOCKS 8192U
#define T9_MAX_FILES 4096U
#define T9_MAX_FOLDERS 4096U
#define T9_MAX_FILE_SIZE (UINT64_C(256) << 20)
#define T9_MAX_PAYLOAD (UINT64_C(256) << 20)
#define T9_MAX_DEPTH 64U
#define T9_DB_STRING_MAX 260U
#define T9_CHUNK 65536U
#define T9_VERSION 9U

typedef struct t9_buffer {
    uint8_t *data;
    size_t size, capacity, limit;
    bool bad;
} t9_buffer;

typedef struct t9_block {
    const uint8_t *data;
    uint32_t size;
    bool used;
} t9_block;

typedef struct t9_folder {
    const uint8_t *id, *parent, *name;
    size_t name_size;
} t9_folder;

typedef struct t9_file {
    const uint8_t *name, *folder;
    size_t name_size;
    uint64_t size;
    const uint8_t *unique; /* output name, Windows-1252: name or candidate */
    size_t unique_size;
    char candidate[24];
    char *output; /* UTF-8 output name */
    char *loose;  /* UTF-8 path relative to the executable, or NULL */
} t9_file;

typedef struct t9_package {
    size_t references; /* the parser plus one per member view */
    uint64_t budget, used;
    t9_buffer buffers[1U + T9_MAX_VOLUMES];
    uint32_t buffer_count;
    t9_block *blocks;
    size_t block_count;
    t9_folder *folders;
    size_t folder_count;
    t9_file *files;
    size_t file_count;
} t9_package;

/* A member's bytes: inside a decoded container, or an owned loose file. */
typedef struct t9_view {
    t9_package *package;
    const uint8_t *data;
    uint8_t *owned;
} t9_view;

static bool t9_take(t9_package *p, uint64_t n)
{
    if (n > p->budget - p->used) return false;
    p->used += n;
    return true;
}

static bool t9_append(t9_buffer *b, const uint8_t *p, size_t n)
{
    if (b->bad || n > b->limit - b->size) {
        b->bad = true;
        return false;
    }
    if (n > b->capacity - b->size) {
        size_t capacity = b->capacity ? b->capacity : T9_CHUNK;
        void *next;
        if (capacity > b->limit) capacity = b->limit;
        while (capacity - b->size < n) capacity = capacity > b->limit / 2U ? b->limit : capacity * 2U;
        next = xx_mem_realloc(b->data, capacity);
        if (!next) {
            b->bad = true;
            return false;
        }
        b->data = (uint8_t *)next;
        b->capacity = capacity;
    }
    if (n) xx_rt_memcpy(b->data + b->size, p, n);
    b->size += n;
    return true;
}

static bool t9_zeros(xx_io_device *d, int64_t at, int64_t n, xx_pd_struct *pd)
{
    uint8_t buffer[4096];
    while (n > 0) {
        size_t part = n > (int64_t)sizeof(buffer) ? sizeof(buffer) : (size_t)n, i;
        if ((pd && xx_pd_is_stopped(pd)) || !tz_read_at(d, at, buffer, part)) return false;
        for (i = 0U; i < part; ++i)
            if (buffer[i]) return false;
        at += (int64_t)part;
        n -= (int64_t)part;
    }
    return true;
}

/* tiz3z: raw LZMA to its end marker, then zero padding. The model, the
 * input buffer and the window are charged first; the window grows only
 * while output arrives, so it never exceeds min(dictionary, 2 * output,
 * 64 KiB floor) and the output limit is what the pool has left. */
static bool t9_lzma(t9_package *p, xx_io_device *d, int64_t at, int64_t size, t9_buffer *out, xx_pd_struct *pd)
{
    uint8_t props[TZ_PROPS], *chunk;
    tz_lzma *z;
    int64_t end;
    uint64_t avail = p->budget - p->used, workspace, window, dictionary, input;
    uint32_t d0;
    bool ok = false;
    if (size < TZ_MIN_SECTION || !tz_read_at(d, at + TZ_HEADER, props, sizeof(props))) return false;
    d0 = props[0];
    if (d0 >= 9U * 5U * 5U) return false;
    dictionary = xx_data_get_u32(props + 1U, 4, 0, false);
    if (dictionary < 4096U) dictionary = 4096U;
    input = xx_get_file_buffer_size();
    if (input > (uint64_t)(size - TZ_STREAM)) input = (uint64_t)(size - TZ_STREAM);
    workspace = sizeof(tz_lzma) + input + (((uint64_t)0x300U << ((d0 % 9U) + ((d0 / 9U) % 5U))) * sizeof(uint16_t));
    if (workspace >= avail) return false;
    window = (avail - workspace) / 3U * 2U;
    if (window < TZ_DICT_FIRST) window = TZ_DICT_FIRST;
    if (window > dictionary) window = dictionary;
    if (workspace + window >= avail) return false;
    out->limit = (size_t)(avail - workspace - window);
    z = tz_lzma_open(d, at + TZ_STREAM, size - TZ_STREAM, props, (uint64_t)out->limit);
    if (!z) return false;
    chunk = (uint8_t *)xx_mem_alloc(T9_CHUNK);
    if (chunk) {
        for (;;) {
            size_t got;
            if ((pd && xx_pd_is_stopped(pd)) || !tz_lzma_read(z, chunk, T9_CHUNK, &got) || !t9_append(out, chunk, got)) break;
            if (got < T9_CHUNK) {
                ok = z->finished;
                break;
            }
        }
        xx_mem_free(chunk);
    }
    end = z->in_pos - (int64_t)(z->in_len - z->in_idx);
    tz_lzma_free(z);
    return ok && end >= at + TZ_STREAM && end <= at + size && t9_zeros(d, end, at + size - end, pd);
}

static ssize_t t9_sink_write(xx_io_device *device, const void *buffer, size_t count)
{
    t9_buffer *b = (t9_buffer *)device->priv;
    if (!b || (!buffer && count) || !t9_append(b, (const uint8_t *)buffer, count)) return -1;
    return (ssize_t)count;
}

/* tiz2z: zlib stream (header, deflate, Adler-32), then zero padding. The
 * inflater's own window and tables live in the TL_WORK reserve. */
static bool t9_inflate(t9_package *p, xx_io_device *d, int64_t at, int64_t size, t9_buffer *out, xx_pd_struct *pd)
{
    uint8_t header[2], trailer[4];
    int64_t consumed = 0, stream = at + TZ_HEADER + 2;
    xx_io_device sink;
    uint32_t adler;
    if (size < TZ_HEADER + 2 + 4 || !tz_read_at(d, at + TZ_HEADER, header, sizeof(header)) || !xx_zlib_stream_header_is_valid(header, sizeof(header)) ||
        (header[1] & 32U))
        return false;
    out->limit = (size_t)(p->budget - p->used);
    xx_mem_zero(&sink, sizeof(sink));
    sink.write = t9_sink_write;
    sink.priv = out;
    if (!xx_deflate_unpack_device_ex(d, stream, at + size - stream, &sink, false, (size_t)1U << ((header[0] >> 4U) + 8U), NULL, 0U, &consumed, pd) || out->bad ||
        consumed < 1 || consumed > at + size - stream - 4 || !tz_read_at(d, stream + consumed, trailer, sizeof(trailer)))
        return false;
    adler = xx_zlib_stream_adler32(out->data, out->size);
    if (adler != (((uint32_t)trailer[0] << 24U) | ((uint32_t)trailer[1] << 16U) | ((uint32_t)trailer[2] << 8U) | trailer[3])) return false;
    stream += consumed + 4;
    return t9_zeros(d, stream, at + size - stream, pd);
}

/* "tiz" '2'|'3', a build tag byte, 0, u16 LE version 9 (bytes +0x10..+0x17). */
static bool t9_magic_ok(const uint8_t *m)
{
    return xx_rt_memcmp(m, "tiz", 3U) == 0 && (m[3] == '2' || m[3] == '3') && m[5] == 0U && tz_le16(m + 6U) == T9_VERSION;
}

/* One container at an absolute device offset into a fresh buffer, which is
 * then trimmed and charged to the pool. */
static bool t9_decode(t9_package *p, xx_io_device *d, int64_t at, int64_t size, t9_buffer *out, xx_pd_struct *pd)
{
    uint8_t h[0x18];
    bool ok;
    if (size < TZ_STREAM || size > T9_MAX_CONTAINER || !tz_read_at(d, at, h, sizeof(h)) || !t9_magic_ok(h + 0x10)) return false;
    ok = h[0x13] == '2' ? t9_inflate(p, d, at, size, out, pd) : t9_lzma(p, d, at, size, out, pd);
    if (ok && out->size && out->size < out->capacity) {
        void *trimmed = xx_mem_realloc(out->data, out->size);
        if (trimmed) {
            out->data = (uint8_t *)trimmed;
            out->capacity = out->size;
        }
    }
    return ok && t9_take(p, out->capacity);
}

/* Header-only: the .tsustub/.tsuarch pair and the container magic. */
static bool t9_locate(Abstractformat *f, int64_t *offset, int64_t *size)
{
    uint8_t dos[64], nt[24], magic[8];
    uint8_t table[TZ_MAX_PE_SECTIONS * TZ_PE_ROW];
    int64_t n = pm_available(f), nt_offset, table_offset, arch = -1, arch_size = 0, saved;
    uint32_t sections, optional_size, index;
    bool stub = false, ok = false;
    if (!f || !f->device || (saved = xx_io_tell(f->device)) < 0) return false;
    if (n < TZ_MIN_FILE || !pm_read(f, 0, dos, sizeof(dos)) || dos[0] != 'M' || dos[1] != 'Z') goto done;
    nt_offset = (int64_t)tl_u32(dos + 0x3CU);
    if (nt_offset < 4 || nt_offset > n - (int64_t)sizeof(nt) || !pm_read(f, nt_offset, nt, sizeof(nt)) || xx_rt_memcmp(nt, "PE\0\0", 4U) != 0) goto done;
    sections = tz_le16(nt + 6U);
    optional_size = tz_le16(nt + 20U);
    if (sections == 0U || sections > TZ_MAX_PE_SECTIONS || optional_size > TZ_MAX_OPTIONAL) goto done;
    table_offset = nt_offset + 24 + (int64_t)optional_size;
    if (table_offset > n || (int64_t)(sections * TZ_PE_ROW) > n - table_offset || !pm_read(f, table_offset, table, sections * TZ_PE_ROW)) goto done;
    for (index = 0U; index < sections; ++index) {
        const uint8_t *row = table + index * TZ_PE_ROW;
        if (xx_rt_memcmp(row, ".tsustub", 8U) == 0) {
            if (stub) goto done; /* duplicate authoritative section */
            stub = true;
        } else if (xx_rt_memcmp(row, ".tsuarch", 8U) == 0) {
            if (arch >= 0) goto done;
            arch = (int64_t)tl_u32(row + 20U);
            arch_size = (int64_t)tl_u32(row + 16U);
        }
    }
    if (!stub || arch < 0 || arch_size < TZ_STREAM || arch_size > T9_MAX_CONTAINER || arch > n || arch_size > n - arch || !pm_read(f, arch + 0x10, magic, sizeof(magic)) ||
        !t9_magic_ok(magic))
        goto done;
    *offset = arch;
    *size = arch_size;
    ok = true;
done:
    if (xx_io_seek64(f->device, saved, SEEK_SET) != 0) ok = false;
    return ok;
}

/* Scan for "tzf3" frames whose data fits, as the reference reader does. */
static bool t9_blocks(t9_package *p, const t9_buffer *b, xx_pd_struct *pd)
{
    size_t i = 0U, start = p->block_count;
    while (b->size >= 64U && i <= b->size - 64U) {
        if (!(i & 0xFFFFU) && pd && xx_pd_is_stopped(pd)) return false;
        if (xx_rt_memcmp(b->data + i, "tzf3", 4U) == 0) {
            uint32_t size = tl_u32(b->data + i + 16U);
            size_t data = i + 64U;
            if ((uint64_t)size <= (uint64_t)(b->size - data)) {
                if (p->block_count >= T9_MAX_BLOCKS) return false;
                p->blocks[p->block_count].data = b->data + data;
                p->blocks[p->block_count].size = size;
                p->blocks[p->block_count].used = false;
                ++p->block_count;
                i = data + size;
                continue;
            }
        }
        ++i;
    }
    return p->block_count > start;
}

/* tin9 string: u32 LE length (1..260), the bytes (no C0 controls or DEL),
 * then a zero u32. */
static bool t9_db_string(const uint8_t *p, size_t n, size_t at, const uint8_t **value, size_t *length)
{
    uint32_t count, i;
    if (at > n || n - at < 4U) return false;
    count = tl_u32(p + at);
    at += 4U;
    if (count == 0U || count > T9_DB_STRING_MAX || (size_t)count + 4U > n - at) return false;
    for (i = 0U; i < count; ++i)
        if (p[at + i] < 0x20U || p[at + i] == 0x7FU) return false;
    if (tl_u32(p + at + count) != 0U) return false;
    *value = p + at;
    *length = count;
    return true;
}

/* A single Windows path component (bytes in Windows-1252). */
static bool t9_safe_part(const uint8_t *s, size_t n)
{
    char mapped[256];
    size_t i;
    if (n == 0U || n > 255U || (n == 1U && s[0] == '.') || (n == 2U && s[0] == '.' && s[1] == '.')) return false;
    for (i = 0U; i < n; ++i) {
        uint8_t c = s[i];
        /* Controls, DEL, bytes 1252 leaves unassigned and the soft hyphen
         * (not printable) are refused, like the Windows-reserved punctuation. */
        if (c < 0x20U || c == 0x7FU || c == 0x81U || c == 0x8DU || c == 0x8FU || c == 0x90U || c == 0x9DU || c == 0xADU || c == '<' || c == '>' || c == ':' ||
            c == '"' || c == '/' || c == '\\' || c == '|' || c == '?' || c == '*')
            return false;
        /* Superscript digits alias COM1..3 / LPT1..3 on Windows. */
        mapped[i] = (char)(c == 0xB9U ? '1' : c == 0xB2U ? '2' : c == 0xB3U ? '3' : c);
    }
    if (s[n - 1U] == '.' || s[n - 1U] == ' ') return false;
    /* Device names: stem up to the first dot, trailing spaces dropped,
     * CON/PRN/AUX/NUL/CLOCK$/CONIN$/CONOUT$ and COM0-9/LPT0-9. */
    return !xx_archive_reserved_component_legacy(mapped, n);
}

/* Windows-1252 simple case folding (ASCII, Latin-1 letters, S/Z/OE/Y caron
 * and diaeresis pairs), as a Windows file system compares names. */
static uint8_t t9_fold(uint8_t c)
{
    if ((c >= 'A' && c <= 'Z') || (c >= 0xC0U && c <= 0xDEU && c != 0xD7U)) return (uint8_t)(c + 0x20U);
    if (c == 0x8AU || c == 0x8CU || c == 0x8EU) return (uint8_t)(c + 0x10U);
    if (c == 0x9FU) return 0xFFU;
    return c;
}

static bool t9_same_name(const uint8_t *a, size_t an, const uint8_t *b, size_t bn)
{
    size_t i;
    if (an != bn) return false;
    for (i = 0U; i < an; ++i)
        if (t9_fold(a[i]) != t9_fold(b[i])) return false;
    return true;
}

/* Windows-1252 to UTF-8. Without the 1252 table (CP437-only builds) ASCII
 * passes through and other bytes, and '%', become reversible %HH escapes,
 * as xx_archive_output_name() does for undecodable names. A filesystem path
 * (for_path) is never escaped: there ASCII passes through unchanged and a
 * byte that cannot be decoded makes the path unresolvable. */
static char *t9_utf8(t9_package *p, const uint8_t *s, size_t n, bool for_path)
{
    static const char hex[] = "0123456789ABCDEF";
    const xx_codepage *cp = xx_codepage_by_number(1252);
    size_t used = 0U, written = 0U, i;
    char *out;
    if (n > (SIZE_MAX - 1U) / 4U || !t9_take(p, (uint64_t)n * 4U + 1U)) return NULL;
    out = (char *)xx_mem_alloc(n * 4U + 1U);
    if (!out) return NULL;
    if (cp) {
        if (xx_codepage_to_utf8(cp, s, n, (unsigned char *)out, n * 4U, &used, &written) != XX_CODEPAGE_OK || used != n) {
            xx_mem_free(out);
            return NULL;
        }
    } else {
        for (i = 0U; i < n; ++i) {
            if (for_path) {
                if (s[i] >= 0x80U) {
                    xx_mem_free(out);
                    return NULL;
                }
                out[written++] = (char)s[i];
            } else if (s[i] >= 0x80U || s[i] == '%') {
                out[written++] = '%';
                out[written++] = hex[s[i] >> 4U];
                out[written++] = hex[s[i] & 15U];
            } else {
                out[written++] = (char)s[i];
            }
        }
    }
    out[written] = 0;
    return out;
}

static bool t9_name_taken(const t9_package *p, size_t assigned, const uint8_t *name, size_t size, bool declared)
{
    size_t i;
    for (i = 0U; i < assigned; ++i)
        if (t9_same_name(p->files[i].unique, p->files[i].unique_size, name, size)) return true;
    if (declared) {
        for (i = 0U; i < p->file_count; ++i)
            if (t9_same_name(p->files[i].name, p->files[i].name_size, name, size)) return true;
    }
    return false;
}

static int t9_folder_order(const void *a, const void *b)
{
    return xx_rt_memcmp(((const t9_folder *)a)->id, ((const t9_folder *)b)->id, 8U);
}

/* Folders are sorted by id once all are read. */
static const t9_folder *t9_find_folder(const t9_package *p, const uint8_t *id)
{
    size_t low = 0U, high = p->folder_count;
    while (low < high) {
        size_t middle = low + (high - low) / 2U;
        int order = xx_rt_memcmp(p->folders[middle].id, id, 8U);
        if (order == 0) return &p->folders[middle];
        if (order < 0) low = middle + 1U;
        else high = middle;
    }
    return NULL;
}

/* The declared path of a file below the executable's folder, NULL when the
 * folder chain is incomplete, cyclic or too deep. *failed is set when the
 * pool is exhausted. */
static char *t9_loose_path(t9_package *p, const t9_file *file, bool *failed)
{
    static const uint8_t null_id[8] = {0};
    const t9_folder *chain[T9_MAX_DEPTH];
    const uint8_t *id = file->folder;
    size_t depth = 0U, i, length = file->name_size, at = 0U;
    uint8_t *raw;
    char *path;
    while (xx_rt_memcmp(id, null_id, 8U) != 0) {
        const t9_folder *folder = t9_find_folder(p, id);
        if (!folder || depth >= T9_MAX_DEPTH) return NULL;
        for (i = 0U; i < depth; ++i)
            if (chain[i] == folder) return NULL;
        chain[depth++] = folder;
        length += folder->name_size + 1U;
        id = folder->parent;
    }
    raw = t9_take(p, length) ? (uint8_t *)xx_mem_alloc(length) : NULL;
    if (!raw) {
        *failed = true;
        return NULL;
    }
    while (depth) {
        const t9_folder *folder = chain[--depth];
        xx_rt_memcpy(raw + at, folder->name, folder->name_size);
        at += folder->name_size;
        raw[at++] = '/';
    }
    xx_rt_memcpy(raw + at, file->name, file->name_size);
    path = t9_utf8(p, raw, length, true);
    xx_mem_free(raw);
    if (!path) *failed = true;
    return path;
}

/* The tin9 database: folders, then files with unique output names. Like
 * the reference reader, a record whose name is unsafe or whose size is over
 * the limit is not a declared file (the byte scan also meets "file"/"fldr"
 * inside other data) and is skipped. */
static bool t9_names(t9_package *p, xx_pd_struct *pd)
{
    const uint8_t *m = p->blocks[0].data;
    size_t n = p->blocks[0].size, i, j;
    for (i = 0U; n >= 64U && i <= n - 64U; ++i) {
        static const size_t name_offsets[2] = {44U, 52U};
        if (!(i & 0xFFFFU) && pd && xx_pd_is_stopped(pd)) return false;
        if (xx_rt_memcmp(m + i, "fldr", 4U) != 0 || tl_u32(m + i + 4U) != 0U) continue;
        /* The identifier length sits at +44; folders tied to a component
         * carry one more 8-byte field and keep it at +52. */
        for (j = 0U; j < 2U; ++j) {
            const uint8_t *ident, *name;
            size_t ident_size, name_size, k;
            bool ascii = true;
            if (!t9_db_string(m, n, i + name_offsets[j], &ident, &ident_size)) continue;
            for (k = 0U; k < ident_size; ++k)
                if (ident[k] >= 0x7FU) ascii = false;
            if (!ascii || !t9_db_string(m, n, i + name_offsets[j] + 8U + ident_size, &name, &name_size) || !t9_safe_part(name, name_size)) continue;
            if (p->folder_count >= T9_MAX_FOLDERS) return false;
            p->folders[p->folder_count].id = m + i + 8U;
            p->folders[p->folder_count].parent = m + i + name_offsets[j] - 8U;
            p->folders[p->folder_count].name = name;
            p->folders[p->folder_count].name_size = name_size;
            ++p->folder_count;
            break;
        }
    }
    if (p->folder_count > 1U) {
        xx_rt_qsort(p->folders, p->folder_count, sizeof(t9_folder), t9_folder_order);
        /* Two folders with one id make the tree ambiguous. */
        for (i = 1U; i < p->folder_count; ++i)
            if (xx_rt_memcmp(p->folders[i - 1U].id, p->folders[i].id, 8U) == 0) return false;
    }
    for (i = 0U; n >= 88U && i <= n - 88U; ++i) {
        const uint8_t *name;
        size_t name_size;
        uint64_t size;
        if (!(i & 0xFFFFU) && pd && xx_pd_is_stopped(pd)) return false;
        if (xx_rt_memcmp(m + i, "file", 4U) != 0 || tl_u32(m + i + 4U) != 0U || !t9_db_string(m, n, i + 84U, &name, &name_size)) continue;
        size = xx_data_get_u64(m + i + 60U, 8, 0, false);
        if (!t9_safe_part(name, name_size) || size > T9_MAX_FILE_SIZE) continue;
        if (p->file_count >= T9_MAX_FILES) return false;
        p->files[p->file_count].name = name;
        p->files[p->file_count].name_size = name_size;
        p->files[p->file_count].folder = m + i + 44U;
        p->files[p->file_count].size = size;
        ++p->file_count;
    }
    if (!p->file_count) return false;
    for (i = 0U; i < p->file_count; ++i) {
        t9_file *file = &p->files[i];
        bool failed = false;
        if (pd && xx_pd_is_stopped(pd)) return false;
        if (!t9_name_taken(p, i, file->name, file->name_size, false)) {
            file->unique = file->name;
            file->unique_size = file->name_size;
        } else {
            /* Later duplicates become file_NNNN[_k], avoiding every declared
             * name and every name already given out. */
            size_t k;
            for (k = 0U; k <= T9_MAX_FILES && !file->unique; ++k) {
                if (k == 0U) (void)xx_rt_snprintf(file->candidate, sizeof(file->candidate), "file_%04u", (unsigned)i);
                else (void)xx_rt_snprintf(file->candidate, sizeof(file->candidate), "file_%04u_%u", (unsigned)i, (unsigned)k);
                if (!t9_name_taken(p, i, (const uint8_t *)file->candidate, xx_rt_strlen(file->candidate), true)) {
                    file->unique = (const uint8_t *)file->candidate;
                    file->unique_size = xx_rt_strlen(file->candidate);
                }
            }
            if (!file->unique) return false;
        }
        if (!(file->output = t9_utf8(p, file->unique, file->unique_size, false))) return false;
        file->loose = t9_loose_path(p, file, &failed);
        if (failed) return false;
    }
    return true;
}

/* The executable's folder with a trailing separator, "" for a bare name,
 * NULL when the source has no path. */
static char *t9_source_folder(Abstractformat *f)
{
    const char *source = f && f->device ? xx_io_source_path(f->device) : NULL;
    size_t i, cut = 0U;
    char *folder;
    if (!source || !source[0]) return NULL;
    for (i = 0U; source[i]; ++i)
        if (source[i] == '/' || source[i] == '\\') cut = i + 1U;
    folder = (char *)xx_mem_alloc(cut + 1U);
    if (!folder) return NULL;
    xx_rt_memcpy(folder, source, cut);
    folder[cut] = 0;
    return folder;
}

/* DiskNNNN.tiz volumes. As in the reference reader, only volumes with the
 * package GUID count (another package's volumes may share the folder), and
 * the ones that count must be numbered 1, 2, 3, ... without a gap: a
 * foreign Disk0001.tiz followed by our Disk0002.tiz is refused. Probing
 * stops at the first missing number. */
static bool t9_volumes(t9_package *p, const char *folder, const uint8_t *guid, xx_pd_struct *pd)
{
    uint32_t number, last = 0U;
    int64_t source = 0;
    for (number = 1U; number <= T9_MAX_VOLUMES; ++number) {
        char name[16], *path;
        xx_io_device *volume;
        uint8_t header[0x40];
        int64_t size;
        bool ok;
        if (pd && xx_pd_is_stopped(pd)) return false;
        (void)xx_rt_snprintf(name, sizeof(name), "Disk%04u.tiz", (unsigned)number);
        path = xx_str_concat(folder, name);
        if (!path) return false;
        volume = xx_io_file_open(path, "rb");
        xx_str_free(path);
        if (!volume) break;
        size = xx_io_total_size(volume);
        ok = size >= 0x40 && tz_read_at(volume, 0, header, sizeof(header));
        if (ok && xx_rt_memcmp(header + 0x30, guid, 16U) == 0) {
            t9_buffer *b = &p->buffers[p->buffer_count];
            ok = number == last + 1U && size <= T9_MAX_CONTAINER && size <= T9_MAX_SOURCE - source && p->buffer_count < 1U + T9_MAX_VOLUMES;
            if (ok) {
                ++p->buffer_count;
                ok = t9_decode(p, volume, 0, size, b, pd) && t9_blocks(p, b, pd);
                source += size;
                last = number;
            }
            (void)xx_io_close(volume);
            if (!ok) return false;
        } else {
            (void)xx_io_close(volume);
        }
    }
    return true;
}

/* A loose file of exactly the declared size; the pool is charged before
 * the buffer is allocated. */
static bool t9_loose(t9_package *p, const char *folder, const t9_file *file, uint8_t **data)
{
    char *path;
    xx_io_device *device;
    bool ok = false;
    *data = NULL;
    if (!folder || !file->loose || file->size > p->budget - p->used) return false;
    path = xx_str_concat(folder, file->loose);
    if (!path) return false;
    device = xx_io_file_open(path, "rb");
    xx_str_free(path);
    if (!device) return false;
    if (xx_io_total_size(device) == (int64_t)file->size && t9_take(p, file->size ? file->size : 1U)) {
        *data = (uint8_t *)xx_mem_alloc(file->size ? (size_t)file->size : 1U);
        ok = *data && (file->size == 0U || tz_read_at(device, 0, *data, (size_t)file->size));
    }
    (void)xx_io_close(device);
    if (!ok && *data) {
        xx_mem_free(*data);
        *data = NULL;
    }
    return ok;
}

/* The tables are only needed while parsing. */
static void t9_tables_free(t9_package *p)
{
    size_t k;
    if (p->files) {
        for (k = 0U; k < p->file_count; ++k) {
            xx_mem_free(p->files[k].output);
            xx_mem_free(p->files[k].loose);
        }
        xx_mem_free(p->files);
        p->files = NULL;
    }
    xx_mem_free(p->folders);
    p->folders = NULL;
    xx_mem_free(p->blocks);
    p->blocks = NULL;
}

static void t9_release(t9_package *p)
{
    uint32_t i;
    if (!p || --p->references != 0U) return;
    t9_tables_free(p);
    for (i = 0U; i < p->buffer_count; ++i) xx_mem_free(p->buffers[i].data);
    xx_mem_free(p);
}

static void t9_view_free(void *opaque)
{
    t9_view *view = (t9_view *)opaque;
    if (!view) return;
    xx_mem_free(view->owned);
    t9_release(view->package);
    xx_mem_free(view);
}

static bool t9_read_all(Abstractformat *f, pm_member *m, xx_io_device *out, xx_pd_struct *pd)
{
    t9_view *view = (t9_view *)m->context;
    size_t at = 0U;
    const xx_var *v = xx_format_resolve_extra_parameter(f, NULL, XX_META_ID_OPT_MAX_MEMBER_SIZE);
    /* The package stays resident for its members: refuse when a smaller
     * memory limit is in force now than the one it was parsed under. */
    if (!view || !view->data || view->package->used > tl_budget(f)) return false;
    if (v && (uint64_t)m->size > xx_var_get_u64(v)) return false;
    while (at < (uint64_t)m->size) {
        size_t n = (uint64_t)m->size - at > 16384U ? 16384U : (size_t)m->size - at;
        if (pd && xx_pd_is_stopped(pd)) return false;
        if (out) {
            ssize_t w = xx_io_write(out, view->data + at, n);
            if (w <= 0 || (size_t)w > n) return false;
            at += (size_t)w;
        } else at += n;
    }
    return !(pd && xx_pd_is_stopped(pd));
}

static bool t9_parse(Abstractformat *f, pm_stream *s, xx_pd_struct *pd)
{
    t9_package *p;
    int64_t at, size;
    uint8_t guid[16], method[0x14];
    uint64_t budget = tl_budget(f), declared = 0U;
    size_t i, j;
    char *folder = NULL;
    bool ok = false;
    if (budget <= TL_WORK + sizeof(t9_package) || (pd && xx_pd_is_stopped(pd)) || !t9_locate(f, &at, &size) || !pm_read(f, at + 0x30, guid, sizeof(guid)) ||
        !pm_read(f, at, method, sizeof(method)))
        return false;
    p = (t9_package *)xx_mem_calloc(1U, sizeof(*p));
    if (!p) return false;
    p->references = 1U;
    p->budget = budget - TL_WORK;
    if (!t9_take(p, sizeof(*p)) || !t9_take(p, (uint64_t)T9_MAX_BLOCKS * sizeof(t9_block) + (uint64_t)T9_MAX_FOLDERS * sizeof(t9_folder) + (uint64_t)T9_MAX_FILES * sizeof(t9_file)))
        goto done;
    p->blocks = (t9_block *)xx_mem_calloc(T9_MAX_BLOCKS, sizeof(t9_block));
    p->folders = (t9_folder *)xx_mem_calloc(T9_MAX_FOLDERS, sizeof(t9_folder));
    p->files = (t9_file *)xx_mem_calloc(T9_MAX_FILES, sizeof(t9_file));
    if (!p->blocks || !p->folders || !p->files) goto done;
    p->buffer_count = 1U;
    if (!t9_decode(p, f->device, f->base_address + at, size, &p->buffers[0], pd) || !t9_blocks(p, &p->buffers[0], pd) || !t9_names(p, pd)) goto done;
    for (i = 0U; i < p->file_count; ++i) {
        if (p->files[i].size > T9_MAX_PAYLOAD - declared) goto done;
        declared += p->files[i].size;
    }
    /* Member records: pm_member slots (with doubling slack), views and
     * display names. */
    /* pm_add() starts at 8 slots and doubles. */
    if (!t9_take(p, (uint64_t)(p->file_count < 4U ? 4U : p->file_count) * 2U * sizeof(pm_member) + (uint64_t)p->file_count * sizeof(t9_view))) goto done;
    /* The database block is never a payload. */
    p->blocks[0].used = true;
    folder = t9_source_folder(f);
    if (folder && !t9_volumes(p, folder, guid, pd)) goto done;
    for (i = 0U; i < p->file_count; ++i) {
        const t9_file *file = &p->files[i];
        const uint8_t *data = NULL;
        uint8_t *owned = NULL;
        t9_view *view;
        pm_member *m;
        if (pd && xx_pd_is_stopped(pd)) goto done;
        for (j = 0U; j < p->block_count; ++j) {
            if (!p->blocks[j].used && (uint64_t)p->blocks[j].size == file->size) {
                p->blocks[j].used = true;
                data = p->blocks[j].data;
                break;
            }
        }
        if (!data) {
            if (!t9_loose(p, folder, file, &owned)) goto done;
            data = owned;
        }
        view = (t9_view *)xx_mem_alloc(sizeof(*view));
        if (!view || !t9_take(p, xx_rt_strlen(file->output) + 1U) || !pm_add(f, s, file->output, at, 0)) {
            xx_mem_free(view);
            xx_mem_free(owned);
            goto done;
        }
        view->package = p;
        view->data = data;
        view->owned = owned;
        ++p->references;
        m = &s->items[s->count - 1U];
        m->context = view;
        m->free_context = t9_view_free;
        m->read_all = t9_read_all;
        m->size = m->packed_size = (int64_t)file->size;
        m->compression_method = method[0x13] == '2' ? 8U : XX_TARMA_INSTALLER_METHOD_LZMA;
        m->display_name = xx_str_dup(file->output);
        if (!m->display_name) goto done;
    }
    s->size = at + size;
    ok = s->count == p->file_count && !(pd && xx_pd_is_stopped(pd));
done:
    xx_mem_free(folder);
    t9_tables_free(p);
    t9_release(p);
    return ok;
}

static bool pm_parse(Abstractformat *f, pm_stream *s, xx_pd_struct *pd)
{
    int64_t at;
    if (tl_locate(f, &at)) return tl_parse(f, s, pd);
    return t9_parse(f, s, pd);
}
