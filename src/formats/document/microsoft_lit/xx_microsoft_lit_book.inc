/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * Microsoft Reader book in memory: container, sections, sealing, manifest. Written from the format description
 * only. Included by xx_microsoft_lit.c after xx_microsoft_lit_crypt.inc. Every offset and size of the file is
 * untrusted: sums are made in 64 bits and checked against the buffer before each access. */

#define LIT_MAX_ENTRIES 1000000U
#define LIT_MAX_NAME 4096U
#define LIT_MAX_SECTIONS 64U
#define LIT_MAX_SECTION_NAME 128U
#define LIT_MAX_TRANSFORMS 8U
#define LIT_MAX_RECORDS 65535U
#define LIT_MAX_DEPTH 256U
#define LIT_MAX_ATOMS 65535U
#define LIT_MAX_FS_NODES 1000000U
/* Budget, in byte steps, for everything that is not linear in the size of the file: name collisions, link lookups,
   output that is thrown away, and streams or sections that several entries make the reader decode again and again.
   A well-formed book of the largest size needs less than half of it. */
#define LIT_WORK_LIMIT UINT64_C(2000000000)
/* Price of one step along a row of taken slots in a name table. Names chosen to meet in one place of a table make
   every lookup walk the whole row; the budget ends that after about half a billion steps. */
#define LIT_PROBE_COST 4U
#define LIT_INPUT_PAD 16U

typedef struct lit_entry {
    uint32_t name_at, name_len; /* name bytes inside the file buffer */
    uint32_t hash;
    uint64_t section, offset, size;
} lit_entry;
typedef struct lit_section {
    char name[LIT_MAX_SECTION_NAME + 1U];
    uint8_t state; /* 0 not decoded, 1 decoded, 2 failed */
    uint8_t *data;
    size_t size, charged;
} lit_section;
typedef struct lit_stream {
    const uint8_t *p;
    size_t n;
    uint8_t *owned;
    size_t charged;
} lit_stream;
typedef struct lit_record {
    const uint8_t *internal, *original; /* inside the manifest stream, cut at the first NUL */
    uint32_t internal_len, original_len;
    unsigned group;
    char *local; /* path string as written into links */
    uint32_t local_len;
    char *member; /* name in the member list */
} lit_record;
typedef struct lit_member {
    char *name;
    size_t at, size;
    bool failed;
} lit_member;
typedef struct lit_fs_node {
    char *key; /* path with '/' between components, letters folded as the file system compares them */
    uint32_t len, hash;
    bool dir;
} lit_fs_node;
typedef struct lit_book {
    const uint8_t *file;
    size_t file_size;
    xx_pd_struct *pd;
    uint64_t limit, used, peak, work;
    uint32_t seed; /* of the name tables, from the book's header */
    const char *error; /* first error */
    bool fatal;        /* the book cannot be opened (as opposed to one member being damaged) */
    uint64_t content_offset;
    uint32_t entry_chunk, entry_unknown, count_chunk, count_unknown;
    lit_entry *entries;
    size_t entry_count, entry_capacity;
    uint32_t *entry_slots;
    size_t entry_slot_count;
    lit_section sections[LIT_MAX_SECTIONS];
    unsigned section_count;
    unsigned drm_level;
    uint8_t book_key[8];
    lit_stream manifest;
    lit_record *records;
    size_t record_count;
    bool relative_links;
    lit_fs_node *fs_nodes;
    size_t fs_count, fs_capacity;
    uint32_t *fs_slots;
    size_t fs_slot_count;
    uint8_t *out;
    /* out_wasted: bytes written for members that failed (their share of the output limit is not given back);
       out_stop: end of what may be written without asking lit_out_reserve */
    size_t out_size, out_capacity, out_wasted, out_stop;
    lit_member *members;
    size_t member_count;
} lit_book;

