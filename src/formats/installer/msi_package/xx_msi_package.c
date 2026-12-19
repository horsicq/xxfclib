/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * Windows Installer package (.msi): the installed files of a database
 * instead of the streams of its compound file. Ported from the author's
 * XArchive reader (installers/xmsi.cpp), whose decisions on names and on
 * what counts as a package are kept.
 *
 * Container: a compound file (parsed by the cfbf / Binder parser through
 * xx_cfbf_streams.h). A root-level stream whose name starts with U+4840 is
 * a table; every stream name is packed six bits per character into the
 * U+3800..U+483F range (two characters per unit below U+4800).
 *
 * Tables are column-major: all values of column 1, then column 2, ...
 *   _StringPool  u16 code page, u16 flags (0x8000: string ids take 3 bytes
 *                in tables), then one {u16 length, u16 references} entry
 *                per string id starting at id 1. A zero length with
 *                nonzero references announces a string of 64 KiB or more:
 *                the next entry is its u32 length (measured on 21 packages
 *                of the winget corpus: only this reading fills _StringData
 *                exactly in all of them). The reference reader's reading,
 *                {0, high word}{low word, references}, is the fallback.
 *   _StringData  the string bytes, back to back, in the pool's code page.
 *   _Columns     {Table: string, Number: i2, Name: string, Type: i2} rows;
 *                Type bit 0x0800 marks a string id, else the low byte is
 *                the integer width: 4 takes four bytes, 1 and 2 take two
 *                (width 1 occurs in WiX extension tables). Type 0x0900,
 *                with or without the nullable bit 0x1000, is a binary
 *                column: two bytes that say whether a stream exists.
 *                Integers are stored with the sign bit flipped; 0 is null.
 *   File         File (key), Component_, FileName ("short|long"),
 *                FileSize, Attributes (0x2000 not compressed, 0x4000
 *                compressed), Sequence.
 *   Media        DiskId, LastSequence, Cabinet ("#stream" = a stream of
 *                this compound file, otherwise a cabinet file beside the
 *                package, empty = files beside the package).
 *   Component    Component (key), Directory_.
 *   Directory    Directory (key), Directory_Parent, DefaultDir
 *                ("target:source", each "short|long").
 *
 * A file belongs to the first Media row, by DiskId, whose LastSequence is
 * not below the file's Sequence. In its cabinet the file is the record
 * named like its File key (or its long file name), with the same size.
 *
 * Validation: every table size is checked against its column layout, every
 * string id against the pool, every name against the Windows base-name
 * rules before it becomes part of an output path, every cabinet through
 * the cab reader, and every File row must be bound to a cabinet record or
 * to an existing source file of the declared size. Anything else is not a
 * package for this reader, and the file stays a plain compound file.
 * Nothing is loaded but the tables (capped): cabinets are read through
 * views of their sector chains.
 */
#include "../../xx_archive_reader_templates.h"
#include "../../xx_payload_members.h"
#include "xxfclib/formats/installer/msi_package/xx_msi_package.h"
#include "xxfclib/formats/document/cfbf/xx_cfbf_streams.h"
#include "xxfclib/formats/archive/cab/xx_cab.h"
#include "xxfclib/codepages/xx_codepage.h"
#include "xxfclib/data/xx_data.h"
#include "xxfclib/io/xx_io.h"
#include "../../../io/xx_io_policy.h"

#define MSI_MAX_POOL_BYTES (UINT64_C(64) << 20)   /* _StringPool: 4 bytes per string id */
#define MSI_MAX_DATA_BYTES (UINT64_C(256) << 20)  /* _StringData; offsets stay below 2^32 */
#define MSI_MAX_TABLE_BYTES (UINT64_C(64) << 20)  /* one table stream */
#define MSI_MAX_LOADED (UINT64_C(256) << 20)      /* all table streams together */
#define MSI_MAX_COLUMN_ROWS 65536U                /* rows of _Columns */
#define MSI_MAX_COLUMNS 256U                      /* columns of one table */
#define MSI_MAX_ROW_BYTES 4096U
#define MSI_MAX_ROWS 1000000U                     /* File / Component / Directory rows */
#define MSI_MAX_MEDIA 65536U
#define MSI_MAX_CABINETS 4096U
/* Records of all cabinets together, beyond one per File row: cabinets shared
 * with other packages may hold more files than this one installs. The cab
 * readers keep every record of a bound cabinet for the session. */
#define MSI_MAX_SPARE_RECORDS 262144U
/* Sector runs of all embedded cabinet views of a session (several streams
 * may share one fragmented chain). */
#define MSI_MAX_VIEW_RUNS ((size_t)1048576U)
#define MSI_MAX_TEXT 4096U                        /* bytes of one string that is used */
#define MSI_MAX_ARENA ((size_t)256U << 20)        /* decoded strings and names of one bind */
#define MSI_MAX_PATH_UNITS 4096U
#define MSI_MAX_DEPTH 256U
#define MSI_NONE UINT32_MAX

/* ---- string storage -------------------------------------------------- */

typedef struct msi_block {
    struct msi_block *next;
    size_t used, size;
} msi_block;
typedef struct msi_arena {
    msi_block *head;
    size_t total; /* bytes of all blocks; MSI_MAX_ARENA at most */
} msi_arena;

static char *msi_alloc(msi_arena *a, size_t n)
{
    msi_block *b = a->head;
    char *p;
    if (!n) n = 1U;
    if (!b || b->size - b->used < n) {
        size_t size = n > 65536U ? n : 65536U;
        if (size > MSI_MAX_ARENA - a->total) return NULL;
        b = (msi_block *)xx_mem_alloc(sizeof(*b) + size);
        if (!b) return NULL;
        b->next = a->head;
        b->used = 0U;
        b->size = size;
        a->head = b;
        a->total += size;
    }
    p = (char *)(b + 1) + b->used;
    b->used += n;
    return p;
}

static void msi_arena_free(msi_arena *a)
{
    while (a->head) {
        msi_block *next = a->head->next;
        xx_mem_free(a->head);
        a->head = next;
    }
    a->total = 0U;
}

static const char *msi_copy(msi_arena *a, const char *text, size_t n)
{
    char *out = msi_alloc(a, n + 1U);
    if (!out) return NULL;
    if (n) xx_mem_copy(out, text, n);
    out[n] = 0;
    return out;
}

/* ---- text checks ----------------------------------------------------- */

/* One well-formed UTF-8 scalar at s[0..n): its length, 0 when ill-formed. */
static size_t msi_utf8_scalar(const uint8_t *s, size_t n, uint32_t *scalar)
{
    uint32_t c, v;
    if (!n) return 0U;
    c = s[0];
    if (c < 0x80U) {
        *scalar = c;
        return 1U;
    }
    if (c >= 0xC2U && c <= 0xDFU && n >= 2U && (s[1] & 0xC0U) == 0x80U) {
        *scalar = ((c & 0x1FU) << 6) | (uint32_t)(s[1] & 0x3FU);
        return 2U;
    }
    if (c >= 0xE0U && c <= 0xEFU && n >= 3U && (s[1] & 0xC0U) == 0x80U && (s[2] & 0xC0U) == 0x80U) {
        v = ((c & 0x0FU) << 12) | ((uint32_t)(s[1] & 0x3FU) << 6) | (uint32_t)(s[2] & 0x3FU);
        if (v < 0x800U || (v >= 0xD800U && v <= 0xDFFFU)) return 0U;
        *scalar = v;
        return 3U;
    }
    if (c >= 0xF0U && c <= 0xF4U && n >= 4U && (s[1] & 0xC0U) == 0x80U && (s[2] & 0xC0U) == 0x80U && (s[3] & 0xC0U) == 0x80U) {
        v = ((c & 0x07U) << 18) | ((uint32_t)(s[1] & 0x3FU) << 12) | ((uint32_t)(s[2] & 0x3FU) << 6) | (uint32_t)(s[3] & 0x3FU);
        if (v < 0x10000U || v > 0x10FFFFU) return 0U;
        *scalar = v;
        return 4U;
    }
    return 0U;
}

/* A name Windows accepts for one file or folder (the reference reader's
 * rule): 1..255 UTF-16 units, not "." or "..", no trailing space or dot,
 * none of <>:"/\|?*, no control character, no U+FFFD, and not a device name
 * (the part before the first dot, with superscript digits read as digits).
 * *units (may be NULL) receives the UTF-16 length. */
static bool msi_safe_base(const char *name, size_t n, size_t *units)
{
    static const char *const reserved[] = {"CON",  "PRN",  "AUX",  "NUL",  "COM1", "COM2", "COM3", "COM4", "COM5",   "COM6",    "COM7",  "COM8", "COM9",
                                           "LPT1", "LPT2", "LPT3", "LPT4", "LPT5", "LPT6", "LPT7", "LPT8", "LPT9",   "CONIN$",  "CONOUT$", "CLOCK$"};
    const uint8_t *s = (const uint8_t *)name;
    char stem[8];
    size_t at = 0U, count = 0U, stem_size = 0U, i;
    bool stem_open = true, stem_fits = true;
    if (units) *units = 0U;
    if (!n || (n == 1U && s[0] == '.') || (n == 2U && s[0] == '.' && s[1] == '.') || s[n - 1U] == ' ' || s[n - 1U] == '.') return false;
    while (at < n) {
        uint32_t c;
        size_t k = msi_utf8_scalar(s + at, n - at, &c);
        if (!k || c < 0x20U || (c >= 0x7FU && c <= 0x9FU) || c == 0xFFFDU || c == '<' || c == '>' || c == ':' || c == '"' || c == '/' || c == '\\' || c == '|' ||
            c == '?' || c == '*')
            return false;
        count += c >= 0x10000U ? 2U : 1U;
        if (stem_open) {
            if (c == '.') stem_open = false;
            else {
                if (c >= 'a' && c <= 'z') c -= 32U;
                else if (c == 0xB9U) c = '1';
                else if (c == 0xB2U) c = '2';
                else if (c == 0xB3U) c = '3';
                if (c < 0x80U && stem_size < sizeof(stem) - 1U) stem[stem_size++] = (char)c;
                else stem_fits = false;
            }
        }
        at += k;
    }
    if (count > 255U) return false;
    if (stem_fits) {
        stem[stem_size] = 0;
        for (i = 0U; i < sizeof(reserved) / sizeof(reserved[0]); ++i)
            if (!xx_rt_strcmp(stem, reserved[i])) return false;
    }
    if (units) *units = count;
    return true;
}

