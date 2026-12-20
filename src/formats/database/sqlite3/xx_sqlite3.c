/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * Reference: https://www.sqlite.org/fileformat.html
 *
 * SQLite 3 database: one UTF-16LE text member per table, exported as Qt
 * XArchive does (archives/xsqlitearchive.cpp). The rules below follow that
 * reader step for step: change both sides together.
 *
 * Header: "SQLite format 3\0"; page size 512..65536, a power of two (1 means
 * 65536); write/read versions 1..2; usable size (page size - reserved) at
 * least 480; payload fractions 64/32/32; schema format 1..4; text encoding
 * 1..3 (UTF-8, UTF-16LE, UTF-16BE). The page count is the in-header size
 * when it is non-zero and valid for the change counter, else the file in
 * whole pages (databases written before 3.7.0). Bytes after the last page
 * are an overlay (Qt wants the file to be whole pages).
 *
 * Members: every "table" row of sqlite_schema (each schema record has five
 * fields; the name is text of 1..65536 UTF-16 units; rootpage is an integer
 * inside the page count; at most 4096 tables), in schema rowid order. The
 * member name is the table name made into a file name: one leading and one
 * trailing slash and one trailing CR removed, trailing spaces and dots
 * removed, cut to 255 UTF-16 units and trailing spaces and dots removed again,
 * "_" when empty, control characters, DEL (which the xfu console refuses; Qt
 * keeps it) and "*\/:<>?\| replaced by "_", "_" put before a DOS device stem
 * (AUX, CON, NUL, PRN, CLOCK$, COM1-9, LPT1-9) with 255 units kept in all. Qt
 * does not trim after the cut and allows a 256th unit: only names of 255 units
 * or more can differ from it. A schema that does not walk cleanly, or two names that case-fold
 * alike, and Qt does not open the file: it is then listed as its raw pages
 * ("page-N.bin", at most 65536) when it also passes the stricter framing
 * (freelist and vacuum fields inside the page count, reserved bytes 72..91
 * zero, a table b-tree header on page 1).
 *
 * Member text: the table b-tree is walked in rowid order. Only table pages
 * (types 13 and 5) are accepted, so a WITHOUT ROWID table (an index b-tree)
 * and a virtual table (rootpage 0) fail their member. For each row, every
 * non-empty TEXT value is written as UTF-16LE followed by CR LF, and a row
 * that wrote text is followed by CR LF, fifty '-', CR LF, CR LF. Integers,
 * reals, blobs and NULLs are not written. Every text value of a record must
 * decode: UTF-8 must be well formed with no NUL byte (no overlong form, no
 * surrogate, nothing past U+10FFFF), UTF-16 must have an even length; UTF-16
 * code units are kept as stored. A record must have at most 1024 fields
 * (serial types 10 and 11 are refused) that fill its payload exactly.
 *
 * Walk checks: every page is read at most once per walk (tree and overflow
 * pages together), depth below 64, cell count and pointers inside the page,
 * cells inside the content area and not overlapping, rowids strictly rising,
 * record payload at most 16 MiB, overflow chains that end exactly. Limits
 * shared, in Qt's order, by the schema walk and every table walk after it:
 * 1,000,000 page reads, 1,000,000 rows, 256 MiB of record payload. A table
 * that fails any check is listed with size 0 and fails to extract. The text
 * is capped at 128 MiB per table and in total: past that the archive does
 * not open.
 *
 * The text is generated on demand and never held: opening the records
 * measures every table in order (which also fixes each table's starting
 * limits), extracting walks the table again and streams the text. A stop or a
 * failed allocation is never taken for a defect of the file: opening fails,
 * without a damaged member and without the raw page listing.
 */
#include "../../xx_archive_reader_templates.h"
#include "xxfclib/formats/database/sqlite3/xx_sqlite3.h"
#include "../../xx_payload_members.h"
#include "xxfclib/data/xx_data.h"

#define SQ_HEADER_SIZE 100U
#define SQ_MAX_EXPORT (128LL * 1024 * 1024)
#define SQ_MAX_PAYLOAD (16ULL * 1024 * 1024)
#define SQ_MAX_PARSE_BYTES (256LL * 1024 * 1024)
#define SQ_MAX_TABLES 4096U
#define SQ_MAX_COLUMNS 1024U
#define SQ_MAX_ROWS 1000000LL
#define SQ_MAX_PAGE_READS 1000000LL
#define SQ_MAX_DEPTH 64U
#define SQ_MAX_PAGES (1U << 24)
#define SQ_MAX_NAME_UNITS 65536U
#define SQ_NAME_KEEP 255U
#define SQ_WRITE_BUFFER 65536U
#define SQ_SEPARATOR_UNITS 56U

typedef struct sq_geometry {
    uint32_t page_size, usable, pages, encoding;
} sq_geometry;

/* Limits consumed so far; the schema walk and the table walks share them. */
typedef struct sq_counters {
    int64_t page_reads, rows, parsed;
} sq_counters;

/* Member context: the table and what measuring it produced. */
typedef struct sq_table {
    sq_geometry geometry;
    uint32_t root;
    bool measured, ok;
    sq_counters start; /* limits consumed before this table */
    int64_t total;     /* text bytes of the tables before it */
    char *folded;      /* case-folded member name, for the collision check */
} sq_table;

typedef struct sq_field {
    uint64_t serial, integer;
    uint32_t offset, length, units;
} sq_field;

typedef struct sq_frame {
    uint32_t number, start, cells, pointers, content, index;
    uint8_t type;
    bool overlap, right;
} sq_frame;

typedef struct sq_walk sq_walk;
typedef bool (*sq_row_fn)(sq_walk *);
static bool sq_read_all(Abstractformat *f, pm_member *m, xx_io_device *output, xx_pd_struct *pd);