static bool lit_fail(lit_book *b, const char *why)
{
    if (!b->error) b->error = why;
    return false;
}
static bool lit_fatal(lit_book *b, const char *why)
{
    b->fatal = true;
    return lit_fail(b, why);
}
static bool lit_stopped(lit_book *b)
{
    if (b->pd && xx_pd_is_stopped(b->pd)) {
        lit_fatal(b, "LIT decoding was cancelled");
        return true;
    }
    return false;
}
static bool lit_work(lit_book *b, uint64_t steps)
{
    b->work += steps;
    return b->work <= LIT_WORK_LIMIT || lit_fatal(b, "LIT book needs too much work (names or links)");
}
static bool lit_charge(lit_book *b, uint64_t n)
{
    if (n > b->limit || b->used > b->limit - n) return lit_fatal(b, "LIT decoder exceeds archive memory limit");
    b->used += n;
    if (b->used > b->peak) b->peak = b->used;
    return true;
}
static void lit_uncharge(lit_book *b, uint64_t n)
{
    b->used = b->used > n ? b->used - n : 0;
}
static void *lit_alloc(lit_book *b, uint64_t n)
{
    void *p;
    if (n > (uint64_t)(SIZE_MAX / 2U) || !lit_charge(b, n)) return NULL;
    p = xx_mem_alloc(n ? (size_t)n : 1U);
    if (!p) {
        lit_uncharge(b, n);
        lit_fatal(b, "LIT decoder is out of memory");
    }
    return p;
}
static uint32_t lit_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8U) | ((uint32_t)p[2] << 16U) | ((uint32_t)p[3] << 24U);
}
static uint64_t lit_u64(const uint8_t *p)
{
    return (uint64_t)lit_u32(p) | ((uint64_t)lit_u32(p + 4) << 32U);
}
static unsigned lit_lower(unsigned c)
{
    return c >= 'A' && c <= 'Z' ? c + 32U : c;
}
/* Hash of a name without regard to ASCII case. Every byte is spread over the whole word and the start value comes
   from the book, so names cannot be lined up in a table by simple arithmetic; the work budget (LIT_PROBE_COST) is
   what bounds a table that was attacked all the same. */
static uint32_t lit_hash_mix(uint32_t h)
{
    h ^= h >> 16U;
    h *= 0x85EBCA6BU;
    h ^= h >> 13U;
    h *= 0xC2B2AE35U;
    h ^= h >> 16U;
    return h;
}
static uint32_t lit_name_hash(uint32_t seed, const uint8_t *p, size_t n)
{
    uint32_t h = seed;
    size_t i;
    for (i = 0; i < n; ++i) {
        h = (h ^ lit_lower(p[i])) * 0x9E3779B1U;
        h = (h << 15U) | (h >> 17U);
    }
    return lit_hash_mix(h ^ (uint32_t)n);
}
static bool lit_name_equal(const uint8_t *a, const uint8_t *b, size_t n)
{
    size_t i;
    for (i = 0; i < n; ++i)
        if (lit_lower(a[i]) != lit_lower(b[i])) return false;
    return true;
}

/* One code point of the lenient UTF-8 of the format: 1..6 bytes, no check for overlong forms or surrogates.
   Returns the number of bytes, 0 for an invalid or cut-off sequence. */
static unsigned lit_unit(const uint8_t *p, size_t n, uint32_t *value)
{
    uint32_t c;
    unsigned more, i;
    if (!n) return 0;
    c = p[0];
    if (c < 0x80U) {
        *value = c;
        return 1;
    }
    if (c < 0xC0U || c >= 0xFEU) return 0;
    more = c < 0xE0U ? 1U : c < 0xF0U ? 2U : c < 0xF8U ? 3U : c < 0xFCU ? 4U : 5U;
    if (n <= more) return 0;
    c &= 0x7FU >> (more + 1U);
    for (i = 1; i <= more; ++i) {
        if ((p[i] & 0xC0U) != 0x80U) return 0;
        c = (c << 6U) | (p[i] & 0x3FU);
    }
    *value = c;
    return more + 1U;
}

/* ---- directory ---- */
/* Variable-length big-endian base-128 number. A value that does not fit is stored as all-ones: every use of an
   offset, size or section number is range-checked later and then fails. */