/* A relative output path: '/'-joined safe base names, at most 256 of them
 * and 4096 UTF-16 units together. */
static bool msi_safe_path(const char *path)
{
    const char *start = path, *p;
    size_t parts = 0U, total = 0U, units;
    if (!path || !*path) return false;
    for (p = path;; ++p) {
        if (*p && *p != '/') continue;
        if (++parts > MSI_MAX_DEPTH || !msi_safe_base(start, (size_t)(p - start), &units)) return false;
        total += units + (*p ? 1U : 0U);
        if (total > MSI_MAX_PATH_UNITS) return false;
        if (!*p) return true;
        start = p + 1;
    }
}

/* Simple lowercase of one scalar for the scripts package names are written
 * in: ASCII, Latin-1, Latin Extended-A, Greek and Cyrillic capitals. Every
 * mapping keeps the UTF-8 length. */
static uint32_t msi_lower(uint32_t c)
{
    if (c < 0x80U) return c >= 'A' && c <= 'Z' ? c + 32U : c;
    if (c >= 0xC0U && c <= 0xDEU && c != 0xD7U) return c + 32U;
    if ((c >= 0x100U && c <= 0x12FU) || (c >= 0x132U && c <= 0x137U) || (c >= 0x14AU && c <= 0x177U)) return c | 1U;
    if ((c >= 0x139U && c <= 0x148U) || (c >= 0x179U && c <= 0x17EU)) return (c & 1U) ? c + 1U : c;
    if (c == 0x178U) return 0xFFU;
    if (c >= 0x391U && c <= 0x3ABU && c != 0x3A2U) return c + 32U;
    if (c >= 0x410U && c <= 0x42FU) return c + 32U;
    if (c >= 0x400U && c <= 0x40FU) return c + 80U;
    return c;
}

/* The spelling keys and names are compared by: without case, a copy of the
 * same length. The reference reader uses Unicode case folding; the two
 * agree on the identifiers and on file names in the scripts above, and
 * text in other scripts compares exactly here. */
static char *msi_fold(msi_arena *a, const char *text)
{
    size_t n = xx_rt_strlen(text), at = 0U;
    char *out = msi_alloc(a, n + 1U);
    if (!out) return NULL;
    while (at < n) {
        uint32_t c;
        size_t k = msi_utf8_scalar((const uint8_t *)text + at, n - at, &c);
        if (!k) {
            out[at] = text[at];
            ++at;
            continue;
        }
        c = msi_lower(c);
        if (k == 1U) {
            out[at] = (char)c;
        } else if (k == 2U) {
            out[at] = (char)(0xC0U | (c >> 6));
            out[at + 1U] = (char)(0x80U | (c & 0x3FU));
        } else {
            xx_mem_copy(out + at, text + at, k);
        }
        at += k;
    }
    out[n] = 0;
    return out;
}

/* ---- string-keyed table ---------------------------------------------- */

/* Open addressing over keys owned elsewhere; sized once for its content. */
typedef struct msi_map {
    const char **keys;
    uint32_t *values;
    size_t mask, count;
} msi_map;

static bool msi_map_init(msi_map *m, size_t expected)
{
    size_t capacity = 16U;
    xx_mem_zero(m, sizeof(*m));
    while (capacity < expected * 2U + 2U) {
        if (capacity > SIZE_MAX / 2U / sizeof(*m->keys)) return false;
        capacity *= 2U;
    }
    m->keys = (const char **)xx_mem_calloc(capacity, sizeof(*m->keys));
    m->values = (uint32_t *)xx_mem_alloc(capacity * sizeof(*m->values));
    if (!m->keys || !m->values) {
        xx_mem_free((void *)m->keys);
        xx_mem_free(m->values);
        xx_mem_zero(m, sizeof(*m));
        return false;
    }
    m->mask = capacity - 1U;
    return true;
}

static void msi_map_free(msi_map *m)
{
    xx_mem_free((void *)m->keys);
    xx_mem_free(m->values);
    xx_mem_zero(m, sizeof(*m));
}

/* The value slot of `key`; with insert, a new slot holding `initial`. */
static uint32_t *msi_map_slot(msi_map *m, const char *key, bool insert, uint32_t initial)
{
    uint64_t hash = UINT64_C(1469598103934665603);
    const unsigned char *p;
    size_t at;
    if (!m->keys) return NULL;
    for (p = (const unsigned char *)key; *p; ++p) hash = (hash ^ *p) * UINT64_C(1099511628211);
    at = (size_t)(hash ^ (hash >> 29)) & m->mask;
    while (m->keys[at]) {
        if (!xx_rt_strcmp(m->keys[at], key)) return &m->values[at];
        at = (at + 1U) & m->mask;
    }
    if (!insert || m->count * 2U >= m->mask) return NULL;
    m->keys[at] = key;
    m->values[at] = initial;
    ++m->count;
    return &m->values[at];
}

/* Keys of a table. Identifiers are case-sensitive in a database, and the
 * reference reader compares them without case: a key is looked up as
 * written first, then without case when exactly one key reads so. Both
 * agree wherever the reference reader accepts the database. */
typedef struct msi_index {
    msi_map exact, folded;
} msi_index;

static bool msi_index_init(msi_index *x, size_t expected)
{
    if (!msi_map_init(&x->exact, expected)) return false;
    if (!msi_map_init(&x->folded, expected)) {
        msi_map_free(&x->exact);
        return false;
    }
    return true;
}

static void msi_index_free(msi_index *x)
{
    msi_map_free(&x->exact);
    msi_map_free(&x->folded);
}

/* False for a key that is there already; values are distinct row numbers. */
static bool msi_index_add(msi_arena *a, msi_index *x, const char *key, uint32_t value)
{
    const char *folded = msi_fold(a, key);
    uint32_t *slot = folded ? msi_map_slot(&x->exact, key, true, value) : NULL;
    if (!slot || *slot != value) return false;
    slot = msi_map_slot(&x->folded, folded, true, value);
    if (!slot) return false;
    if (*slot != value) *slot = MSI_NONE; /* several keys differ in case only */
    return true;
}

static uint32_t msi_index_find(msi_arena *a, msi_index *x, const char *key)
{
    uint32_t *slot = msi_map_slot(&x->exact, key, false, 0U);
    const char *folded;
    if (slot) return *slot;
    folded = msi_fold(a, key);
    slot = folded ? msi_map_slot(&x->folded, folded, false, 0U) : NULL;
    return slot ? *slot : MSI_NONE;
}

/* ---- the bound package ----------------------------------------------- */

typedef struct msi_cabinet {
    xx_io_device *device;             /* a view of the cabinet stream, or the cabinet file beside the package */
    xx_cab *reader;
    xx_archive_record_state *records; /* the cab reader's iteration: its folder cache serves the members */
    bool used;                        /* a member was read since the last release */
} msi_cabinet;

struct msi_session;
typedef struct msi_file {
    struct msi_session *session;
    const char *name; /* output path, UTF-8, '/' separated */
    char *external;   /* a source file beside the package, when not in a cabinet */
    int64_t size;
    uint32_t cabinet, record;
    uint16_t method, date, time, attributes; /* of the cabinet record */
} msi_file;

typedef struct msi_session {
    xx_cfbf_streams *streams;
    msi_arena names;
    msi_file *files;
    size_t file_count;
    msi_cabinet *cabinets;
    size_t cabinet_count;
    size_t view_runs_left; /* run budget of the cabinet stream views */
    int64_t archive_size;
} msi_session;

static void msi_session_free(msi_session *session)
{
    size_t i;
    if (!session) return;
    for (i = 0U; i < session->cabinet_count; ++i) {
        msi_cabinet *cabinet = &session->cabinets[i];
        if (cabinet->records) xx_cab_free_archive_records_reading(&cabinet->reader->format, cabinet->records);
        if (cabinet->reader) xx_cab_free(cabinet->reader);
        if (cabinet->device) xx_io_close(cabinet->device);
    }
    xx_mem_free(session->cabinets);
    for (i = 0U; i < session->file_count; ++i) xx_mem_free(session->files[i].external);
    xx_mem_free(session->files);
    msi_arena_free(&session->names);
    /* Views of mini streams read the parser's memory: it goes last. */
    xx_cfbf_streams_close(session->streams);
    xx_mem_free(session);
}

/* ---- tables ---------------------------------------------------------- */

enum { MSI_S_POOL, MSI_S_DATA, MSI_S_COLUMNS, MSI_S_FILE, MSI_S_MEDIA, MSI_S_COMPONENT, MSI_S_DIRECTORY, MSI_S_COUNT };
static const char *const msi_stream_names[MSI_S_COUNT] = {"_stringpool", "_stringdata", "_columns", "file", "media", "component", "directory"};