struct sq_walk {
    Abstractformat *f;
    xx_pd_struct *pd;
    sq_geometry g;
    sq_counters c;
    /* Why a walk ended early when the file is not to blame. Both stay set. */
    bool stopped, oom;
    /* One bit per page; cleared between walks through the touched list. */
    uint8_t *visited;
    size_t visited_bytes;
    uint32_t *touched;
    size_t touched_count, touched_capacity;
    bool clear_all;
    uint8_t *page[SQ_MAX_DEPTH];
    sq_frame frames[SQ_MAX_DEPTH];
    uint8_t *overflow;
    uint8_t *cover; /* one bit per byte of a page: cell extents */
    uint8_t *payload;
    size_t payload_capacity;
    sq_field *fields;
    size_t field_count;
    bool have_row;
    uint64_t last_key;
    /* Schema walk. */
    pm_stream *stream;
    uint16_t *units;
    /* Text export. */
    xx_io_device *output;
    uint8_t *buffer;
    size_t buffered;
    int64_t entry, total;
    bool limit_hit;
    uint8_t separator[SQ_SEPARATOR_UNITS * 2U];
};

static uint32_t sq_be16(const uint8_t *p)
{
    return ((uint32_t)p[0] << 8) | p[1];
}

static uint32_t sq_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

/* Remembers a stop: an observer may ask for it in a single poll only. */
static bool sq_stopped(sq_walk *w)
{
    if (!w->stopped && w->pd && xx_pd_is_stopped(w->pd)) w->stopped = true;
    return w->stopped;
}

/* For "return sq_no_memory(w)". */
static bool sq_no_memory(sq_walk *w)
{
    w->oom = true;
    return false;
}

/* SQLite varint: big-endian groups of seven bits, the ninth byte gives eight; bounded by end. */
static bool sq_varint(const uint8_t *p, uint32_t *at, uint32_t end, uint64_t *value)
{
    uint32_t i;
    *value = 0;
    for (i = 0; i < 9U; ++i) {
        uint8_t byte;
        if (*at >= end) return false;
        byte = p[(*at)++];
        if (i == 8U) {
            *value = (*value << 8) | byte;
            return true;
        }
        *value = (*value << 7) | (byte & 0x7fU);
        if (!(byte & 0x80U)) return true;
    }
    return false;
}

/* Well-formed UTF-8 as Qt's fromUtf8/toUtf8 round trip accepts it: a NUL byte
 * ends the Qt string early, so it fails like any malformed sequence.
 * Noncharacters are accepted. *units receives the UTF-16 length. */
static bool sq_utf8_units(const uint8_t *p, uint32_t n, uint32_t *units)
{
    uint32_t i = 0, u = 0;
    while (i < n) {
        uint32_t c = p[i], need, k, low = 0x80U, high = 0xbfU;
        if (c >= 0x01U && c < 0x80U) {
            ++i;
            ++u;
            continue;
        }
        if (c >= 0xc2U && c <= 0xdfU) need = 1;
        else if (c >= 0xe0U && c <= 0xefU) {
            need = 2;
            if (c == 0xe0U) low = 0xa0U;
            else if (c == 0xedU) high = 0x9fU;
        } else if (c >= 0xf0U && c <= 0xf4U) {
            need = 3;
            if (c == 0xf0U) low = 0x90U;
            else if (c == 0xf4U) high = 0x8fU;
        } else
            return false;
        if (n - i - 1U < need || p[i + 1U] < low || p[i + 1U] > high) return false;
        for (k = 2; k <= need; ++k)
            if ((p[i + k] & 0xc0U) != 0x80U) return false;
        u += need == 3U ? 2U : 1U;
        i += need + 1U;
    }
    *units = u;
    return true;
}

/* Decode one scalar of already validated UTF-8. */
static uint32_t sq_utf8_next(const uint8_t *p, uint32_t *at)
{
    uint32_t c = p[*at];
    if (c < 0x80U) {
        *at += 1U;
        return c;
    }
    if (c < 0xe0U) {
        c = ((c & 0x1fU) << 6) | (p[*at + 1U] & 0x3fU);
        *at += 2U;
        return c;
    }
    if (c < 0xf0U) {
        c = ((c & 0x0fU) << 12) | ((uint32_t)(p[*at + 1U] & 0x3fU) << 6) | (p[*at + 2U] & 0x3fU);
        *at += 3U;
        return c;
    }
    c = ((c & 0x07U) << 18) | ((uint32_t)(p[*at + 1U] & 0x3fU) << 12) | ((uint32_t)(p[*at + 2U] & 0x3fU) << 6) | (p[*at + 3U] & 0x3fU);
    *at += 4U;
    return c;
}

/* ------------------------------------------------------------------ */
/* Pages and the walk state                                            */

/* Qt's header rules. Qt also wants the file to be whole pages; here the
 * bytes after the in-header size are an overlay. */
static bool sq_header(Abstractformat *f, sq_geometry *g)
{
    uint8_t h[SQ_HEADER_SIZE];
    uint32_t page, pages, declared;
    int64_t available = pm_available(f);
    if (available < 512 || !pm_read(f, 0, h, sizeof(h)) || xx_rt_memcmp(h, "SQLite format 3\0", 16)) return false;
    page = xx_data_get_u16(h + 16, 2, 0, true);
    if (page == 1) page = 65536;
    if (page < 512 || page > 65536 || (page & (page - 1)) || (h[18] != 1 && h[18] != 2) || (h[19] != 1 && h[19] != 2)) return false;
    g->page_size = page;
    g->usable = page - h[20];
    if (g->usable < 480 || h[21] != 64 || h[22] != 32 || h[23] != 32) return false;
    declared = xx_data_get_u32(h + 28, 4, 0, true);
    if (declared && xx_data_get_u32(h + 24, 4, 0, true) == xx_data_get_u32(h + 92, 4, 0, true)) {
        pages = declared;
    } else {
        /* No valid in-header size (written before 3.7.0): the whole file. */
        if (available % page) return false;
        pages = (uint32_t)(available / page > (int64_t)SQ_MAX_PAGES ? 0 : available / page);
    }
    g->encoding = xx_data_get_u32(h + 56, 4, 0, true);
    if (!pages || pages > SQ_MAX_PAGES || (int64_t)page * pages > available || g->encoding < 1 || g->encoding > 3 || xx_data_get_u32(h + 44, 4, 0, true) < 1 ||
        xx_data_get_u32(h + 44, 4, 0, true) > 4)
        return false;
    g->pages = pages;
    return true;
}

/* The stricter framing the raw page listing keeps: freelist and vacuum
 * fields inside the page count, reserved bytes 72..91 zero, a table b-tree
 * header on page 1, at most 65536 pages. */