static bool lit_encint(const uint8_t *p, size_t n, size_t *pos, uint64_t *value)
{
    uint64_t v = 0;
    bool overflow = false;
    while (*pos < n) {
        const uint8_t c = p[(*pos)++];
        if (v >> 57U) overflow = true;
        v = (v << 7U) | (c & 0x7FU);
        if (!(c & 0x80U)) {
            *value = overflow ? UINT64_MAX : v;
            return true;
        }
    }
    return false;
}
static bool lit_add_entry(lit_book *b, size_t name_at, size_t name_len, uint64_t section, uint64_t offset, uint64_t size)
{
    lit_entry *e;
    if (b->entry_count >= LIT_MAX_ENTRIES) return lit_fatal(b, "LIT directory has too many entries");
    if (b->entry_count == b->entry_capacity) {
        const size_t capacity = b->entry_capacity ? b->entry_capacity * 2U : 64U;
        lit_entry *grown;
        if (!lit_charge(b, (uint64_t)capacity * sizeof(*grown))) return false;
        grown = (lit_entry *)xx_mem_realloc(b->entries, capacity * sizeof(*grown));
        if (!grown) return lit_fatal(b, "LIT decoder is out of memory");
        lit_uncharge(b, (uint64_t)b->entry_capacity * sizeof(*grown));
        b->entries = grown;
        b->entry_capacity = capacity;
    }
    e = &b->entries[b->entry_count++];
    e->name_at = (uint32_t)name_at;
    e->name_len = (uint32_t)name_len;
    e->section = section;
    e->offset = offset;
    e->size = size;
    return true;
}
/* Checks the header of a directory piece and returns its chunk geometry. */
static bool lit_directory_header(lit_book *b, const uint8_t *p, uint64_t size, uint32_t chunk_len, uint32_t unknown, uint32_t *chunks)
{
    int32_t count;
    if (size < 32U || xx_rt_memcmp(p, "IFCM", 4)) return lit_fatal(b, "LIT directory header is damaged");
    if (lit_u32(p + 8) != chunk_len || lit_u32(p + 12) != unknown || chunk_len < 64U || chunk_len > 1048576U) return lit_fatal(b, "LIT directory header is damaged");
    count = (int32_t)lit_u32(p + 24);
    if (count < 1 || 32U + (uint64_t)count * chunk_len != size) return lit_fatal(b, "LIT directory size is inconsistent");
    *chunks = (uint32_t)count;
    return true;
}
static bool lit_read_directory(lit_book *b, uint64_t at, uint64_t size)
{
    const uint8_t *piece = b->file + (size_t)at;
    uint32_t chunks, i, slots;
    size_t k;
    if (!lit_directory_header(b, piece, size, b->entry_chunk, b->entry_unknown, &chunks)) return false;
    for (i = 0; i < chunks; ++i) {
        const uint8_t *c = piece + 32U + (size_t)i * b->entry_chunk;
        const uint8_t *data = c + 48;
        uint32_t tail, announced, seen = 0;
        size_t room, pos = 0;
        if (lit_stopped(b)) return false;
        if (xx_rt_memcmp(c, "AOLL", 4)) continue;
        tail = lit_u32(c + 4);
        if (tail >= b->entry_chunk || b->entry_chunk - tail < 48U) return lit_fatal(b, "LIT directory chunk is damaged");
        room = (size_t)(b->entry_chunk - 48U - tail);
        announced = (uint32_t)c[b->entry_chunk - 2U] | ((uint32_t)c[b->entry_chunk - 1U] << 8U);
        while (pos < room && (!announced || seen < announced)) {
            uint64_t name_len, section, offset, entry_size;
            size_t name_at;
            if (!lit_encint(data, room, &pos, &name_len)) return lit_fatal(b, "LIT directory entry is damaged");
            if (name_len > LIT_MAX_NAME || name_len + 3U > (uint64_t)(room - pos)) {
                /* without a count the entries end where no further entry fits (zero fill) */
                if (!announced && !name_len) break;
                return lit_fatal(b, "LIT directory entry is damaged");
            }
            name_at = (size_t)(data + pos - b->file);
            pos += (size_t)name_len;
            if (!lit_encint(data, room, &pos, &section) || !lit_encint(data, room, &pos, &offset) || !lit_encint(data, room, &pos, &entry_size))
                return lit_fatal(b, "LIT directory entry is damaged");
            if (!lit_add_entry(b, name_at, (size_t)name_len, section, offset, entry_size)) return false;
            ++seen;
        }
    }
    if (!b->entry_count) return lit_fatal(b, "LIT directory is empty");
    /* name index: first entry of a name wins, names compare without regard to ASCII case */
    b->seed = lit_name_hash(0x4C495431U ^ (uint32_t)b->file_size, b->file, 40);
    slots = 64;
    while (slots < b->entry_count * 2U) slots *= 2U;
    b->entry_slots = (uint32_t *)lit_alloc(b, (uint64_t)slots * sizeof(uint32_t));
    if (!b->entry_slots) return false;
    xx_rt_memset(b->entry_slots, 0, (size_t)slots * sizeof(uint32_t));
    b->entry_slot_count = slots;
    for (k = 0; k < b->entry_count; ++k) {
        lit_entry *e = &b->entries[k];
        uint64_t steps = 1;
        uint32_t h;
        if (!(k & 0xFFFU) && lit_stopped(b)) return false;
        e->hash = lit_name_hash(b->seed, b->file + e->name_at, e->name_len);
        h = e->hash & (slots - 1U);
        for (;;) {
            const uint32_t other = b->entry_slots[h];
            const lit_entry *o;
            if (!other) {
                b->entry_slots[h] = (uint32_t)k + 1U;
                break;
            }
            o = &b->entries[other - 1U];
            if (o->hash == e->hash && o->name_len == e->name_len) {
                steps += e->name_len;
                if (lit_name_equal(b->file + o->name_at, b->file + e->name_at, e->name_len)) break;
            }
            h = (h + 1U) & (slots - 1U);
            ++steps;
        }
        if (!lit_work(b, steps * LIT_PROBE_COST)) return false;
    }
    return true;
}
/* Entry of a name, NULL when there is none. NULL with b->fatal set: the work budget is used up. */
static const lit_entry *lit_find(lit_book *b, const char *name, size_t len)
{
    const lit_entry *found = NULL;
    uint64_t steps = 1;
    uint32_t hash, h;
    if (!b->entry_slot_count || b->fatal) return NULL;
    hash = lit_name_hash(b->seed, (const uint8_t *)name, len);
    h = hash & (uint32_t)(b->entry_slot_count - 1U);
    for (;;) {
        const uint32_t other = b->entry_slots[h];
        const lit_entry *o;
        if (!other) break;
        o = &b->entries[other - 1U];
        if (o->hash == hash && o->name_len == len) {
            steps += len;
            if (lit_name_equal(b->file + o->name_at, (const uint8_t *)name, len)) {
                found = o;
                break;
            }
        }
        h = (h + 1U) & (uint32_t)(b->entry_slot_count - 1U);
        ++steps;
    }
    return lit_work(b, steps * LIT_PROBE_COST) ? found : NULL;
}