typedef struct msi_column {
    uint32_t name; /* string id */
    uint16_t number, type;
    uint8_t width;
    bool text;
    size_t offset; /* of the column's values in the table stream */
} msi_column;

typedef struct msi_table {
    uint8_t *bytes;
    size_t size;
    msi_column *columns;
    size_t column_count;
    uint32_t rows;
    bool usable;
} msi_table;

typedef struct msi_row {
    const char *key, *key_folded, *base, *base_folded, *component, *name, *name_folded;
    char *external;
    int64_t size;
    int32_t sequence;
    uint32_t order, cabinet, record;
    uint16_t attributes, method, date, time, record_attributes;
} msi_row;

typedef struct msi_media {
    int32_t disk, last_sequence;
    uint32_t order;
    const char *cabinet;
} msi_media;

typedef struct msi_directory {
    const char *key, *parent, *target, *source;
    bool root;
} msi_directory;

typedef struct msi_work {
    Abstractformat *format;
    xx_pd_struct *pd;
    msi_session *session;
    msi_arena scratch; /* strings of the bind only */
    size_t stream[MSI_S_COUNT];
    bool found[MSI_S_COUNT];
    uint64_t loaded;
    /* String pool. */
    uint8_t *data;
    size_t data_size;
    uint32_t *offsets; /* count + 1 */
    uint32_t count;
    unsigned width; /* bytes of a string id in tables */
    uint32_t codepage;
    const xx_codepage *decoder;
    msi_table tables[MSI_S_COUNT];
    msi_row *rows;
    uint32_t row_count;
    msi_media *media;
    uint32_t media_count;
    uint64_t cabinet_records; /* records of the cabinets bound so far */
    /* Component -> Directory layout; optional. */
    bool layout;
    msi_index components; /* key -> index into component_directory */
    const char **component_directory;
    msi_index directories; /* key -> index into directory */
    msi_directory *directory;
    /* Root-level streams that are not tables: name -> stream index. */
    msi_map embedded;
} msi_work;

static bool msi_stop(const msi_work *w)
{
    return w->pd && xx_pd_is_stopped(w->pd);
}

static bool msi_ascii_iequal(const uint8_t *bytes, size_t n, const char *lower)
{
    size_t i;
    for (i = 0U; i < n; ++i) {
        unsigned char c = bytes[i];
        if (c >= 'A' && c <= 'Z') c = (unsigned char)(c + 32U);
        if (!lower[i] || c != (unsigned char)lower[i]) return false;
    }
    return !lower[n];
}

/* A stream's stored name with the package's six-bit packing undone, UTF-8.
 * Returns the length; *table tells whether it names a table. */
static size_t msi_stream_name(const uint16_t *raw, size_t units, char *out, size_t capacity, bool *table)
{
    static const char alphabet[] = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz._";
    size_t i = 0U, used = 0U;
    *table = units && raw[0] == 0x4840U;
    if (*table) i = 1U;
    for (; i < units; ++i) {
        uint32_t c = raw[i];
        if (used + 5U > capacity) return 0U;
        if (c >= 0x3800U && c <= 0x47FFU) {
            c -= 0x3800U;
            out[used++] = alphabet[c & 0x3FU];
            out[used++] = alphabet[(c >> 6) & 0x3FU];
            continue;
        }
        if (c >= 0x4800U && c <= 0x483FU) {
            out[used++] = alphabet[c - 0x4800U];
            continue;
        }
        if (c >= 0xD800U && c <= 0xDBFFU && i + 1U < units && raw[i + 1U] >= 0xDC00U && raw[i + 1U] <= 0xDFFFU) {
            c = 0x10000U + ((c - 0xD800U) << 10) + ((uint32_t)raw[i + 1U] - 0xDC00U);
            ++i;
        } else if (c >= 0xD800U && c <= 0xDFFFU) {
            return 0U;
        }
        if (c < 0x80U) {
            out[used++] = (char)c;
        } else if (c < 0x800U) {
            out[used++] = (char)(0xC0U | (c >> 6));
            out[used++] = (char)(0x80U | (c & 0x3FU));
        } else if (c < 0x10000U) {
            out[used++] = (char)(0xE0U | (c >> 12));
            out[used++] = (char)(0x80U | ((c >> 6) & 0x3FU));
            out[used++] = (char)(0x80U | (c & 0x3FU));
        } else {
            out[used++] = (char)(0xF0U | (c >> 18));
            out[used++] = (char)(0x80U | ((c >> 12) & 0x3FU));
            out[used++] = (char)(0x80U | ((c >> 6) & 0x3FU));
            out[used++] = (char)(0x80U | (c & 0x3FU));
        }
    }
    out[used] = 0;
    return used;
}

static bool msi_load(msi_work *w, size_t index, uint64_t cap, uint8_t **data, size_t *size)
{
    uint64_t n = xx_cfbf_streams_size(w->session->streams, index);
    if (n > cap || n > MSI_MAX_LOADED - w->loaded || !xx_cfbf_streams_read(w->session->streams, index, cap, data, size, w->pd)) return false;
    w->loaded += n;
    return true;
}

/* The table streams by name, and the other root-level streams for the
 * Media table's "#name" cabinets. Names that differ only in case (tables)
 * or not at all after unpacking (streams) are ambiguous. */
static bool msi_find_streams(msi_work *w)
{
    xx_cfbf_streams *streams = w->session->streams;
    size_t count = xx_cfbf_streams_count(streams), i, k;
    if (!msi_map_init(&w->embedded, count)) return false;
    for (i = 0U; i < count; ++i) {
        uint16_t raw[32];
        char name[160];
        bool root = false, table = false;
        size_t units = xx_cfbf_streams_raw_name(streams, i, raw, &root), n;
        if ((i & 0xFFU) == 0U && msi_stop(w)) return false;
        if (!units || !root) continue;
        n = msi_stream_name(raw, units, name, sizeof(name), &table);
        if (!n) continue;
        if (table) {
            for (k = 0U; k < MSI_S_COUNT; ++k) {
                if (!msi_ascii_iequal((const uint8_t *)name, n, msi_stream_names[k])) continue;
                if (w->found[k]) return false;
                w->found[k] = true;
                w->stream[k] = i;
            }
        } else {
            const char *key = msi_copy(&w->scratch, name, n);
            uint32_t *slot = key ? msi_map_slot(&w->embedded, key, true, (uint32_t)i) : NULL;
            if (!slot) return false;
            if (*slot != (uint32_t)i) *slot = MSI_NONE; /* the same name twice */
        }
    }
    return true;
}

/* Walks the pool entries. `wide_second` selects the reading of a long
 * string: true = {0, references}{u32 length}, false = {0, high word}{low
 * word, references}. Fills offsets[0..count] when given. */
static bool msi_pool_walk(const uint8_t *pool, size_t pool_size, size_t data_size, bool wide_second, uint32_t *offsets, uint32_t *count_out, uint64_t *total_out,
                          bool *long_seen)
{
    size_t at = 4U;
    uint32_t count = 0U;
    uint64_t total = 0U;
    while (at + 4U <= pool_size) {
        uint32_t length = xx_data_get_u16(pool + at, 2, 0, false), second = xx_data_get_u16(pool + at + 2U, 2, 0, false);
        at += 4U;
        if (!length && second) {
            if (at + 4U > pool_size) return false;
            length = xx_data_get_u16(pool + at, 2, 0, false);
            length |= (wide_second ? (uint32_t)xx_data_get_u16(pool + at + 2U, 2, 0, false) : second) << 16;
            at += 4U;
            *long_seen = true;
        }
        if (offsets) offsets[count] = (uint32_t)total;
        total += length;
        if (total > data_size) return false;
        ++count;
    }
    if (offsets) offsets[count] = (uint32_t)total;
    *count_out = count;
    *total_out = total;
    return true;
}

static bool msi_parse_pool(msi_work *w)
{
    uint8_t *pool = NULL;
    size_t pool_size = 0U;
    uint32_t count[2] = {0U, 0U};
    uint64_t total[2] = {0U, 0U};
    bool ok[2] = {false, false}, wide = false, result = false;
    unsigned pick = 0U, high;
    if (!msi_load(w, w->stream[MSI_S_POOL], MSI_MAX_POOL_BYTES, &pool, &pool_size) || !msi_load(w, w->stream[MSI_S_DATA], MSI_MAX_DATA_BYTES, &w->data, &w->data_size) ||
        pool_size < 4U)
        goto done;
    high = xx_data_get_u16(pool + 2U, 2, 0, false);
    w->codepage = xx_data_get_u16(pool, 2, 0, false) | ((uint32_t)(high & 0x7FFFU) << 16);
    w->width = (high & 0x8000U) ? 3U : 2U;
    ok[0] = msi_pool_walk(pool, pool_size, w->data_size, true, NULL, &count[0], &total[0], &wide);
    if (wide) {
        bool unused = false;
        ok[1] = msi_pool_walk(pool, pool_size, w->data_size, false, NULL, &count[1], &total[1], &unused);
        /* The other reading only when it alone accounts for every string
         * byte, or alone fits. */
        if (ok[1] && !(ok[0] && total[0] == w->data_size) && (total[1] == w->data_size || !ok[0])) pick = 1U;
    }
    if (!ok[pick]) goto done;
    w->offsets = (uint32_t *)xx_mem_alloc(((size_t)count[pick] + 1U) * sizeof(*w->offsets));
    if (!w->offsets || !msi_pool_walk(pool, pool_size, w->data_size, pick == 0U, w->offsets, &w->count, &total[pick], &wide)) goto done;
    /* Code page 0 is "neutral": such a database is meant to hold ASCII, and
     * what else it holds is read as Windows-1252. UTF-16 pools do not exist. */
    if (w->codepage == 1200U || w->codepage == 1201U) goto done;
    w->decoder = w->codepage == 65001U ? NULL : xx_codepage_by_number(w->codepage ? w->codepage : 1252U);
    result = true;
done:
    xx_mem_free(pool);
    return result;
}