static bool sq_header_strict(Abstractformat *f, const sq_geometry *g)
{
    uint8_t h[SQ_HEADER_SIZE], b[8];
    uint32_t pages = g->pages, i;
    if (pages > 65536U || !pm_read(f, 0, h, sizeof(h))) return false;
    if (xx_data_get_u32(h + 32, 4, 0, true) > pages || xx_data_get_u32(h + 36, 4, 0, true) >= pages || xx_data_get_u32(h + 52, 4, 0, true) > pages ||
        xx_data_get_u32(h + 64, 4, 0, true) > 1)
        return false;
    if ((!xx_data_get_u32(h + 32, 4, 0, true)) != (!xx_data_get_u32(h + 36, 4, 0, true)) || xx_data_get_u32(h + 32, 4, 0, true) == 1 ||
        (!xx_data_get_u32(h + 52, 4, 0, true) && xx_data_get_u32(h + 64, 4, 0, true)))
        return false;
    for (i = 72; i < 92; ++i)
        if (h[i]) return false;
    if (!pm_read(f, SQ_HEADER_SIZE, b, sizeof(b)) || (b[0] != 5 && b[0] != 13)) return false;
    {
        uint32_t header = b[0] == 5 ? 12U : 8U, cells = xx_data_get_u16(b + 3, 2, 0, true), start = xx_data_get_u16(b + 5, 2, 0, true),
                 freeblock = xx_data_get_u16(b + 1, 2, 0, true);
        if (!start && g->page_size == 65536) start = 65536;
        if (100U + header + 2U * cells > start || start > g->usable || b[7] > 60 ||
            (freeblock && (freeblock < 100U + header + 2U * cells || freeblock > g->usable - 4)))
            return false;
    }
    return true;
}

static void sq_walk_free(sq_walk *w)
{
    uint32_t i;
    for (i = 0; i < SQ_MAX_DEPTH; ++i) xx_mem_free(w->page[i]);
    xx_mem_free(w->visited);
    xx_mem_free(w->touched);
    xx_mem_free(w->overflow);
    xx_mem_free(w->cover);
    xx_mem_free(w->payload);
    xx_mem_free(w->fields);
    xx_mem_free(w->units);
    xx_mem_free(w->buffer);
    xx_mem_zero(w, sizeof(*w));
}

static bool sq_walk_init(sq_walk *w, Abstractformat *f, const sq_geometry *g, xx_pd_struct *pd)
{
    uint32_t i;
    xx_mem_zero(w, sizeof(*w));
    w->f = f;
    w->pd = pd;
    w->g = *g;
    w->visited_bytes = ((size_t)g->pages >> 3) + 1U;
    w->visited = (uint8_t *)xx_mem_alloc(w->visited_bytes);
    w->overflow = (uint8_t *)xx_mem_alloc(g->page_size);
    w->cover = (uint8_t *)xx_mem_alloc(((size_t)g->usable >> 3) + 1U);
    w->fields = (sq_field *)xx_mem_alloc(SQ_MAX_COLUMNS * sizeof(*w->fields));
    if (!w->visited || !w->overflow || !w->cover || !w->fields) {
        sq_walk_free(w);
        return false;
    }
    xx_mem_zero(w->visited, w->visited_bytes);
    /* CR LF, fifty '-', CR LF, CR LF in UTF-16LE. */
    for (i = 0; i < SQ_SEPARATOR_UNITS; ++i) {
        w->separator[i * 2U] = (uint8_t)(i == 0 || i == 52 || i == 54 ? '\r' : i == 1 || i == 53 || i == 55 ? '\n' : '-');
        w->separator[i * 2U + 1U] = 0;
    }
    return true;
}

/* Start a walk: no page seen, no rowid yet. The limits carry on. */
static void sq_walk_reset(sq_walk *w)
{
    size_t i;
    if (w->clear_all) xx_mem_zero(w->visited, w->visited_bytes);
    else
        for (i = 0; i < w->touched_count; ++i) w->visited[w->touched[i] >> 3] = 0;
    w->touched_count = 0;
    w->clear_all = false;
    w->have_row = false;
    w->last_key = 0;
}

static bool sq_page(sq_walk *w, uint32_t number, uint8_t *buffer)
{
    if (sq_stopped(w) || !number || number > w->g.pages || (w->visited[number >> 3] & (1U << (number & 7U)))) return false;
    if (++w->c.page_reads > SQ_MAX_PAGE_READS) return false;
    w->visited[number >> 3] |= (uint8_t)(1U << (number & 7U));
    if (!w->clear_all) {
        if (w->touched_count == w->touched_capacity) {
            size_t capacity = w->touched_capacity ? w->touched_capacity * 2U : 64U;
            void *next = NULL;
            /* Past a quarter of the bitmap, clearing all of it is cheaper. */
            if (capacity <= w->visited_bytes / 4U + 64U) next = xx_mem_realloc(w->touched, capacity * sizeof(*w->touched));
            if (next) {
                w->touched = (uint32_t *)next;
                w->touched_capacity = capacity;
            } else
                w->clear_all = true;
        }
        if (!w->clear_all) w->touched[w->touched_count++] = number;
    }
    return pm_read(w->f, (int64_t)(number - 1U) * w->g.page_size, buffer, w->g.page_size);
}

/* Bytes of a leaf payload stored on the b-tree page itself. */
static int64_t sq_local(const sq_walk *w, uint64_t payload_size)
{
    int64_t usable = (int64_t)w->g.usable, local = (int64_t)payload_size;
    if (local > usable - 35) {
        int64_t minimum = ((usable - 12) * 32 / 255) - 23;
        local = minimum + (((int64_t)payload_size - minimum) % (usable - 4));
        if (local > usable - 35) local = minimum;
    }
    return local;
}

/* End of one cell. False when the cell is malformed: the walk then fails at
 * that cell (or earlier), so the overlap result does not matter. */