/* ---- container ---- */
static bool lit_read_container(lit_book *b)
{
    const uint8_t *f = b->file;
    uint64_t piece_at[5], piece_size[5], table_end, pos;
    uint32_t header, pieces, secondary, i, chunks;
    const uint8_t *sec;
    if (b->file_size < 40U || xx_rt_memcmp(f, "ITOLITLS", 8) || lit_u32(f + 8) != 1U) return lit_fatal(b, "not a Microsoft Reader book");
    header = lit_u32(f + 12);
    pieces = lit_u32(f + 16);
    secondary = lit_u32(f + 20);
    if (header < 40U || header > 65536U || pieces < 5U || pieces > 64U || secondary < 40U || secondary > 65536U) return lit_fatal(b, "LIT header is damaged");
    table_end = (uint64_t)header + 16U * (uint64_t)pieces;
    if (table_end + secondary >= b->file_size) return lit_fatal(b, "LIT header is damaged");
    for (i = 0; i < pieces; ++i) {
        const uint64_t at = lit_u64(f + header + 16U * i), size = lit_u64(f + header + 16U * i + 8U);
        if (at > UINT32_MAX || size > UINT32_MAX || at > b->file_size || size > b->file_size - at) return lit_fatal(b, "LIT piece lies outside the file");
        if (i < 5U) {
            piece_at[i] = at;
            piece_size[i] = size;
        }
    }
    if (piece_size[3] != 16U || piece_size[4] != 16U) return lit_fatal(b, "LIT header is damaged");
    /* secondary header: one untagged block, then tagged blocks up to its exact end */
    sec = f + (size_t)table_end;
    pos = lit_u32(sec + 4);
    while (pos < secondary) {
        uint32_t tag, version, length;
        if (secondary - pos < 12U) return lit_fatal(b, "LIT secondary header is damaged");
        tag = lit_u32(sec + pos);
        version = lit_u32(sec + pos + 4);
        length = lit_u32(sec + pos + 8);
        if (tag == 0x4C4F4143U) { /* CAOL */
            if (version != 2U || secondary - pos < 48U) return lit_fatal(b, "LIT secondary header is damaged or of a newer format");
            b->entry_chunk = lit_u32(sec + pos + 20);
            b->count_chunk = lit_u32(sec + pos + 24);
            b->entry_unknown = lit_u32(sec + pos + 28);
            b->count_unknown = lit_u32(sec + pos + 32);
            pos += 48U;
        } else if (tag == 0x46535449U) { /* ITSF */
            if (version != 4U || secondary - pos < 32U || length < 32U) return lit_fatal(b, "LIT secondary header is damaged or of a newer format");
            if (lit_u32(sec + pos + 20)) return lit_fatal(b, "LIT content lies outside the file");
            b->content_offset = lit_u32(sec + pos + 16);
            pos += length;
        } else {
            if (length < 12U) return lit_fatal(b, "LIT secondary header is damaged");
            pos += length;
        }
    }
    if (pos != secondary || !b->content_offset || b->content_offset > b->file_size) return lit_fatal(b, "LIT secondary header is damaged");
    if (!lit_read_directory(b, piece_at[1], piece_size[1])) return false;
    return lit_directory_header(b, f + (size_t)piece_at[2], piece_size[2], b->count_chunk, b->count_unknown, &chunks);
}

/* ---- streams ---- */
static void lit_stream_free(lit_book *b, lit_stream *s)
{
    if (s->owned) {
        xx_mem_free(s->owned);
        lit_uncharge(b, s->charged);
    }
    s->owned = NULL;
    s->p = NULL;
    s->n = 0;
    s->charged = 0;
}
static bool lit_section_decode(lit_book *b, unsigned index);
/* Returns 1 with the stream's bytes, 0 when there is no such stream, -1 on error. With plain_only a stream outside
   section 0 is an error (the streams that describe a section). */