/* The bytes of string `id`. Id 0 (a null cell) is the empty string; an id
 * outside the pool, or one whose entry is empty, is an error. */
static bool msi_raw(const msi_work *w, uint32_t id, const uint8_t **bytes, size_t *n)
{
    *bytes = w->data;
    *n = 0U;
    if (!id) return true;
    if (id > w->count || w->offsets[id] == w->offsets[id - 1U]) return false;
    *bytes = w->data + w->offsets[id - 1U];
    *n = (size_t)(w->offsets[id] - w->offsets[id - 1U]);
    return true;
}

/* String `id` as UTF-8 in the scratch arena; NULL when it cannot be read
 * (bad id, NUL inside, bytes the code page does not define, too long). */
static const char *msi_text(msi_work *w, uint32_t id)
{
    const uint8_t *bytes;
    size_t n, i, used = 0U, written = 0U;
    bool ascii = true;
    char *out;
    if (!msi_raw(w, id, &bytes, &n) || n > MSI_MAX_TEXT) return NULL;
    if (!n) return "";
    for (i = 0U; i < n; ++i) {
        if (!bytes[i]) return NULL;
        if (bytes[i] >= 0x80U) ascii = false;
    }
    if (ascii || w->codepage == 65001U) {
        for (i = 0U; !ascii && i < n;) {
            uint32_t scalar;
            size_t k = msi_utf8_scalar(bytes + i, n - i, &scalar);
            if (!k) return NULL;
            i += k;
        }
        return msi_copy(&w->scratch, (const char *)bytes, n);
    }
    if (!w->decoder) return NULL;
    out = msi_alloc(&w->scratch, n * 4U + 1U);
    if (!out || xx_codepage_to_utf8(w->decoder, bytes, n, (unsigned char *)out, n * 4U, &used, &written) != XX_CODEPAGE_OK || used != n || written > n * 4U) return NULL;
    out[written] = 0;
    return out;
}

static uint32_t msi_ref(const uint8_t *p, unsigned width)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | (width == 3U ? (uint32_t)p[2] << 16 : 0U);
}

static int32_t msi_i16(const uint8_t *p)
{
    uint32_t raw = xx_data_get_u16(p, 2, 0, false);
    return raw ? (int32_t)(int16_t)(uint16_t)(raw ^ 0x8000U) : 0;
}

/* _Columns: the columns of the four tables this reader uses. Rows of other
 * tables are passed over; a row of a used table must be sound. */
static bool msi_parse_columns(msi_work *w)
{
    uint8_t *bytes = NULL;
    size_t size = 0U, row_bytes = (size_t)w->width * 2U + 4U, rows, i;
    size_t number_at, name_at, type_at;
    uint32_t last_id = 0U;
    unsigned last_table = MSI_S_COUNT, k;
    bool result = false;
    if (!msi_load(w, w->stream[MSI_S_COLUMNS], MSI_MAX_TABLE_BYTES, &bytes, &size) || !size || size % row_bytes) goto done;
    rows = size / row_bytes;
    if (rows > MSI_MAX_COLUMN_ROWS) goto done;
    number_at = rows * w->width;
    name_at = number_at + rows * 2U;
    type_at = name_at + rows * w->width;
    for (i = 0U; i < rows; ++i) {
        uint32_t table_id = msi_ref(bytes + i * w->width, w->width);
        msi_table *table;
        msi_column *column;
        const uint8_t *raw;
        size_t n;
        int32_t number, type;
        if (table_id != last_id) {
            last_id = table_id;
            last_table = MSI_S_COUNT;
            if (table_id && msi_raw(w, table_id, &raw, &n))
                for (k = MSI_S_FILE; k < MSI_S_COUNT; ++k)
                    if (msi_ascii_iequal(raw, n, msi_stream_names[k])) last_table = k;
        }
        if (last_table == MSI_S_COUNT) continue;
        table = &w->tables[last_table];
        number = msi_i16(bytes + number_at + i * 2U);
        type = msi_i16(bytes + type_at + i * 2U);
        if (number <= 0 || number > (int32_t)MSI_MAX_COLUMNS || type <= 0 || table->column_count >= MSI_MAX_COLUMNS) goto done;
        if (!table->columns) {
            table->columns = (msi_column *)xx_mem_calloc(MSI_MAX_COLUMNS, sizeof(*table->columns));
            if (!table->columns) goto done;
        }
        column = &table->columns[table->column_count++];
        column->name = msi_ref(bytes + name_at + i * w->width, w->width);
        if (!msi_raw(w, column->name, &raw, &n) || !n) goto done;
        column->number = (uint16_t)number;
        column->type = (uint16_t)type;
        /* A string column holds string ids; a stream ("binary") column,
         * type 0x0900 with or without the nullable bit, holds a 2-byte
         * marker; integers take 2 bytes, or 4 when declared so. */
        column->text = (type & 0x0800) != 0 && (type & ~0x1000) != 0x0900;
        column->width = (uint8_t)(column->text ? w->width : ((type & 0x0800) == 0 && (type & 0xFF) == 4 ? 4U : 2U));
    }
    result = true;
done:
    xx_mem_free(bytes);
    return result;
}

/* Orders a table's columns by number and lays its stream out: the numbers
 * must be 1..n, the names distinct without case, integer widths up to 2
 * (stored in 2 bytes) or 4, and the stream a whole number of rows. */
static bool msi_prepare_table(msi_work *w, unsigned which, uint32_t max_rows)
{
    msi_table *table = &w->tables[which];
    size_t i, j, row_bytes = 0U, offset = 0U;
    table->usable = false;
    if (!table->columns || !table->column_count || !w->found[which]) return false;
    for (i = 1U; i < table->column_count; ++i) {
        msi_column value = table->columns[i];
        for (j = i; j && table->columns[j - 1U].number > value.number; --j) table->columns[j] = table->columns[j - 1U];
        table->columns[j] = value;
    }
    for (i = 0U; i < table->column_count; ++i) {
        const msi_column *column = &table->columns[i];
        const uint8_t *name, *other;
        size_t n, m;
        if (column->number != i + 1U || (!column->text && (column->type & 0xFFU) > 2U && (column->type & 0xFFU) != 4U)) return false;
        if (!msi_raw(w, column->name, &name, &n)) return false;
        for (j = 0U; j < i; ++j) {
            size_t at;
            if (!msi_raw(w, table->columns[j].name, &other, &m) || m != n) continue;
            for (at = 0U; at < n; ++at) {
                unsigned char a = name[at], b = other[at];
                if (a >= 'A' && a <= 'Z') a = (unsigned char)(a + 32U);
                if (b >= 'A' && b <= 'Z') b = (unsigned char)(b + 32U);
                if (a != b) break;
            }
            if (at == n) return false;
        }
        row_bytes += column->width;
    }
    if (!row_bytes || row_bytes > MSI_MAX_ROW_BYTES || !msi_load(w, w->stream[which], MSI_MAX_TABLE_BYTES, &table->bytes, &table->size) || table->size % row_bytes ||
        table->size / row_bytes > max_rows)
        return false;
    table->rows = (uint32_t)(table->size / row_bytes);
    for (i = 0U; i < table->column_count; ++i) {
        table->columns[i].offset = offset;
        offset += (size_t)table->rows * table->columns[i].width;
    }
    table->usable = true;
    return true;
}

/* The first column named `name` (lower case here, any case there): its
 * index, or MSI_NONE. `text` and `int_width` give the required shape;
 * int_width 6 accepts a 2- or a 4-byte integer. */
static uint32_t msi_column_find(const msi_work *w, const msi_table *table, const char *name, bool text, unsigned int_width)
{
    size_t i;
    for (i = 0U; i < table->column_count; ++i) {
        const msi_column *column = &table->columns[i];
        const uint8_t *raw;
        size_t n;
        unsigned declared = column->type & 0xFFU;
        if (!msi_raw(w, column->name, &raw, &n) || !msi_ascii_iequal(raw, n, name)) continue;
        if (column->text != text) return MSI_NONE;
        if (!text && !(declared == int_width || (int_width == 6U && (declared == 2U || declared == 4U)))) return MSI_NONE;
        return (uint32_t)i;
    }
    return MSI_NONE;
}

static uint32_t msi_cell_ref(const msi_table *table, uint32_t column, uint32_t row)
{
    const msi_column *c = &table->columns[column];
    return msi_ref(table->bytes + c->offset + (size_t)row * c->width, c->width);
}

static int64_t msi_cell_int(const msi_table *table, uint32_t column, uint32_t row)
{
    const msi_column *c = &table->columns[column];
    const uint8_t *p = table->bytes + c->offset + (size_t)row * c->width;
    if (c->width == 4U) {
        uint32_t raw = xx_data_get_u32(p, 4, 0, false);
        return raw ? (int64_t)(int32_t)(raw ^ UINT32_C(0x80000000)) : 0;
    }
    return msi_i16(p);
}

/* "short|long": the long name. */
static const char *msi_long_name(const char *text)
{
    const char *bar = xx_rt_strchr(text, '|');
    return bar ? bar + 1 : text;
}

static int msi_row_compare(const void *a, const void *b)
{
    const msi_row *x = (const msi_row *)a, *y = (const msi_row *)b;
    if (x->sequence != y->sequence) return x->sequence < y->sequence ? -1 : 1;
    return x->order < y->order ? -1 : x->order > y->order;
}