static bool sq_cell_end(const sq_walk *w, const sq_frame *fr, const uint8_t *p, uint32_t cursor, uint32_t *end)
{
    uint32_t usable = w->g.usable;
    uint64_t value, payload_size;
    if (cursor < fr->content || cursor >= usable) return false;
    if (fr->type == 5) {
        if (usable - cursor < 4U) return false;
        cursor += 4U;
        if (!sq_varint(p, &cursor, usable, &value)) return false;
    } else {
        int64_t local;
        bool overflow;
        if (!sq_varint(p, &cursor, usable, &payload_size) || !sq_varint(p, &cursor, usable, &value) || payload_size > SQ_MAX_PAYLOAD) return false;
        local = sq_local(w, payload_size);
        overflow = local < (int64_t)payload_size;
        if (local > (int64_t)usable - cursor - (overflow ? 4 : 0)) return false;
        cursor += (uint32_t)local + (overflow ? 4U : 0U);
    }
    *end = cursor;
    return true;
}

/* Qt sorts the cell extents of a page and fails when two overlap, after the
 * page's cells were processed. The same answer, computed up front. */
static bool sq_overlap(sq_walk *w, const sq_frame *fr, const uint8_t *p)
{
    uint32_t i, at, end;
    xx_mem_zero(w->cover, ((size_t)w->g.usable >> 3) + 1U);
    for (i = 0; i < fr->cells; ++i) {
        if (!sq_cell_end(w, fr, p, sq_be16(p + fr->pointers + i * 2U), &end)) return false;
        for (at = sq_be16(p + fr->pointers + i * 2U); at < end; ++at) {
            if (w->cover[at >> 3] & (1U << (at & 7U))) return true;
            w->cover[at >> 3] |= (uint8_t)(1U << (at & 7U));
        }
    }
    return false;
}

static bool sq_enter(sq_walk *w, uint32_t number, uint32_t depth)
{
    sq_frame *fr;
    uint8_t *p;
    uint32_t content;
    if (depth >= SQ_MAX_DEPTH) return false;
    if (!w->page[depth] && !(w->page[depth] = (uint8_t *)xx_mem_alloc(w->g.page_size))) return sq_no_memory(w);
    p = w->page[depth];
    if (!sq_page(w, number, p)) return false;
    fr = &w->frames[depth];
    fr->number = number;
    fr->start = number == 1 ? SQ_HEADER_SIZE : 0U;
    fr->type = p[fr->start];
    if (fr->type != 5 && fr->type != 13) return false;
    fr->cells = sq_be16(p + fr->start + 3);
    fr->pointers = fr->start + (fr->type == 5 ? 12U : 8U);
    if (fr->cells > (w->g.usable - fr->pointers) / 2U) return false;
    content = sq_be16(p + fr->start + 5);
    if (!content) content = 65536;
    if (content < fr->pointers + fr->cells * 2U || content > w->g.usable) return false;
    fr->content = content;
    fr->index = 0;
    fr->right = false;
    fr->overlap = sq_overlap(w, fr, p);
    return true;
}

/* ------------------------------------------------------------------ */
/* Records                                                             */

static bool sq_text_valid(const sq_walk *w, sq_field *field, const uint8_t *p)
{
    if (w->g.encoding == 1) return sq_utf8_units(p, field->length, &field->units);
    if (field->length & 1U) return false;
    field->units = field->length / 2U;
    return true;
}

static bool sq_record(sq_walk *w, const uint8_t *p, uint32_t n)
{
    static const uint8_t fixed[10] = {0, 1, 2, 3, 4, 6, 8, 8, 0, 0};
    uint32_t cursor = 0, header_end;
    uint64_t header_size, serial;
    size_t i;
    w->field_count = 0;
    if (!sq_varint(p, &cursor, n, &header_size) || header_size < cursor || header_size > n) return false;
    header_end = (uint32_t)header_size;
    while (cursor < header_end) {
        if (w->field_count >= SQ_MAX_COLUMNS || !sq_varint(p, &cursor, header_end, &serial) || serial == 10 || serial == 11) return false;
        w->fields[w->field_count++].serial = serial;
    }
    for (i = 0; i < w->field_count; ++i) {
        sq_field *field = &w->fields[i];
        uint64_t length = field->serial < 10 ? fixed[field->serial] : (field->serial - 12) / 2;
        if (length > (uint64_t)(n - cursor)) return false;
        field->offset = cursor;
        field->length = (uint32_t)length;
        field->integer = 0;
        field->units = 0;
        if (field->serial >= 13 && (field->serial & 1U)) {
            if (!sq_text_valid(w, field, p + cursor)) return false;
        } else if (field->serial == 9)
            field->integer = 1;
        else if (field->serial >= 1 && field->serial <= 6) {
            uint32_t k;
            for (k = 0; k < field->length; ++k) field->integer = (field->integer << 8) | p[cursor + k];
            if (field->length < 8U && (p[cursor] & 0x80U)) field->integer |= ~(uint64_t)0 << (field->length * 8U);
        }
        cursor += field->length;
    }
    return cursor == n;
}

static bool sq_is_text(const sq_field *field)
{
    return field->serial >= 13 && (field->serial & 1U);
}

/* UTF-16 code unit i of a text field (UTF-16 encodings only). */
static uint16_t sq_unit16(const sq_walk *w, const uint8_t *p, uint32_t i)
{
    return w->g.encoding == 2 ? (uint16_t)(p[i * 2U] | (p[i * 2U + 1U] << 8)) : (uint16_t)((p[i * 2U] << 8) | p[i * 2U + 1U]);
}

/* The text field as UTF-16 code units, as Qt holds it. */
static uint32_t sq_field_units(const sq_walk *w, const sq_field *field, uint16_t *out)
{
    const uint8_t *p = w->payload + field->offset;
    uint32_t at = 0, u = 0;
    if (w->g.encoding != 1) {
        for (u = 0; u < field->units; ++u) out[u] = sq_unit16(w, p, u);
        return u;
    }
    while (at < field->length) {
        uint32_t c = sq_utf8_next(p, &at);
        if (c >= 0x10000U) {
            out[u++] = (uint16_t)(0xd800U + ((c - 0x10000U) >> 10));
            out[u++] = (uint16_t)(0xdc00U + ((c - 0x10000U) & 0x3ffU));
        } else
            out[u++] = (uint16_t)c;
    }
    return u;
}

/* ------------------------------------------------------------------ */
/* Text export                                                         */