static int lit_stream_get(lit_book *b, const char *name, size_t len, lit_stream *s, bool plain_only)
{
    const lit_entry *e = lit_find(b, name, len);
    xx_rt_memset(s, 0, sizeof(*s));
    if (!e) return b->fatal ? -1 : 0;
    s->p = b->file;
    if (!e->size) return 1;
    if (e->section == 0U) {
        const uint64_t room = (uint64_t)b->file_size - b->content_offset;
        if (e->offset > room || e->size > b->file_size) {
            lit_fail(b, "LIT stream lies outside the file");
            return -1;
        }
        if (e->size <= room - e->offset) {
            s->p = b->file + (size_t)(b->content_offset + e->offset);
            s->n = (size_t)e->size;
            return 1;
        }
        /* a stream that starts inside the file and runs past its end: the missing bytes read as zero */
        if (!lit_work(b, e->size)) return -1;
        s->owned = (uint8_t *)lit_alloc(b, e->size);
        if (!s->owned) return -1;
        s->charged = (size_t)e->size;
        xx_rt_memset(s->owned, 0, (size_t)e->size);
        xx_rt_memcpy(s->owned, b->file + (size_t)(b->content_offset + e->offset), (size_t)(room - e->offset));
        s->p = s->owned;
        s->n = (size_t)e->size;
        return 1;
    }
    if (plain_only || e->section >= b->section_count) {
        lit_fail(b, "LIT stream names a wrong section");
        return -1;
    }
    if (!lit_section_decode(b, (unsigned)e->section)) return -1;
    {
        const lit_section *sec = &b->sections[e->section];
        if (e->offset > sec->size || e->size > sec->size - e->offset) {
            lit_fail(b, "LIT stream lies outside its section");
            return -1;
        }
        s->p = sec->data + (size_t)e->offset;
        s->n = (size_t)e->size;
    }
    return 1;
}
static int lit_stream_get_z(lit_book *b, const char *name, lit_stream *s, bool plain_only)
{
    return lit_stream_get(b, name, xx_rt_strlen(name), s, plain_only);
}

/* ---- sections ---- */
static bool lit_read_sections(lit_book *b)
{
    lit_stream s;
    size_t pos = 4;
    unsigned count, i, k;
    const int found = lit_stream_get_z(b, "::DataSpace/NameList", &s, true);
    bool ok = false;
    if (found <= 0) return lit_fatal(b, "LIT section list is missing");
    if (s.n < 4U) goto done;
    count = (unsigned)s.p[2] | ((unsigned)s.p[3] << 8U);
    if (!count || count > LIT_MAX_SECTIONS) goto done;
    for (i = 0; i < count; ++i) {
        unsigned n;
        if (s.n - pos < 2U) goto done;
        n = (unsigned)s.p[pos] | ((unsigned)s.p[pos + 1U] << 8U);
        pos += 2U;
        if (n > LIT_MAX_SECTION_NAME || (s.n - pos) / 2U < (size_t)n + 1U) goto done;
        for (k = 0; k < n; ++k) b->sections[i].name[k] = (char)s.p[pos + k * 2U];
        b->sections[i].name[n] = 0;
        pos += ((size_t)n + 1U) * 2U;
    }
    b->section_count = count;
    ok = true;
done:
    lit_stream_free(b, &s);
    return ok || lit_fatal(b, "LIT section list is damaged");
}
static void lit_section_drop(lit_book *b, lit_section *sec)
{
    xx_mem_free(sec->data);
    lit_uncharge(b, sec->charged);
    sec->data = NULL;
    sec->size = sec->charged = 0;
    sec->state = 0;
}
/* Undoes the LZX transform of a section: *data (size bytes, LIT_INPUT_PAD zero bytes behind it) is replaced by the
   decoded bytes. The section is a row of independent streams, one per window. */