static bool msi_parse_files(msi_work *w)
{
    const msi_table *table = &w->tables[MSI_S_FILE];
    uint32_t c_key = msi_column_find(w, table, "file", true, 0U), c_component = msi_column_find(w, table, "component_", true, 0U);
    uint32_t c_name = msi_column_find(w, table, "filename", true, 0U), c_size = msi_column_find(w, table, "filesize", false, 4U);
    uint32_t c_attributes = msi_column_find(w, table, "attributes", false, 2U), c_sequence = msi_column_find(w, table, "sequence", false, 6U);
    msi_map keys;
    uint32_t i;
    bool result = false;
    if (c_key == MSI_NONE || c_component == MSI_NONE || c_name == MSI_NONE || c_size == MSI_NONE || c_attributes == MSI_NONE || c_sequence == MSI_NONE || !table->rows)
        return false;
    w->rows = (msi_row *)xx_mem_calloc(table->rows, sizeof(*w->rows));
    if (!w->rows || !msi_map_init(&keys, table->rows)) return false;
    for (i = 0U; i < table->rows; ++i) {
        msi_row *row = &w->rows[i];
        const char *name, *component;
        uint32_t *slot;
        int64_t size = msi_cell_int(table, c_size, i), attributes = msi_cell_int(table, c_attributes, i), sequence = msi_cell_int(table, c_sequence, i);
        if ((i & 0x3FFU) == 0U && msi_stop(w)) goto done;
        row->key = msi_text(w, msi_cell_ref(table, c_key, i));
        component = msi_text(w, msi_cell_ref(table, c_component, i));
        name = msi_text(w, msi_cell_ref(table, c_name, i));
        if (!row->key || !*row->key || !component || !*component || !name || size < 0 || size > INT32_MAX || attributes < 0 || attributes > 0x7FFF ||
            (attributes & 0x6000) == 0x6000 || sequence <= 0 || sequence > INT32_MAX)
            goto done;
        row->base = msi_long_name(name);
        if (!msi_safe_base(row->base, xx_rt_strlen(row->base), NULL)) goto done;
        row->key_folded = msi_fold(&w->scratch, row->key);
        row->base_folded = msi_fold(&w->scratch, row->base);
        row->component = component;
        /* File is the primary key: an insert returns the earlier row's slot. */
        slot = row->key_folded && row->base_folded ? msi_map_slot(&keys, row->key, true, i) : NULL;
        if (!slot || *slot != i) goto done;
        row->size = size;
        row->attributes = (uint16_t)attributes;
        row->sequence = (int32_t)sequence;
        row->order = i;
        row->cabinet = MSI_NONE;
        row->record = MSI_NONE;
    }
    w->row_count = table->rows;
    xx_rt_qsort(w->rows, w->row_count, sizeof(*w->rows), msi_row_compare);
    result = true;
done:
    msi_map_free(&keys);
    return result;
}

static int msi_media_compare(const void *a, const void *b)
{
    const msi_media *x = (const msi_media *)a, *y = (const msi_media *)b;
    if (x->disk != y->disk) return x->disk < y->disk ? -1 : 1;
    return x->order < y->order ? -1 : x->order > y->order;
}

static bool msi_parse_media(msi_work *w)
{
    const msi_table *table = &w->tables[MSI_S_MEDIA];
    uint32_t c_disk = msi_column_find(w, table, "diskid", false, 2U), c_last = msi_column_find(w, table, "lastsequence", false, 6U);
    uint32_t c_cabinet = msi_column_find(w, table, "cabinet", true, 0U), i;
    if (c_disk == MSI_NONE || c_last == MSI_NONE || c_cabinet == MSI_NONE || !table->rows) return false;
    w->media = (msi_media *)xx_mem_calloc(table->rows, sizeof(*w->media));
    if (!w->media) return false;
    for (i = 0U; i < table->rows; ++i) {
        int64_t disk = msi_cell_int(table, c_disk, i), last = msi_cell_int(table, c_last, i);
        w->media[i].cabinet = msi_text(w, msi_cell_ref(table, c_cabinet, i));
        if (!w->media[i].cabinet || disk <= 0 || last < 0) return false;
        w->media[i].disk = (int32_t)disk;
        w->media[i].last_sequence = (int32_t)last;
        w->media[i].order = i;
    }
    w->media_count = table->rows;
    xx_rt_qsort(w->media, w->media_count, sizeof(*w->media), msi_media_compare);
    return true;
}

/* One side of a DefaultDir value: the long name, "." or a safe base name. */
static const char *msi_directory_part(const char *value)
{
    const char *name;
    if (!*value) return NULL;
    name = msi_long_name(value);
    if (xx_rt_strcmp(name, ".") && !msi_safe_base(name, xx_rt_strlen(name), NULL)) return NULL;
    return name;
}

/* The Component and Directory tables, which place a file in the target
 * tree (and a source file beside the package): every component names a
 * directory, every directory but the single root TARGETDIR a parent, and
 * every file a component. A layout that fails this is not used. */
static bool msi_parse_layout(msi_work *w)
{
    const msi_table *components = &w->tables[MSI_S_COMPONENT], *directories = &w->tables[MSI_S_DIRECTORY];
    uint32_t c_component, c_directory, d_directory, d_parent, d_default, i, roots = 0U;
    if (!msi_prepare_table(w, MSI_S_COMPONENT, MSI_MAX_ROWS) || !msi_prepare_table(w, MSI_S_DIRECTORY, MSI_MAX_ROWS)) return false;
    c_component = msi_column_find(w, components, "component", true, 0U);
    c_directory = msi_column_find(w, components, "directory_", true, 0U);
    d_directory = msi_column_find(w, directories, "directory", true, 0U);
    d_parent = msi_column_find(w, directories, "directory_parent", true, 0U);
    d_default = msi_column_find(w, directories, "defaultdir", true, 0U);
    if (c_component == MSI_NONE || c_directory == MSI_NONE || d_directory == MSI_NONE || d_parent == MSI_NONE || d_default == MSI_NONE) return false;
    w->component_directory = (const char **)xx_mem_calloc(components->rows ? components->rows : 1U, sizeof(*w->component_directory));
    w->directory = (msi_directory *)xx_mem_calloc(directories->rows ? directories->rows : 1U, sizeof(*w->directory));
    if (!w->component_directory || !w->directory || !msi_index_init(&w->components, components->rows) || !msi_index_init(&w->directories, directories->rows)) return false;
    for (i = 0U; i < directories->rows; ++i) {
        msi_directory *d = &w->directory[i];
        const char *value = msi_text(w, msi_cell_ref(directories, d_default, i));
        const char *target, *colon;
        if ((i & 0x3FFU) == 0U && msi_stop(w)) return false;
        d->key = msi_text(w, msi_cell_ref(directories, d_directory, i));
        d->parent = msi_text(w, msi_cell_ref(directories, d_parent, i));
        if (!d->key || !*d->key || !d->parent || !value || !*value) return false;
        colon = xx_rt_strchr(value, ':');
        target = msi_copy(&w->scratch, value, colon ? (size_t)(colon - value) : xx_rt_strlen(value));
        if (!target) return false;
        d->target = msi_directory_part(target);
        d->source = colon ? msi_directory_part(colon + 1) : d->target;
        if (!d->target || !d->source || !msi_index_add(&w->scratch, &w->directories, d->key, i)) return false;
    }
    for (i = 0U; i < directories->rows; ++i) {
        msi_directory *d = &w->directory[i];
        uint32_t parent = *d->parent ? msi_index_find(&w->scratch, &w->directories, d->parent) : i;
        d->root = parent == i;
        if (d->root) {
            if (!msi_ascii_iequal((const uint8_t *)d->key, xx_rt_strlen(d->key), "targetdir")) return false;
            ++roots;
        } else if (parent == MSI_NONE) {
            return false;
        }
    }
    if (roots != 1U) return false;
    for (i = 0U; i < components->rows; ++i) {
        const char *key = msi_text(w, msi_cell_ref(components, c_component, i));
        if ((i & 0x3FFU) == 0U && msi_stop(w)) return false;
        w->component_directory[i] = msi_text(w, msi_cell_ref(components, c_directory, i));
        if (!key || !*key || !w->component_directory[i] || !*w->component_directory[i] || !msi_index_add(&w->scratch, &w->components, key, i) ||
            msi_index_find(&w->scratch, &w->directories, w->component_directory[i]) == MSI_NONE)
            return false;
    }
    for (i = 0U; i < w->row_count; ++i)
        if (msi_index_find(&w->scratch, &w->components, w->rows[i].component) == MSI_NONE) return false;
    return true;
}

/* "<dir>/<dir>/" of a file's component, by the target or the source names
 * of the Directory chain below the root; "." parts are passed over. NULL
 * for a chain that is broken, cyclic or deeper than 256. */
static const char *msi_directory_path(msi_work *w, const msi_row *row, bool source)
{
    const char *parts[MSI_MAX_DEPTH];
    size_t count = 0U, steps = 0U, total = 0U, i;
    uint32_t at = msi_index_find(&w->scratch, &w->components, row->component);
    const char *current;
    char *out, *p;
    if (at == MSI_NONE) return NULL;
    current = w->component_directory[at];
    for (;;) {
        const msi_directory *d;
        at = msi_index_find(&w->scratch, &w->directories, current);
        if (at == MSI_NONE || ++steps > MSI_MAX_DEPTH) return NULL;
        d = &w->directory[at];
        if (d->root) break;
        current = source ? d->source : d->target;
        if (xx_rt_strcmp(current, ".")) {
            parts[count++] = current;
            total += xx_rt_strlen(current) + 1U;
        }
        current = d->parent;
    }
    out = msi_alloc(&w->scratch, total + 1U);
    if (!out) return NULL;
    p = out;
    for (i = count; i; --i) {
        size_t n = xx_rt_strlen(parts[i - 1U]);
        xx_mem_copy(p, parts[i - 1U], n);
        p += n;
        *p++ = '/';
    }
    *p = 0;
    return out;
}