static bool sq_write(xx_io_device *output, const uint8_t *p, size_t n)
{
    while (n) {
        ssize_t amount = xx_io_write(output, p, n);
        if (amount <= 0 || (size_t)amount > n) return false;
        p += amount;
        n -= (size_t)amount;
    }
    return true;
}

static bool sq_flush(sq_walk *w)
{
    bool ok = !w->output || !w->buffered || sq_write(w->output, w->buffer, w->buffered);
    w->buffered = 0;
    return ok;
}

static bool sq_fits(sq_walk *w, int64_t n)
{
    if (n > SQ_MAX_EXPORT - w->entry || n > SQ_MAX_EXPORT - w->total) {
        w->limit_hit = true;
        return false;
    }
    return true;
}

/* Append bytes that already fit; only counted when nothing is written. */
static bool sq_put(sq_walk *w, const uint8_t *p, size_t n)
{
    w->entry += (int64_t)n;
    w->total += (int64_t)n;
    if (!w->output) return true;
    while (n) {
        size_t part = SQ_WRITE_BUFFER - w->buffered;
        if (part > n) part = n;
        xx_rt_memcpy(w->buffer + w->buffered, p, part);
        w->buffered += part;
        p += part;
        n -= part;
        if (w->buffered == SQ_WRITE_BUFFER && !sq_flush(w)) return false;
    }
    return true;
}

static bool sq_put_text(sq_walk *w, const sq_field *field)
{
    const uint8_t *p = w->payload + field->offset;
    uint8_t chunk[512];
    size_t used = 0;
    uint32_t at = 0;
    if (!sq_fits(w, (int64_t)field->units * 2)) return false;
    if (!w->output) {
        w->entry += (int64_t)field->units * 2;
        w->total += (int64_t)field->units * 2;
        return true;
    }
    if (w->g.encoding == 2) return sq_put(w, p, field->length);
    while (at < field->length) {
        if (w->g.encoding == 3) {
            chunk[used++] = p[at + 1U];
            chunk[used++] = p[at];
            at += 2U;
        } else {
            uint32_t c = sq_utf8_next(p, &at);
            if (c >= 0x10000U) {
                uint32_t high = 0xd800U + ((c - 0x10000U) >> 10), low = 0xdc00U + ((c - 0x10000U) & 0x3ffU);
                chunk[used++] = (uint8_t)high;
                chunk[used++] = (uint8_t)(high >> 8);
                chunk[used++] = (uint8_t)low;
                chunk[used++] = (uint8_t)(low >> 8);
            } else {
                chunk[used++] = (uint8_t)c;
                chunk[used++] = (uint8_t)(c >> 8);
            }
        }
        if (used + 4U > sizeof(chunk)) {
            if (!sq_put(w, chunk, used)) return false;
            used = 0;
        }
    }
    return !used || sq_put(w, chunk, used);
}

static bool sq_export_row(sq_walk *w)
{
    static const uint8_t newline[4] = {'\r', 0, '\n', 0};
    size_t i;
    bool wrote = false;
    for (i = 0; i < w->field_count; ++i) {
        const sq_field *field = &w->fields[i];
        if (!sq_is_text(field) || !field->length) continue;
        if (!sq_put_text(w, field) || !sq_fits(w, sizeof(newline)) || !sq_put(w, newline, sizeof(newline))) return false;
        wrote = true;
    }
    return !wrote || (sq_fits(w, sizeof(w->separator)) && sq_put(w, w->separator, sizeof(w->separator)));
}

/* ------------------------------------------------------------------ */
/* The table b-tree walk                                               */

static bool sq_leaf(sq_walk *w, const uint8_t *p, uint32_t cursor, sq_row_fn row)
{
    uint32_t usable = w->g.usable;
    uint64_t payload_size, key, order;
    int64_t local;
    size_t have;
    bool overflow;
    if (!sq_varint(p, &cursor, usable, &payload_size) || !sq_varint(p, &cursor, usable, &key) || payload_size > SQ_MAX_PAYLOAD) return false;
    /* Signed rowid order without narrowing. */
    order = key ^ ((uint64_t)1 << 63);
    if (w->have_row && order <= w->last_key) return false;
    w->have_row = true;
    w->last_key = order;
    if (++w->c.rows > SQ_MAX_ROWS || (int64_t)payload_size > SQ_MAX_PARSE_BYTES - w->c.parsed) return false;
    w->c.parsed += (int64_t)payload_size;
    local = sq_local(w, payload_size);
    overflow = local < (int64_t)payload_size;
    if (local > (int64_t)usable - cursor - (overflow ? 4 : 0)) return false;
    if (payload_size > w->payload_capacity) {
        void *next = xx_mem_realloc(w->payload, (size_t)payload_size);
        if (!next) return sq_no_memory(w);
        w->payload = (uint8_t *)next;
        w->payload_capacity = (size_t)payload_size;
    }
    if (local) xx_rt_memcpy(w->payload, p + cursor, (size_t)local);
    have = (size_t)local;
    cursor += (uint32_t)local;
    if (overflow) {
        uint32_t next = sq_be32(p + cursor);
        while (have < payload_size) {
            size_t amount = usable - 4U;
            if (!sq_page(w, next, w->overflow)) return false;
            next = sq_be32(w->overflow);
            if (amount > payload_size - have) amount = (size_t)(payload_size - have);
            xx_rt_memcpy(w->payload + have, w->overflow + 4, amount);
            have += amount;
        }
        if (next) return false;
    }
    return sq_record(w, w->payload, (uint32_t)payload_size) && row(w);
}

/* In-order walk of a table b-tree with an explicit stack (depth below 64):
 * the cells of a page in pointer order, an interior cell's child before the
 * next cell, the overlap check once a page's cells are done, then the
 * rightmost child. */