static bool lit_section_lzx(lit_book *b, const char *prefix, const uint8_t *control, size_t control_size, uint8_t **data, size_t *size, size_t *charged)
{
    static const char table_name[] = "/Transform/{0A9007C6-4076-11D3-8789-0000F8105754}/InstanceData/ResetTable";
    char name[20 + LIT_MAX_SECTION_NAME + sizeof(table_name)];
    lit_stream table;
    uint8_t *plain = NULL;
    uint64_t total, interval, entries, window, spans, k, start = 0;
    uint32_t u;
    unsigned bits = 14;
    size_t n = xx_rt_strlen(prefix);
    bool ok = false;
    if (control_size < 32U || xx_rt_memcmp(control + 4, "LZXC", 4)) return lit_fail(b, "LIT compression parameters are damaged");
    for (u = lit_u32(control + 12); u; u >>= 1U) ++bits;
    if (bits < 15U || bits > 21U) return lit_fail(b, "LIT compression window is unsupported");
    window = (uint64_t)1U << bits;
    xx_rt_memcpy(name, prefix, n);
    xx_rt_memcpy(name + n, table_name, sizeof(table_name));
    if (lit_stream_get(b, name, n + sizeof(table_name) - 1U, &table, true) <= 0) return lit_fail(b, "LIT reset table is missing");
    if (table.n < 40U) {
        lit_fail(b, "LIT reset table is damaged");
        goto done;
    }
    total = lit_u64(table.p + 16);
    interval = lit_u64(table.p + 32);
    entries = (table.n - 40U) / 8U;
    if (total > b->limit || total > (uint64_t)(SIZE_MAX / 2U)) {
        lit_fatal(b, "LIT decoder exceeds archive memory limit");
        goto done;
    }
    if (!lit_work(b, total)) goto done;
    spans = (total + window - 1U) / window;
    if (spans > 1U && (!interval || interval > window || window % interval)) {
        lit_fail(b, "LIT reset table is unsupported");
        goto done;
    }
    plain = (uint8_t *)lit_alloc(b, total + LIT_INPUT_PAD);
    if (!plain) goto done;
    xx_rt_memset(plain + (size_t)total, 0, LIT_INPUT_PAD);
    for (k = 0; k < spans; ++k) {
        const uint64_t out_at = k * window, out_size = total - out_at < window ? total - out_at : window;
        uint64_t end = *size;
        size_t in_size, written = 0;
        if (lit_stopped(b)) goto failed;
        if (k + 1U < spans) {
            const uint64_t index = (k + 1U) * (window / interval);
            if (index >= entries) {
                lit_fail(b, "LIT reset table is too short");
                goto failed;
            }
            end = lit_u64(table.p + 40U + (size_t)index * 8U);
            if (end <= start || end >= *size) {
                lit_fail(b, "LIT reset table is damaged");
                goto failed;
            }
        }
        in_size = (size_t)(end - start);
        /* the last stream may be read a little past its end: the zero bytes behind the content */
        if (k + 1U == spans) in_size += (in_size & 1U) + 2U;
        if (!xx_lzx_decode_lenient(*data + (size_t)start, in_size, bits, plain + (size_t)out_at, (size_t)out_size, &written) || written != out_size) {
            lit_fail(b, "LIT compressed data is damaged");
            goto failed;
        }
        start = end;
    }
    xx_mem_free(*data);
    lit_uncharge(b, *charged);
    *data = plain;
    *size = (size_t)total;
    *charged = (size_t)total + LIT_INPUT_PAD;
    ok = true;
    goto done;
failed:
    xx_mem_free(plain);
    lit_uncharge(b, total + LIT_INPUT_PAD);
done:
    lit_stream_free(b, &table);
    return ok;
}
static bool lit_section_decode(lit_book *b, unsigned index)
{
    static const uint8_t guid_lzx[16] = {0xC6, 0x07, 0x90, 0x0A, 0x76, 0x40, 0xD3, 0x11, 0x87, 0x89, 0x00, 0x00, 0xF8, 0x10, 0x57, 0x54};
    static const uint8_t guid_des[16] = {0xA2, 0xE4, 0xF6, 0x67, 0xBF, 0x60, 0xD3, 0x11, 0x85, 0x40, 0x00, 0xC0, 0x4F, 0x58, 0xC3, 0xCF};
    lit_section *sec = &b->sections[index];
    char prefix[20 + LIT_MAX_SECTION_NAME + 1], name[20 + LIT_MAX_SECTION_NAME + 20];
    lit_stream list, content, control;
    uint8_t *data = NULL;
    lit_des *des = NULL;
    size_t size = 0, charged = 0, prefix_len, cpos = 0, i;
    bool ok = false;
    if (sec->state) return sec->state == 1U || lit_fail(b, "LIT section cannot be decoded");
    sec->state = 2;
    xx_rt_memset(&list, 0, sizeof(list));
    xx_rt_memset(&content, 0, sizeof(content));
    xx_rt_memset(&control, 0, sizeof(control));
    xx_rt_memcpy(prefix, "::DataSpace/Storage/", 20);
    prefix_len = 20U + xx_rt_strlen(sec->name);
    xx_rt_memcpy(prefix + 20, sec->name, prefix_len - 20U + 1U);
    xx_rt_memcpy(name, prefix, prefix_len);
    xx_rt_memcpy(name + prefix_len, "/Transform/List", 16);
    if (lit_stream_get(b, name, prefix_len + 15U, &list, true) <= 0) {
        lit_fail(b, "LIT section has no transform list");
        goto done;
    }
    xx_rt_memcpy(name + prefix_len, "/Content", 9);
    if (lit_stream_get(b, name, prefix_len + 8U, &content, true) <= 0) {
        lit_fail(b, "LIT section has no content");
        goto done;
    }
    xx_rt_memcpy(name + prefix_len, "/ControlData", 13);
    if (lit_stream_get(b, name, prefix_len + 12U, &control, true) < 0) goto done;
    if (list.n / 16U > LIT_MAX_TRANSFORMS) {
        lit_fail(b, "LIT section has too many transforms");
        goto done;
    }
    if (!content.n) {
        ok = true;
        goto done;
    }
    if (!lit_work(b, content.n)) goto done;
    size = content.n;
    charged = size + LIT_INPUT_PAD;
    data = (uint8_t *)lit_alloc(b, charged);
    if (!data) {
        charged = 0;
        goto done;
    }
    xx_rt_memcpy(data, content.p, size);
    xx_rt_memset(data + size, 0, LIT_INPUT_PAD);
    for (i = 0; i + 16U <= list.n; i += 16U) {
        uint32_t words;
        size_t record;
        if (control.n - cpos < 4U) {
            lit_fail(b, "LIT transform parameters are damaged");
            goto done;
        }
        words = lit_u32(control.p + cpos);
        if (words > 1024U || ((size_t)words + 1U) * 4U > control.n - cpos) {
            lit_fail(b, "LIT transform parameters are damaged");
            goto done;
        }
        record = ((size_t)words + 1U) * 4U;
        if (!xx_rt_memcmp(list.p + i, guid_des, 16)) {
            /* the key schedule lives only while this section is decrypted */
            if (!lit_work(b, (uint64_t)size * 4U + 65536U)) goto done;
            if (!des) {
                des = (lit_des *)lit_alloc(b, sizeof(*des));
                if (!des) goto done;
            }
            lit_des_set_key(des, b->book_key);
            lit_des_decrypt(des, data, size);
            lit_des_clear(des);
        } else if (!xx_rt_memcmp(list.p + i, guid_lzx, 16)) {
            if (!lit_section_lzx(b, prefix, control.p + cpos, record, &data, &size, &charged)) goto done;
        } else {
            lit_fail(b, "LIT section uses an unsupported transform");
            goto done;
        }
        cpos += record;
    }
    ok = true;
done:
    lit_stream_free(b, &list);
    lit_stream_free(b, &content);
    lit_stream_free(b, &control);
    if (des) {
        lit_des_clear(des);
        xx_mem_free(des);
        lit_uncharge(b, sizeof(*des));
    }
    if (ok) {
        sec->data = data;
        sec->size = size;
        sec->charged = charged;
        sec->state = 1;
    } else {
        xx_mem_free(data);
        lit_uncharge(b, charged);
    }
    return ok;
}