static const char *msi_join(msi_arena *a, const char *first, const char *second, const char *third)
{
    size_t n1 = xx_rt_strlen(first), n2 = xx_rt_strlen(second), n3 = xx_rt_strlen(third);
    char *out = msi_alloc(a, n1 + n2 + n3 + 1U);
    if (!out) return NULL;
    xx_mem_copy(out, first, n1);
    xx_mem_copy(out + n1, second, n2);
    xx_mem_copy(out + n1 + n2, third, n3);
    out[n1 + n2 + n3] = 0;
    return out;
}

/* Adds the folders of one folded output path to the set: every prefix
 * that ends before a '/'. The path is cut in place while it is looked up. */
static bool msi_add_folders(msi_work *w, msi_map *folders, char *folded)
{
    char *p;
    for (p = folded; *p; ++p) {
        uint32_t *slot;
        if (*p != '/') continue;
        *p = 0;
        slot = msi_map_slot(folders, folded, false, 0U);
        if (!slot) {
            const char *key = msi_copy(&w->scratch, folded, (size_t)(p - folded));
            slot = key ? msi_map_slot(folders, key, true, 0U) : NULL;
        }
        *p = '/';
        if (!slot) return false;
    }
    return true;
}

/* A file whose output name is also a folder of another output name cannot
 * be written beside it ("cmake" and "CMake/share/..."): it moves to the
 * key namespace as well. The reference reader lists both names unchanged.
 * False when names still clash afterwards. */
static bool msi_names_apart(msi_work *w)
{
    msi_map folders, names;
    size_t slashes = 0U;
    uint32_t i, moved = 0U;
    unsigned round;
    bool result = false;
    for (i = 0U; i < w->row_count; ++i) {
        const char *p;
        for (p = w->rows[i].name; *p; ++p)
            if (*p == '/') ++slashes;
    }
    if (!slashes) return true; /* no folder at all */
    xx_mem_zero(&folders, sizeof(folders));
    xx_mem_zero(&names, sizeof(names));
    /* Round 0 finds the files to move, round 1 checks the final names. */
    for (round = 0U; round < 2U; ++round) {
        msi_map_free(&folders);
        msi_map_free(&names);
        if (slashes > SIZE_MAX / 4U || !msi_map_init(&folders, slashes + 2U * (size_t)moved) || !msi_map_init(&names, w->row_count)) goto done;
        for (i = 0U; i < w->row_count; ++i) {
            char *folded = msi_fold(&w->scratch, w->rows[i].name);
            uint32_t *slot;
            if ((i & 0x3FFU) == 0U && msi_stop(w)) goto done;
            if (!folded || !msi_add_folders(w, &folders, folded)) goto done;
            slot = msi_map_slot(&names, folded, true, i);
            if (!slot || *slot != i) goto done;
            w->rows[i].name_folded = folded;
        }
        for (i = 0U; i < w->row_count; ++i) {
            msi_row *row = &w->rows[i];
            const char *part, *name;
            if (!msi_map_slot(&folders, row->name_folded, false, 0U)) continue;
            if (round) goto done;
            part = msi_join(&w->scratch, "id_", row->key, "/");
            if (!part || !msi_safe_base(part, xx_rt_strlen(part) - 1U, NULL)) goto done;
            name = msi_join(&w->scratch, "__msi/", part, row->base);
            if (!name || !msi_safe_path(name)) goto done;
            row->name = name;
            ++moved;
        }
        if (!moved) break;
    }
    result = true;
done:
    msi_map_free(&folders);
    msi_map_free(&names);
    return result;
}

/* Output names, as the reference reader assigns them, in Sequence order:
 * the long file name; a name that several files share (without case) gets
 * its component's target directory in front; and what still collides with
 * an earlier name goes to "__msi/id_<File key>/<name>". */
static bool msi_assign_names(msi_work *w)
{
    msi_map counts, taken;
    uint32_t i;
    bool result = false;
    if (!msi_map_init(&counts, w->row_count)) return false;
    if (!msi_map_init(&taken, w->row_count)) {
        msi_map_free(&counts);
        return false;
    }
    for (i = 0U; i < w->row_count; ++i) {
        uint32_t *slot = msi_map_slot(&counts, w->rows[i].base_folded, true, 0U);
        if (!slot) goto done;
        ++*slot;
    }
    for (i = 0U; i < w->row_count; ++i) {
        msi_row *row = &w->rows[i];
        const char *name = row->base, *folded;
        uint32_t *slot = msi_map_slot(&counts, row->base_folded, false, 0U);
        bool by_key = false;
        if ((i & 0x3FFU) == 0U && msi_stop(w)) goto done;
        if (slot && *slot > 1U) {
            /* Without a usable layout there is no directory to tell the
             * files apart: the key does (the reference reader gives up). */
            const char *directory = w->layout ? msi_directory_path(w, row, false) : NULL;
            if (w->layout && !directory) goto done;
            if (directory) name = msi_join(&w->scratch, directory, row->base, "");
            else by_key = true;
            if (!name) goto done;
        }
        folded = by_key ? NULL : msi_fold(&w->scratch, name);
        if (!by_key && !folded) goto done;
        if (by_key || msi_map_slot(&taken, folded, false, 0U)) {
            const char *part = msi_join(&w->scratch, "id_", row->key, "/");
            if (!part || !msi_safe_base(part, xx_rt_strlen(part) - 1U, NULL)) goto done;
            name = msi_join(&w->scratch, "__msi/", part, row->base);
            folded = name ? msi_fold(&w->scratch, name) : NULL;
            if (!folded) goto done;
        }
        /* An insert returns the earlier row's slot for a name that is taken. */
        slot = msi_safe_path(name) ? msi_map_slot(&taken, folded, true, i) : NULL;
        if (!slot || *slot != i) goto done;
        row->name = name;
    }
    result = msi_names_apart(w);
done:
    msi_map_free(&counts);
    msi_map_free(&taken);
    return result;
}

/* <folder of the package>/<relative>, with the package path's separator. */
static char *msi_beside(const msi_work *w, const char *relative)
{
    const char *source = w->format->base_address ? NULL : xx_io_source_path(w->format->device);
    size_t cut = 0U, i, n = xx_rt_strlen(relative);
    char separator = '/', *path;
    if (!source) return NULL;
    for (i = 0U; source[i]; ++i)
        if (source[i] == '/' || source[i] == '\\') {
            cut = i + 1U;
            separator = source[i];
        }
    path = (char *)xx_mem_alloc(cut + n + 1U);
    if (!path) return NULL;
    if (cut) xx_mem_copy(path, source, cut);
    for (i = 0U; i < n; ++i) path[cut + i] = relative[i] == '/' ? separator : relative[i];
    path[cut + n] = 0;
    return path;
}

/* A file that is not in a cabinet lies beside the package: in the source
 * directory of its component, or in the package's folder when the media
 * has a cabinet and the file opts out of it. It must exist with the
 * declared size. */
static bool msi_bind_source_file(msi_work *w, msi_row *row, bool at_root)
{
    const char *directory = at_root ? "" : (w->layout ? msi_directory_path(w, row, true) : NULL);
    const char *relative = directory ? msi_join(&w->scratch, directory, row->base, "") : NULL;
    xx_io_device *device;
    bool result;
    if (!relative || !msi_safe_path(relative)) return false;
    row->external = msi_beside(w, relative);
    if (!row->external) return false;
    device = xx_io_file_open_regular_ro(row->external);
    result = device && xx_io_total_size(device) == row->size;
    if (device) xx_io_close(device);
    return result;
}

/* Binds rows[lo, hi) that are flagged compressed to the records of one
 * cabinet. Every such row takes the one unused record named like its key
 * or its long file name (without case); the record has the row's size, and
 * the rows keep the cabinet's order. Keys that differ in case only are told
 * apart by the one unused record that spells the key as written. */