static bool sq_walk_tree(sq_walk *w, uint32_t root, sq_row_fn row)
{
    uint32_t depth, usable = w->g.usable;
    sq_walk_reset(w);
    if (!root || !sq_enter(w, root, 0)) return false;
    depth = 1;
    while (depth) {
        sq_frame *fr = &w->frames[depth - 1U];
        const uint8_t *p = w->page[depth - 1U];
        if (fr->index < fr->cells) {
            uint32_t cursor;
            if (sq_stopped(w)) return false;
            cursor = sq_be16(p + fr->pointers + fr->index * 2U);
            ++fr->index;
            if (cursor < fr->content || cursor >= usable) return false;
            if (fr->type == 5) {
                uint32_t child;
                uint64_t key;
                if (usable - cursor < 4U) return false;
                child = sq_be32(p + cursor);
                cursor += 4U;
                if (!sq_varint(p, &cursor, usable, &key) || !sq_enter(w, child, depth)) return false;
                ++depth;
            } else if (!sq_leaf(w, p, cursor, row))
                return false;
            continue;
        }
        if (!fr->right) {
            fr->right = true;
            if (fr->overlap) return false;
            if (fr->type == 5) {
                if (!sq_enter(w, sq_be32(p + fr->start + 8), depth)) return false;
                ++depth;
                continue;
            }
        }
        --depth;
    }
    return true;
}

/* ------------------------------------------------------------------ */
/* Members                                                             */

static void sq_free_table(void *p)
{
    sq_table *t = (sq_table *)p;
    if (t) {
        xx_mem_free(t->folded);
        xx_mem_free(t);
    }
}

/* Unicode simple case folding (Qt's QString::toCaseFolded) for the scripts
 * a table name is likely to use: Latin (Basic, Latin-1, Extended-A,
 * Extended Additional), Greek, Cyrillic, Armenian and fullwidth Latin.
 * Other scalars are compared as they are. */
static uint32_t sq_fold(uint32_t c)
{
    if (c < 0x80U) return c >= 'A' && c <= 'Z' ? c + 32U : c;
    if (c == 0xb5U) return 0x3bcU;
    if (c >= 0xc0U && c <= 0xdeU && c != 0xd7U) return c + 32U;
    if (c >= 0x100U && c <= 0x17fU) {
        if (c == 0x178U) return 0xffU;
        if (c == 0x17fU) return 's';
        if (c == 0x130U || c == 0x131U || c == 0x138U || c == 0x149U) return c;
        if ((c >= 0x139U && c <= 0x148U) || (c >= 0x179U && c <= 0x17eU)) return c & 1U ? c + 1U : c;
        return c & 1U ? c : c + 1U;
    }
    if (c == 0x345U || c == 0x1fbeU) return 0x3b9U;
    if (c == 0x386U) return 0x3acU;
    if (c >= 0x388U && c <= 0x38aU) return c + 37U;
    if (c == 0x38cU) return 0x3ccU;
    if (c == 0x38eU || c == 0x38fU) return c + 63U;
    if ((c >= 0x391U && c <= 0x3a1U) || (c >= 0x3a3U && c <= 0x3abU)) return c + 32U;
    switch (c) {
    case 0x3c2U: return 0x3c3U;
    case 0x3d0U: return 0x3b2U;
    case 0x3d1U: return 0x3b8U;
    case 0x3d5U: return 0x3c6U;
    case 0x3d6U: return 0x3c0U;
    case 0x3f0U: return 0x3baU;
    case 0x3f1U: return 0x3c1U;
    case 0x3f5U: return 0x3b5U;
    case 0x1e9bU: return 0x1e61U;
    case 0x1e9eU: return 0xdfU;
    case 0x4c0U: return 0x4cfU;
    default: break;
    }
    if (c >= 0x400U && c <= 0x40fU) return c + 80U;
    if (c >= 0x410U && c <= 0x42fU) return c + 32U;
    if ((c >= 0x460U && c <= 0x481U) || (c >= 0x48aU && c <= 0x4bfU) || (c >= 0x4d0U && c <= 0x52fU) || (c >= 0x1e00U && c <= 0x1e95U) ||
        (c >= 0x1ea0U && c <= 0x1effU))
        return c & 1U ? c : c + 1U;
    if (c >= 0x4c1U && c <= 0x4ceU) return c & 1U ? c + 1U : c;
    if (c >= 0x531U && c <= 0x556U) return c + 48U;
    if (c >= 0xff21U && c <= 0xff3aU) return c + 32U;
    return c;
}

/* UTF-8 of UTF-16 units. A lone surrogate becomes U+FFFD in a name; in the
 * folded key it keeps its own three-byte form so distinct names stay apart. */
static char *sq_units_utf8(const uint16_t *u, uint32_t n, bool fold)
{
    char *out = (char *)xx_mem_alloc((size_t)n * 3U + 1U);
    size_t o = 0;
    uint32_t i;
    if (!out) return NULL;
    for (i = 0; i < n; ++i) {
        uint32_t c = u[i];
        if (c >= 0xd800U && c <= 0xdbffU && i + 1U < n && u[i + 1U] >= 0xdc00U && u[i + 1U] <= 0xdfffU) {
            c = 0x10000U + ((c - 0xd800U) << 10) + (u[i + 1U] - 0xdc00U);
            ++i;
        } else if (c >= 0xd800U && c <= 0xdfffU && !fold)
            c = 0xfffdU;
        if (fold) c = sq_fold(c);
        if (c < 0x80U) out[o++] = (char)c;
        else if (c < 0x800U) {
            out[o++] = (char)(0xc0U | (c >> 6));
            out[o++] = (char)(0x80U | (c & 0x3fU));
        } else if (c < 0x10000U) {
            out[o++] = (char)(0xe0U | (c >> 12));
            out[o++] = (char)(0x80U | ((c >> 6) & 0x3fU));
            out[o++] = (char)(0x80U | (c & 0x3fU));
        } else {
            out[o++] = (char)(0xf0U | (c >> 18));
            out[o++] = (char)(0x80U | ((c >> 12) & 0x3fU));
            out[o++] = (char)(0x80U | ((c >> 6) & 0x3fU));
            out[o++] = (char)(0x80U | (c & 0x3fU));
        }
    }
    out[o] = 0;
    return out;
}

static bool sq_ascii_is(const uint16_t *u, uint32_t n, const char *word)
{
    uint32_t i;
    for (i = 0; i < n; ++i) {
        uint32_t c = u[i];
        if (!word[i]) return false;
        if (c >= 'a' && c <= 'z') c -= 32U;
        if (c != (unsigned char)word[i]) return false;
    }
    return !word[n];
}