/* ---- sealing ---- */
static bool lit_unseal(lit_book *b, const lit_stream *meta)
{
    lit_stream source, plate, sealed, check;
    lit_hash hash;
    uint8_t digest[20] = {0}, key[8] = {0}, *plain = NULL;
    lit_des *des = NULL;
    unsigned i;
    bool ok = false;
    xx_rt_memset(&source, 0, sizeof(source));
    xx_rt_memset(&plate, 0, sizeof(plate));
    xx_rt_memset(&sealed, 0, sizeof(sealed));
    if (lit_stream_get_z(b, "/DRMStorage/DRMSource", &source, false) <= 0 ||
        (b->drm_level == 3U && lit_stream_get_z(b, "/DRMStorage/DRMBookplate", &plate, false) <= 0) ||
        lit_stream_get_z(b, "/DRMStorage/DRMSealed", &sealed, false) <= 0 || sealed.n < 16U || sealed.n > 4096U || (sealed.n & 7U))
        goto done;
    lit_hash_init(&hash);
    lit_hash_stream(&hash, meta->p, meta->n, true);
    lit_hash_stream(&hash, source.p, source.n, false);
    if (b->drm_level == 3U) lit_hash_stream(&hash, plate.p, plate.n, false);
    lit_hash_final(&hash, digest);
    xx_rt_memset(key, 0, sizeof(key));
    for (i = 0; i < 20; ++i) key[i & 7U] ^= digest[i];
    des = (lit_des *)lit_alloc(b, sizeof(*des));
    plain = (uint8_t *)lit_alloc(b, sealed.n);
    if (!des || !plain) goto done;
    lit_des_set_key(des, key);
    xx_rt_memcpy(plain, sealed.p, sealed.n);
    lit_des_decrypt(des, plain, sealed.n);
    if (plain[0]) goto done;
    xx_rt_memcpy(b->book_key, plain + 1, 8);
    /* nothing decoded so far may depend on the key */
    for (i = 0; i < b->section_count; ++i) lit_section_drop(b, &b->sections[i]);
    ok = lit_stream_get_z(b, "/DRMStorage/ValidationStream", &check, false) > 0 && check.n >= 8U && !xx_rt_memcmp(check.p, "MSReader", 8);
    lit_stream_free(b, &check);
done:
    /* the sealing key, what it was made from and the unsealed block do not stay in memory */
    if (des) {
        lit_des_clear(des);
        xx_mem_free(des);
        lit_uncharge(b, sizeof(*des));
    }
    if (plain) {
        xx_mem_zero(plain, sealed.n);
        xx_mem_free(plain);
        lit_uncharge(b, sealed.n);
    }
    xx_mem_zero(&hash, sizeof(hash));
    xx_mem_zero(digest, sizeof(digest));
    xx_mem_zero(key, sizeof(key));
    lit_stream_free(b, &source);
    lit_stream_free(b, &plate);
    lit_stream_free(b, &sealed);
    if (!ok && !b->fatal) {
        b->error = NULL;
        lit_fatal(b, "LIT book cannot be unsealed (DRM data is damaged)");
    }
    return ok;
}