static bool msi_bind_cabinet(msi_work *w, const msi_media *media, uint32_t lo, uint32_t hi)
{
    msi_session *session = w->session;
    const char *name = media->cabinet;
    msi_cabinet *cabinet;
    xx_archive_record_state *records;
    Abstractformat *format;
    const char **names = NULL, **stored_names = NULL;
    uint64_t *sizes = NULL;
    uint32_t *next = NULL, *info = NULL;
    uint8_t *used = NULL;
    msi_map index;
    uint32_t count = 0U, total, i, previous = MSI_NONE;
    bool result = false;
    xx_mem_zero(&index, sizeof(index));
    if (session->cabinet_count >= MSI_MAX_CABINETS) return false;
    cabinet = &session->cabinets[session->cabinet_count];
    xx_mem_zero(cabinet, sizeof(*cabinet));
    if (name[0] == '#') {
        uint32_t *slot = msi_map_slot(&w->embedded, name + 1, false, 0U);
        if (!slot || *slot == MSI_NONE) return false;
        cabinet->device = xx_cfbf_streams_open_view(session->streams, *slot, &session->view_runs_left, w->pd);
    } else {
        char *path = msi_beside(w, name);
        if (!path) return false;
        cabinet->device = xx_io_file_open_regular_ro(path);
        xx_mem_free(path);
    }
    if (!cabinet->device) return false;
    ++session->cabinet_count; /* from here the session owns and frees it */
    cabinet->reader = xx_cab_create(cabinet->device, 0);
    if (!cabinet->reader) return false;
    format = &cabinet->reader->format;
    records = cabinet->records = xx_cab_create_archive_records_reading(format, NULL, w->pd);
    if (!records || records->total_records <= 0 || records->total_records > 65535) return false;
    total = (uint32_t)records->total_records;
    /* The bound cabinets' records stay for the session: their sum follows
     * the File rows, not the number of cabinets. */
    if (total > (uint64_t)w->row_count + MSI_MAX_SPARE_RECORDS - w->cabinet_records) return false;
    w->cabinet_records += total;
    names = (const char **)xx_mem_calloc(total, sizeof(*names));
    stored_names = (const char **)xx_mem_calloc(total, sizeof(*stored_names));
    sizes = (uint64_t *)xx_mem_calloc(total, sizeof(*sizes));
    next = (uint32_t *)xx_mem_calloc(total, sizeof(*next));
    info = (uint32_t *)xx_mem_calloc(total, 4U * sizeof(*info));
    used = (uint8_t *)xx_mem_calloc(total, 1U);
    if (!names || !stored_names || !sizes || !next || !info || !used || !msi_map_init(&index, total)) goto done;
    for (;;) {
        const xx_archive_record *record = xx_cab_get_current_archive_record(format, records);
        const char *stored = record ? xx_archive_record_get_original_name(record) : NULL;
        if (!record || !stored || count >= total || msi_stop(w)) goto done;
        stored_names[count] = msi_copy(&w->scratch, stored, xx_rt_strlen(stored));
        names[count] = stored_names[count] ? msi_fold(&w->scratch, stored_names[count]) : NULL;
        if (!names[count]) goto done;
        sizes[count] = xx_archive_record_get_meta_u64(record, XX_META_ID_UNCOMPRESSED_SIZE, UINT64_MAX);
        info[count * 4U] = (uint32_t)xx_archive_record_get_meta_u64(record, XX_META_ID_COMPRESSION_METHOD, 0U);
        info[count * 4U + 1U] = (uint32_t)xx_archive_record_get_meta_u64(record, XX_META_ID_LAST_MOD_DATE, 0U);
        info[count * 4U + 2U] = (uint32_t)xx_archive_record_get_meta_u64(record, XX_META_ID_LAST_MOD_TIME, 0U);
        info[count * 4U + 3U] = (uint32_t)xx_archive_record_get_meta_u64(record, XX_META_ID_ATTRIBUTES, 0U);
        ++count;
        if (!xx_cab_archive_record_move_to_next(format, records, w->pd)) break;
    }
    if (count != total || msi_stop(w)) goto done;
    /* Records of one name are chained in cabinet order. */
    for (i = total; i; --i) {
        uint32_t *slot = msi_map_slot(&index, names[i - 1U], true, MSI_NONE);
        if (!slot) goto done;
        next[i - 1U] = *slot;
        *slot = i - 1U;
    }
    for (i = lo; i < hi; ++i) {
        msi_row *row = &w->rows[i];
        uint32_t match = MSI_NONE, matches = 0U, pass, at;
        uint32_t *slot;
        if (((i - lo) & 0x3FFU) == 0U && msi_stop(w)) goto done;
        if (row->cabinet != (uint32_t)(session->cabinet_count - 1U)) continue;
        slot = msi_map_slot(&index, row->key_folded, false, 0U);
        for (at = slot ? *slot : MSI_NONE; at != MSI_NONE; at = next[at])
            if (!used[at] && !xx_rt_strcmp(stored_names[at], row->key)) {
                match = at;
                ++matches;
            }
        if (matches != 1U) matches = 0U;
        for (pass = matches ? 2U : 0U; pass < 2U; ++pass) {
            if (pass && !xx_rt_strcmp(row->key_folded, row->base_folded)) break;
            slot = msi_map_slot(&index, pass ? row->base_folded : row->key_folded, false, 0U);
            for (at = slot ? *slot : MSI_NONE; at != MSI_NONE; at = next[at])
                if (!used[at]) {
                    match = at;
                    ++matches;
                }
        }
        if (matches != 1U || sizes[match] != (uint64_t)row->size || (previous != MSI_NONE && match <= previous)) goto done;
        used[match] = 1U;
        previous = match;
        row->record = match;
        row->method = (uint16_t)info[match * 4U];
        row->date = (uint16_t)info[match * 4U + 1U];
        row->time = (uint16_t)info[match * 4U + 2U];
        row->record_attributes = (uint16_t)info[match * 4U + 3U];
    }
    result = true;
done:
    msi_map_free(&index);
    xx_mem_free((void *)names);
    xx_mem_free((void *)stored_names);
    xx_mem_free(sizes);
    xx_mem_free(next);
    xx_mem_free(info);
    xx_mem_free(used);
    return result;
}

/* Every file to its media, every media's files to its cabinet or to source
 * files beside the package. */
static bool msi_bind_media(msi_work *w)
{
    msi_map declared;
    uint32_t m, lo = 0U, cabinets = 0U;
    bool result = false;
    for (m = 0U; m < w->media_count; ++m)
        if (*w->media[m].cabinet) ++cabinets;
    if (cabinets > MSI_MAX_CABINETS || !msi_map_init(&declared, cabinets)) return false;
    w->session->cabinets = (msi_cabinet *)xx_mem_calloc(cabinets ? cabinets : 1U, sizeof(*w->session->cabinets));
    if (!w->session->cabinets) goto done;
    /* A cabinet is named once: embedded names exactly, file names without case. */
    for (m = 0U; m < w->media_count; ++m) {
        const char *name = w->media[m].cabinet, *key;
        bool embedded = name[0] == '#';
        if (!*name) continue;
        if (!msi_safe_base(name + (embedded ? 1 : 0), xx_rt_strlen(name) - (embedded ? 1U : 0U), NULL)) goto done;
        key = embedded ? name : msi_fold(&w->scratch, name);
        if (!key || msi_map_slot(&declared, key, false, 0U) || !msi_map_slot(&declared, key, true, m)) goto done;
    }
    for (m = 0U; m < w->media_count; ++m) {
        const msi_media *media = &w->media[m];
        uint32_t hi = lo, i, compressed = 0U;
        if (msi_stop(w)) goto done;
        /* Rows are in Sequence order: this media's are those up to its
         * LastSequence that no earlier media covered. */
        while (hi < w->row_count && w->rows[hi].sequence <= media->last_sequence) ++hi;
        for (i = lo; i < hi; ++i) {
            msi_row *row = &w->rows[i];
            bool opted_out = (row->attributes & 0x2000U) != 0U;
            if (((i - lo) & 0x3FFU) == 0x3FFU && msi_stop(w)) goto done;
            if ((row->attributes & 0x4000U) != 0U || (!opted_out && *media->cabinet)) {
                /* A cabinet record answers to one Sequence only. */
                if (!*media->cabinet || (i > lo && w->rows[i - 1U].sequence == row->sequence) || (i + 1U < hi && w->rows[i + 1U].sequence == row->sequence)) goto done;
                row->cabinet = (uint32_t)w->session->cabinet_count;
                ++compressed;
            } else if (!msi_bind_source_file(w, row, *media->cabinet && opted_out)) {
                goto done;
            }
        }
        if (compressed && !msi_bind_cabinet(w, media, lo, hi)) goto done;
        lo = hi;
    }
    /* A Sequence above every LastSequence belongs to no media. */
    result = lo == w->row_count;
done:
    msi_map_free(&declared);
    return result;
}

static void msi_work_free(msi_work *w)
{
    unsigned k;
    uint32_t i;
    for (k = 0U; k < MSI_S_COUNT; ++k) {
        xx_mem_free(w->tables[k].bytes);
        xx_mem_free(w->tables[k].columns);
    }
    for (i = 0U; w->rows && i < w->row_count; ++i) xx_mem_free(w->rows[i].external);
    xx_mem_free(w->rows);
    xx_mem_free(w->media);
    xx_mem_free((void *)w->component_directory);
    xx_mem_free(w->directory);
    msi_index_free(&w->components);
    msi_index_free(&w->directories);
    msi_map_free(&w->embedded);
    xx_mem_free(w->data);
    xx_mem_free(w->offsets);
    msi_arena_free(&w->scratch);
    xx_mem_free(w);
}

/* Reads the database and binds every File row. NULL when the compound file
 * is not a package whose files can all be reached. */