/* The table name as a file name (Qt's transformation, on UTF-16 units). The
 * result has at most 255 units, the most a Windows file name can have.
 * Deliberate differences, for long names only: Qt trims spaces and dots before
 * the cut and not after it, so "CON", 252 spaces and "x" is listed as a name
 * that Windows opens as the device, and its "_" can be a 256th unit. Qt's
 * console repairs both when it writes the file; the xfu console does not. */
static uint32_t sq_file_name(const uint16_t *u, uint32_t n, uint16_t *out)
{
    static const char forbidden[] = "\"*/:<>?\\|";
    uint32_t begin = 0, end = n, length, stem, i;
    if (end > begin && (u[begin] == '/' || u[begin] == '\\')) ++begin;
    if (end > begin && (u[end - 1U] == '/' || u[end - 1U] == '\\')) --end;
    if (end > begin && u[end - 1U] == '\r') --end;
    while (end > begin && (u[end - 1U] == ' ' || u[end - 1U] == '.')) --end;
    if (end - begin > SQ_NAME_KEEP) {
        end = begin + SQ_NAME_KEEP;
        while (end > begin && (u[end - 1U] == ' ' || u[end - 1U] == '.')) --end;
    }
    if (end == begin) {
        out[0] = '_';
        return 1;
    }
    length = end - begin;
    for (i = 0; i < length; ++i) {
        uint16_t c = u[begin + i];
        /* DEL as well: Qt keeps it, the xfu console refuses it in a name. */
        if (c < 32U || c == 127U || (c < 128U && xx_rt_strchr(forbidden, (char)c))) c = '_';
        out[i + 1U] = c;
    }
    for (stem = 0; stem < length && out[stem + 1U] != '.'; ++stem) {
    }
    if (sq_ascii_is(out + 1, stem, "AUX") || sq_ascii_is(out + 1, stem, "CON") || sq_ascii_is(out + 1, stem, "NUL") || sq_ascii_is(out + 1, stem, "PRN") ||
        sq_ascii_is(out + 1, stem, "CLOCK$") ||
        (stem == 4 && (sq_ascii_is(out + 1, 3, "COM") || sq_ascii_is(out + 1, 3, "LPT")) && out[4] >= '1' && out[4] <= '9')) {
        out[0] = '_';
        if (length == SQ_NAME_KEEP) {
            --length;
            /* Ends at the stem at the latest. */
            while (out[length] == ' ' || out[length] == '.') --length;
        }
        return length + 1U;
    }
    for (i = 0; i < length; ++i) out[i] = out[i + 1U];
    return length;
}

/* Only a lack of memory makes this fail. */
static bool sq_add_table(sq_walk *w, const sq_field *name, uint32_t root)
{
    pm_stream *s = w->stream;
    uint16_t file[SQ_NAME_KEEP + 1U];
    uint32_t units, length;
    sq_table *t;
    char *display;
    pm_member *m;
    if (!w->units && !(w->units = (uint16_t *)xx_mem_alloc(SQ_MAX_NAME_UNITS * sizeof(*w->units)))) return sq_no_memory(w);
    units = sq_field_units(w, name, w->units);
    length = sq_file_name(w->units, units, file);
    t = (sq_table *)xx_mem_alloc(sizeof(*t));
    display = sq_units_utf8(file, length, false);
    if (t) {
        xx_mem_zero(t, sizeof(*t));
        t->folded = sq_units_utf8(file, length, true);
    }
    if (!t || !display || !t->folded || !pm_add(w->f, s, "table", 0, 0)) {
        sq_free_table(t);
        xx_mem_free(display);
        return sq_no_memory(w);
    }
    t->geometry = w->g;
    t->root = root;
    m = &s->items[s->count - 1U];
    m->display_name = display;
    m->context = t;
    m->free_context = sq_free_table;
    /* Extraction refuses a table that was not measured. */
    m->read_all = sq_read_all;
    return true;
}

/* sqlite_schema rows: type, name, tbl_name, rootpage, sql. */
static bool sq_schema_row(sq_walk *w)
{
    const sq_field *type, *name, *root;
    const uint8_t *p;
    if (w->field_count != 5) return false;
    type = &w->fields[0];
    p = w->payload + type->offset;
    if (!sq_is_text(type) || type->units != 5) return true;
    if (w->g.encoding == 1) {
        if (xx_rt_memcmp(p, "table", 5)) return true;
    } else {
        uint32_t i;
        for (i = 0; i < 5U; ++i)
            if (sq_unit16(w, p, i) != (uint16_t)"table"[i]) return true;
    }
    name = &w->fields[1];
    root = &w->fields[3];
    if (!sq_is_text(name) || !name->units || name->units > SQ_MAX_NAME_UNITS || root->serial < 1 || root->serial > 9 || root->serial == 7 ||
        root->integer > w->g.pages || w->stream->count >= SQ_MAX_TABLES)
        return false;
    return sq_add_table(w, name, (uint32_t)root->integer);
}

static int sq_compare_names(const void *left, const void *right, void *context)
{
    (void)context;
    return xx_rt_strcmp((*(const sq_table *const *)left)->folded, (*(const sq_table *const *)right)->folded);
}

/* True when no two members have the same folded name. The file chooses names
 * and order, so they are sorted: xx_rt_qsort_context is a heapsort on every
 * platform, while comparing all pairs of 4096 long names takes seconds. */
static bool sq_names_differ(sq_walk *w)
{
    const pm_stream *s = w->stream;
    const sq_table **order;
    size_t i;
    bool differ = true;
    if (s->count < 2U) return true;
    if (sq_stopped(w)) return false;
    if (!(order = (const sq_table **)xx_mem_alloc(s->count * sizeof(*order)))) return sq_no_memory(w);
    for (i = 0; i < s->count; ++i) order[i] = (const sq_table *)s->items[i].context;
    xx_rt_qsort_context((void *)order, s->count, sizeof(*order), sq_compare_names, NULL);
    for (i = 1; differ && i < s->count; ++i) differ = xx_rt_strcmp(order[i - 1U]->folded, order[i]->folded) != 0;
    xx_mem_free((void *)order);
    /* Polled even when a name repeats: after a stop the schema is not refused, the call fails. */
    if (sq_stopped(w)) return false;
    return differ;
}