/* ---- manifest ---- */
/* Counted string: one byte n, then n code points (lead bytes with the continuation bytes behind them). */
static bool lit_manifest_string(const uint8_t *p, size_t n, size_t *pos, const uint8_t **text, uint32_t *len)
{
    unsigned count;
    size_t at, cut;
    if (*pos >= n) return false;
    count = p[(*pos)++];
    at = *pos;
    while (count) {
        if (*pos >= n) return false;
        if ((p[*pos] & 0xC0U) != 0x80U) --count;
        ++*pos;
    }
    while (*pos < n && (p[*pos] & 0xC0U) == 0x80U) ++*pos;
    *text = p + at;
    /* names are used as terminated strings */
    for (cut = 0; cut < *pos - at && p[at + cut]; ++cut) {}
    *len = (uint32_t)cut;
    return true;
}
static bool lit_read_manifest(lit_book *b)
{
    lit_record *groups[4] = {NULL, NULL, NULL, NULL};
    size_t counts[4] = {0, 0, 0, 0}, pos = 0, total = 0, k;
    const uint8_t *p;
    size_t n;
    unsigned g;
    bool ok = false;
    const int found = lit_stream_get_z(b, "/manifest", &b->manifest, false);
    if (found <= 0) return lit_fatal(b, "LIT manifest is missing");
    p = b->manifest.p;
    n = b->manifest.n;
    while (pos < n) {
        const unsigned skip = p[pos++];
        if (!skip) break;
        if (skip > n - pos) goto done;
        pos += skip;
        for (g = 0; g < 4U; ++g) {
            uint32_t count, i;
            lit_record *list;
            if (n - pos < 4U) goto done;
            count = lit_u32(p + pos);
            pos += 4U;
            if (count > LIT_MAX_RECORDS || count > (n - pos) / 8U) goto done;
            if (!count) continue;
            list = (lit_record *)lit_alloc(b, (uint64_t)count * sizeof(*list));
            if (!list) goto done;
            xx_rt_memset(list, 0, (size_t)count * sizeof(*list));
            /* a later block replaces the group */
            if (groups[g]) {
                xx_mem_free(groups[g]);
                lit_uncharge(b, (uint64_t)counts[g] * sizeof(*list));
            }
            groups[g] = list;
            counts[g] = count;
            for (i = 0; i < count; ++i) {
                const uint8_t *type;
                uint32_t type_len;
                if (n - pos < 4U) goto done;
                pos += 4U;
                if (!lit_manifest_string(p, n, &pos, &list[i].internal, &list[i].internal_len) ||
                    !lit_manifest_string(p, n, &pos, &list[i].original, &list[i].original_len) || !lit_manifest_string(p, n, &pos, &type, &type_len) || pos >= n)
                    goto done;
                ++pos;
                list[i].group = g;
            }
        }
    }
    if (pos != n) goto done;
    for (g = 0; g < 4U; ++g) total += counts[g];
    if (total > LIT_MAX_RECORDS) goto done;
    b->records = (lit_record *)lit_alloc(b, (uint64_t)(total + 1U) * sizeof(lit_record));
    if (!b->records) goto done;
    for (g = 0, k = 0; g < 4U; ++g) {
        if (counts[g]) xx_rt_memcpy(b->records + k, groups[g], counts[g] * sizeof(lit_record));
        k += counts[g];
    }
    b->record_count = total;
    ok = true;
done:
    for (g = 0; g < 4U; ++g)
        if (groups[g]) {
            xx_mem_free(groups[g]);
            lit_uncharge(b, (uint64_t)counts[g] * sizeof(lit_record));
        }
    return ok || lit_fatal(b, "LIT manifest is damaged");
}