static msi_session *msi_bind(Abstractformat *f, xx_pd_struct *pd)
{
    /* {000C1084-0000-0000-C000-000000000046}, a database, in on-disk order;
     * 82 and 86 in the first byte are a transform and a patch. */
    static const uint8_t clsid_tail[15] = {0x10U, 0x0CU, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0xC0U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x46U};
    msi_work *w;
    msi_session *session;
    const uint8_t *clsid;
    uint32_t i;
    bool bound = false;
    if (!f || !f->device) return NULL;
    w = (msi_work *)xx_mem_calloc(1U, sizeof(*w));
    session = (msi_session *)xx_mem_calloc(1U, sizeof(*session));
    if (!w || !session) {
        xx_mem_free(w);
        xx_mem_free(session);
        return NULL;
    }
    w->format = f;
    w->pd = pd;
    w->session = session;
    session->view_runs_left = MSI_MAX_VIEW_RUNS;
    session->streams = xx_cfbf_streams_open(f->device, f->base_address, pd);
    if (!session->streams) goto done;
    session->archive_size = xx_cfbf_streams_archive_size(session->streams);
    /* Transforms and patches carry table fragments, not a package. Any
     * other compound file is a database when it has the tables. */
    clsid = xx_cfbf_streams_root_clsid(session->streams);
    if (clsid && !xx_rt_memcmp(clsid + 1, clsid_tail, sizeof(clsid_tail)) && (clsid[0] == 0x82U || clsid[0] == 0x86U)) goto done;
    if (!msi_find_streams(w) || !w->found[MSI_S_POOL] || !w->found[MSI_S_DATA] || !w->found[MSI_S_COLUMNS] || !w->found[MSI_S_FILE] || !w->found[MSI_S_MEDIA]) goto done;
    if (!msi_parse_pool(w)) goto done;
    if (!msi_parse_columns(w)) goto done;
    if (!msi_prepare_table(w, MSI_S_FILE, MSI_MAX_ROWS)) goto done;
    if (!msi_prepare_table(w, MSI_S_MEDIA, MSI_MAX_MEDIA)) goto done;
    if (!msi_parse_files(w)) goto done;
    if (!msi_parse_media(w) || msi_stop(w)) goto done;
    w->layout = msi_parse_layout(w);
    if (msi_stop(w) || !msi_assign_names(w)) goto done;
    if (!msi_bind_media(w) || msi_stop(w)) goto done;
    session->files = (msi_file *)xx_mem_calloc(w->row_count, sizeof(*session->files));
    if (!session->files) goto done;
    session->file_count = w->row_count;
    for (i = 0U; i < w->row_count; ++i) {
        msi_file *file = &session->files[i];
        msi_row *row = &w->rows[i];
        file->session = session;
        file->name = msi_copy(&session->names, row->name, xx_rt_strlen(row->name));
        if (!file->name) goto done;
        file->external = row->external;
        row->external = NULL;
        file->size = row->size;
        file->cabinet = row->cabinet;
        file->record = row->record;
        file->method = row->method;
        file->date = row->date;
        file->time = row->time;
        file->attributes = row->record_attributes;
        if (!file->external && (file->cabinet == MSI_NONE || file->record == MSI_NONE)) goto done;
    }
    /* The cab readers' iterations stay for the members; none has decoded
     * anything yet. */
    bound = true;
done:
    msi_work_free(w);
    if (!bound) {
        msi_session_free(session);
        session = NULL;
    }
    return session;
}

/* ---- members --------------------------------------------------------- */

static bool msi_pass_limit(Abstractformat *f, xx_archive_record_state *records, uint32_t id)
{
    const xx_var *value = xx_format_resolve_extra_parameter(f, NULL, id);
    xx_meta copy;
    if (!value) return true;
    xx_meta_init(&copy, id);
    if (!xx_var_copy(&copy.var, value) || !xx_list_append(&records->options, &copy)) {
        xx_meta_cleanup(&copy);
        return false;
    }
    return true;
}

static bool msi_read_source_file(const msi_file *file, xx_io_device *out, xx_pd_struct *pd)
{
    xx_io_device *in = xx_io_file_open_regular_ro(file->external);
    size_t capacity = xx_get_file_buffer_size();
    uint8_t *buffer = (uint8_t *)xx_mem_alloc(capacity ? capacity : 1U);
    int64_t left = file->size;
    bool result = in && buffer && xx_io_total_size(in) == file->size;
    while (result && left > 0) {
        size_t n = (uint64_t)left > capacity ? capacity : (size_t)left, written = 0U;
        ssize_t got = (pd && xx_pd_is_stopped(pd)) ? -1 : xx_io_read(in, buffer, n);
        if (got <= 0 || (size_t)got > n) result = false;
        while (result && out && written < (size_t)got) {
            ssize_t put = xx_io_write(out, buffer + written, (size_t)got - written);
            if (put <= 0 || (size_t)put > (size_t)got - written) result = false;
            else written += (size_t)put;
        }
        if (result) left -= got;
    }
    if (in) xx_io_close(in);
    xx_mem_free(buffer);
    return result;
}

/* A member's bytes: its cabinet record through the cab reader (whose folder
 * cache makes the next records of the folder cheap), or its source file. */
static bool msi_read_member(Abstractformat *f, pm_member *m, xx_io_device *out, xx_pd_struct *pd)
{
    msi_file *file = (msi_file *)m->context;
    msi_cabinet *cabinet;
    if (!f || !file || (pd && xx_pd_is_stopped(pd))) return false;
    if (file->external) return msi_read_source_file(file, out, pd);
    if (file->cabinet >= file->session->cabinet_count) return false;
    cabinet = &file->session->cabinets[file->cabinet];
    if (!cabinet->records) {
        cabinet->records = xx_cab_create_archive_records_reading(&cabinet->reader->format, NULL, pd);
        if (!cabinet->records) return false;
    }
    /* The caller's size and memory limits bound the cab reader's folder. */
    xx_list_clear(&cabinet->records->options);
    if (!msi_pass_limit(f, cabinet->records, XX_META_ID_OPT_MAX_MEMBER_SIZE) || !msi_pass_limit(f, cabinet->records, XX_META_ID_OPT_MEMORY_LIMIT)) return false;
    cabinet->used = true;
    return xx_cab_unpack_record_to_device(&cabinet->reader->format, cabinet->records, file->record, out, pd);
}

/* End of one record iteration: the decoded folders go with the cab
 * iterations that hold them; the next member read opens them again. */
static void msi_release(void *context)
{
    msi_file *file = (msi_file *)context;
    size_t i;
    if (!file || !file->session) return;
    for (i = 0U; i < file->session->cabinet_count; ++i) {
        msi_cabinet *cabinet = &file->session->cabinets[i];
        if (!cabinet->used || !cabinet->records) continue;
        xx_cab_free_archive_records_reading(&cabinet->reader->format, cabinet->records);
        cabinet->records = NULL;
        cabinet->used = false;
    }
}

static bool pm_parse(Abstractformat *f, pm_stream *s, xx_pd_struct *pd)
{
    xx_msi_package *package = (xx_msi_package *)f;
    msi_session *session = (msi_session *)package->session;
    size_t i;
    if (!session) {
        session = msi_bind(f, pd);
        if (!session) return false;
        package->session = session;
    }
    for (i = 0U; i < session->file_count; ++i) {
        msi_file *file = &session->files[i];
        pm_member *m;
        if ((i & 0x3FFU) == 0U && pd && xx_pd_is_stopped(pd)) return false;
        if (!pm_add(f, s, "file", 0, 0)) return false;
        m = &s->items[s->count - 1U];
        m->display_name = xx_str_dup(file->name);
        if (!m->display_name) return false;
        m->size = m->packed_size = file->size;
        m->compression_method = file->method;
        m->read_all = msi_read_member;
        m->context = file;
        if (!i) m->free_context = msi_release;
    }
    s->size = session->archive_size;
    return s->count != 0U;
}

/* A member from a cabinet shows the cabinet record's DOS time stamp and
 * attributes, as the cab reader lists them. */
static bool msi_record_extra(Abstractformat *f, xx_archive_record_state *st)
{
    const msi_session *session = (const msi_session *)((xx_msi_package *)f)->session;
    const pm_stream *s = (const pm_stream *)st->internal_state;
    const msi_file *file;
    if (!session || !s || s->index >= session->file_count) return false;
    file = &session->files[s->index];
    if (file->external) return true;
    return xx_archive_record_set_meta_u64(&st->current_record, XX_META_ID_ATTRIBUTES, file->attributes) &&
           xx_archive_record_set_meta_u64(&st->current_record, XX_META_ID_LAST_MOD_DATE, file->date) &&
           xx_archive_record_set_meta_u64(&st->current_record, XX_META_ID_LAST_MOD_TIME, file->time);
}
static xx_archive_record_state *msi_create_records(Abstractformat *f, const xx_list_s *options, xx_pd_struct *pd)
{
    xx_archive_record_state *st = pm_create_records(f, options, pd);
    if (st && st->has_record && !msi_record_extra(f, st)) {
        xx_archive_record_state_free(st);
        st = NULL;
    }
    return st;
}
static bool msi_next(Abstractformat *f, xx_archive_record_state *st, xx_pd_struct *pd)
{
    if (!pm_next(f, st, pd)) return false;
    st->has_record = msi_record_extra(f, st);
    return st->has_record;
}

void xx_msi_package_init(xx_msi_package *r, xx_io_device *d, int64_t b)
{
    if (!r) return;
    xx_mem_zero(r, sizeof(*r));
    pm_init(&r->format, d, b, XX_FILE_TYPE_MSI_PACKAGE, "msi");
    xx_format_set_mime_type(&r->format, "application/x-msi");
    r->format.check_is_valid = xx_msi_package_check_is_valid;
    r->format.handle_base_info = xx_msi_package_handle_base_info;
    r->format.create_archive_records_reading = msi_create_records;
    r->format.archive_record_move_to_next = msi_next;
}
xx_msi_package *xx_msi_package_create(xx_io_device *d, int64_t b)
XX_ARCHIVE_CREATE_BODY(xx_msi_package, r, xx_msi_package_init, d, b)
void xx_msi_package_destroy(xx_msi_package *r)
{
    if (!r) return;
    msi_session_free((msi_session *)r->session);
    r->session = NULL;
    xx_format_cleanup_extra_parameters(&r->format);
}
void xx_msi_package_free(xx_msi_package *r)
{
    if (r) {
        xx_msi_package_destroy(r);
        xx_mem_free(r);
    }
}
bool xx_msi_package_check_is_valid(Abstractformat *f, xx_pd_struct *pd)
{
    return pm_valid(f, pd);
}
bool xx_msi_package_handle_base_info(Abstractformat *f, xx_pd_struct *pd)
{
    return pm_handle(f, pd);
}