typedef enum sq_tables_result {
    SQ_TABLES_FOUND,
    SQ_TABLES_REFUSED, /* Qt would not open the database */
    SQ_TABLES_ABORTED  /* a stop or no memory: nothing is known of the file */
} sq_tables_result;

/* The table members. */
static sq_tables_result sq_tables(Abstractformat *f, pm_stream *s, const sq_geometry *g, xx_pd_struct *pd)
{
    sq_walk w;
    sq_tables_result result = SQ_TABLES_REFUSED;
    if (!sq_walk_init(&w, f, g, pd)) return SQ_TABLES_ABORTED;
    w.stream = s;
    if (sq_walk_tree(&w, 1, sq_schema_row) && sq_names_differ(&w)) {
        if (s->count) ((sq_table *)s->items[0].context)->start = w.c;
        result = SQ_TABLES_FOUND;
    } else if (sq_stopped(&w) || w.oom)
        result = SQ_TABLES_ABORTED;
    sq_walk_free(&w);
    return result;
}

static void sq_clear(pm_stream *s)
{
    size_t i;
    for (i = 0; i < s->count; ++i) {
        if (s->items[i].free_context) s->items[i].free_context(s->items[i].context);
        xx_mem_free(s->items[i].display_name);
        xx_mem_free(s->items[i].memory);
    }
    s->count = 0;
}

static bool pm_parse(Abstractformat *f, pm_stream *s, xx_pd_struct *pd)
{
    sq_geometry g;
    sq_tables_result tables;
    uint32_t i;
    if (!sq_header(f, &g)) return false;
    s->size = (int64_t)g.page_size * g.pages;
    tables = sq_tables(f, s, &g, pd);
    if (tables != SQ_TABLES_REFUSED) return tables == SQ_TABLES_FOUND;
    /* A schema that does not walk, or two tables with one file name: Qt
     * does not open the file. It stays a database with its raw pages. */
    sq_clear(s);
    if (!sq_header_strict(f, &g)) return false;
    for (i = 0; i < g.pages; ++i) {
        char name[48];
        if (pd && xx_pd_is_stopped(pd)) return false;
        xx_rt_snprintf(name, sizeof(name), "page-%u.bin", (unsigned)i + 1);
        if (!pm_add(f, s, name, (int64_t)i * g.page_size, g.page_size)) return false;
    }
    return true;
}

/* A stop or a lack of memory fails this extraction like any other reason does:
 * the member was measured as good and stays so, and a later try can succeed. */
static bool sq_read_all(Abstractformat *f, pm_member *m, xx_io_device *output, xx_pd_struct *pd)
{
    sq_table *t = (sq_table *)m->context;
    sq_walk w;
    bool ok;
    if (!t || !t->measured || !t->ok || !sq_walk_init(&w, f, &t->geometry, pd)) return false;
    w.c = t->start;
    w.total = t->total;
    w.output = output;
    if (output && !(w.buffer = (uint8_t *)xx_mem_alloc(SQ_WRITE_BUFFER))) {
        sq_walk_free(&w);
        return false;
    }
    ok = sq_walk_tree(&w, t->root, sq_export_row) && sq_flush(&w) && w.entry == m->size && !sq_stopped(&w);
    sq_walk_free(&w);
    return ok;
}

/* Measure every table in order, as Qt renders them when it opens the
 * archive: sizes, failures and each table's starting limits. False when the
 * archive does not open: past the text limit, stopped, or out of memory. */
static bool sq_measure(Abstractformat *f, pm_stream *s, xx_pd_struct *pd)
{
    sq_table *first;
    sq_walk w;
    int64_t total = 0;
    size_t i;
    bool ok = true;
    /* Nothing to measure: no tables, or the raw page listing. */
    if (!s->count || !s->items[0].context) return true;
    first = (sq_table *)s->items[0].context;
    if (!sq_walk_init(&w, f, &first->geometry, pd)) return false;
    w.c = first->start;
    for (i = 0; i < s->count; ++i) {
        pm_member *m = &s->items[i];
        sq_table *t = (sq_table *)m->context;
        if (sq_stopped(&w)) {
            ok = false;
            break;
        }
        t->start = w.c;
        t->total = total;
        w.entry = 0;
        w.total = total;
        t->ok = sq_walk_tree(&w, t->root, sq_export_row);
        /* Polled again: the walk does not poll after its last row. */
        if (w.limit_hit || w.oom || sq_stopped(&w)) {
            ok = false;
            break;
        }
        t->measured = true;
        /* Generated text has no extent in the file: listed as stored. */
        m->size = m->packed_size = t->ok ? w.entry : 0;
        if (t->ok) total = w.total;
    }
    sq_walk_free(&w);
    return ok;
}

static xx_archive_record_state *sq_create_records(Abstractformat *f, const xx_list_s *opts, xx_pd_struct *pd)
{
    xx_archive_record_state *st = pm_create_records(f, opts, pd);
    pm_stream *s;
    if (!st) return NULL;
    s = (pm_stream *)st->internal_state;
    if (!sq_measure(f, s, pd) || (s->count && !(st->has_record = pm_record(st)))) {
        xx_archive_record_state_free(st);
        return NULL;
    }
    return st;
}

void xx_sqlite3_init(xx_sqlite3 *r, xx_io_device *d, int64_t b)
{
    if (r) {
        xx_mem_zero(r, sizeof(*r));
        pm_init(&r->format, d, b, XX_FILE_TYPE_SQLITE3, "sqlite");
        r->format.create_archive_records_reading = sq_create_records;
    }
}
xx_sqlite3 *xx_sqlite3_create(xx_io_device *d, int64_t b)
XX_ARCHIVE_CREATE_BODY(xx_sqlite3, r, xx_sqlite3_init, d, b)
void xx_sqlite3_destroy(xx_sqlite3 *r)
{
    if (r) xx_format_cleanup_extra_parameters(&r->format);
}
void xx_sqlite3_free(xx_sqlite3 *r)
{
    if (r) {
        xx_sqlite3_destroy(r);
        xx_mem_free(r);
    }
}
bool xx_sqlite3_check_is_valid(Abstractformat *f, xx_pd_struct *pd)
{
    return pm_valid(f, pd);
}
bool xx_sqlite3_handle_base_info(Abstractformat *f, xx_pd_struct *pd)
{
    return pm_handle(f, pd);
}
