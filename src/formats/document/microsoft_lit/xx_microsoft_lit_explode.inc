/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * Microsoft Reader book to an OEB package: member names, the package file and the documents (expansion of the
 * tag-compressed streams). Written from the format description only; the output follows the reference converter's
 * Windows build byte for byte (CR LF line ends, '\' in links). Included by xx_microsoft_lit.c after
 * xx_microsoft_lit_book.inc, xx_microsoft_lit_tables.inc and xx_microsoft_lit_fold.inc. */

/* ---- output ---- */
/* Sets out_stop from the buffer and from what is left of the output limit. */
static void lit_out_limit(lit_book *b)
{
    const size_t left = LIT_MAX_BLOB - b->out_wasted;
    b->out_stop = b->out_capacity < left ? b->out_capacity : left;
}
static bool lit_out_reserve(lit_book *b, size_t more)
{
    size_t capacity;
    uint8_t *grown;
    if (b->fatal) return false;
    if (more <= b->out_stop - b->out_size) return true;
    /* the output of members that failed counts as well: out_size + out_wasted never passes the limit */
    if (more > LIT_MAX_BLOB - b->out_wasted - b->out_size) return lit_fatal(b, "LIT book exceeds archive memory limit");
    if (more > b->out_capacity - b->out_size) {
        capacity = b->out_capacity ? b->out_capacity * 2U : 65536U;
        if (capacity < b->out_size + more) capacity = b->out_size + more;
        if (capacity > LIT_MAX_BLOB) capacity = LIT_MAX_BLOB;
        /* while it grows, the old and the new buffer may both exist */
        if (!lit_charge(b, capacity)) return false;
        grown = (uint8_t *)xx_mem_realloc(b->out, capacity);
        if (!grown) return lit_fatal(b, "LIT decoder is out of memory");
        lit_uncharge(b, b->out_capacity);
        b->out = grown;
        b->out_capacity = capacity;
    }
    lit_out_limit(b);
    return true;
}
/* Text output: the reference writes through a text-mode stream, every LF becomes CR LF. A failure is kept in
   b->fatal; the callers test it once per item. */
static void lit_out_char(lit_book *b, unsigned c)
{
    if (b->out_stop - b->out_size < 2U && !lit_out_reserve(b, 2)) return;
    if (c == '\n') b->out[b->out_size++] = '\r';
    b->out[b->out_size++] = (uint8_t)c;
}
static void lit_out_text(lit_book *b, const void *text, size_t n)
{
    const uint8_t *p = (const uint8_t *)text;
    size_t i;
    if (n > (LIT_MAX_BLOB - b->out_wasted - b->out_size) / 2U) {
        lit_fatal(b, "LIT book exceeds archive memory limit");
        return;
    }
    if (!lit_out_reserve(b, n * 2U)) return;
    for (i = 0; i < n; ++i) {
        if (p[i] == '\n') b->out[b->out_size++] = '\r';
        b->out[b->out_size++] = p[i];
    }
}
static void lit_out_string(lit_book *b, const char *text)
{
    lit_out_text(b, text, xx_rt_strlen(text));
}
static void lit_out_number(lit_book *b, uint32_t value)
{
    char digits[10];
    unsigned n = 0;
    do {
        digits[n++] = (char)('0' + value % 10U);
        value /= 10U;
    } while (value);
    while (n) lit_out_char(b, (unsigned char)digits[--n]);
}
static void lit_out_escaped(lit_book *b, uint32_t c)
{
    if (c == '&') lit_out_text(b, "&amp;", 5);
    else if (c == '<') lit_out_text(b, "&lt;", 4);
    else if (c == '>') lit_out_text(b, "&gt;", 4);
    else if (c < 0x80U) lit_out_char(b, c);
    else {
        lit_out_text(b, "&#", 2);
        lit_out_number(b, c);
        lit_out_char(b, ';');
    }
}

/* ---- member names ---- */
/* The reference creates its output files on a Windows file system while it chooses the names, and what that file
   system accepts decides the names. This is a model of it: paths of the files and folders made so far. */
typedef struct lit_scratch {
    char candidate[LIT_MAX_NAME + 1U], filtered[LIT_MAX_NAME + 1U], result[LIT_MAX_NAME + 1U], norm[LIT_MAX_NAME + 1U], lower[LIT_MAX_NAME + 1U];
} lit_scratch;

static bool lit_utf8_strict(const uint8_t *p, size_t n)
{
    size_t i = 0;
    while (i < n) {
        uint32_t c = 0;
        const unsigned k = lit_unit(p + i, n - i, &c);
        if (!k || k > 4U || c > 0x10FFFFU || (c >= 0xD800U && c <= 0xDFFFU) || (k == 2U && c < 0x80U) || (k == 3U && c < 0x800U) || (k == 4U && c < 0x10000U)) return false;
        i += k;
    }
    return true;
}
static bool lit_device_name(const char *p, size_t n)
{
    char stem[5];
    size_t base = 0, i;
    while (base < n && p[base] != '.') ++base;
    if (base != 3U && base != 4U) return false;
    for (i = 0; i < base; ++i) stem[i] = (char)lit_lower((unsigned char)p[i]);
    stem[base] = 0;
    if (base == 3U) return !xx_rt_strcmp(stem, "con") || !xx_rt_strcmp(stem, "prn") || !xx_rt_strcmp(stem, "aux") || !xx_rt_strcmp(stem, "nul");
    return (!xx_rt_strncmp(stem, "com", 3) || !xx_rt_strncmp(stem, "lpt", 3)) && stem[3] >= '1' && stem[3] <= '9';
}
/* Path as the file system resolves it: components joined with '/'. The last component loses trailing dots and
   spaces, an inner one a single trailing dot. Refused: "." and ".." components, characters Windows forbids, device
   names, names that are not UTF-8. *parent is the length of the folder part (0: none). */
static bool lit_fs_normalize(const char *path, size_t len, char *out, size_t *out_len, size_t *parent)
{
    size_t i = 0, n = 0;
    const size_t last = len;
    *parent = 0;
    /* a path that ends in a separator names no file */
    if (!len || len > LIT_MAX_NAME || path[len - 1U] == '/' || path[len - 1U] == '\\') return false;
    while (i < last) {
        size_t start, size, k;
        bool final;
        while (i < last && (path[i] == '/' || path[i] == '\\')) ++i;
        start = i;
        while (i < last && path[i] != '/' && path[i] != '\\') ++i;
        size = i - start;
        final = i == last;
        if ((size == 1U && path[start] == '.') || (size == 2U && path[start] == '.' && path[start + 1U] == '.')) return false;
        if (final) {
            while (size && (path[start + size - 1U] == '.' || path[start + size - 1U] == ' ')) --size;
        } else if (path[start + size - 1U] == '.') --size;
        if (!size || lit_device_name(path + start, size)) return false;
        for (k = 0; k < size; ++k) {
            const unsigned char c = (unsigned char)path[start + k];
            if (c < 32U || c == '<' || c == '>' || c == ':' || c == '"' || c == '|' || c == '?' || c == '*') return false;
        }
        if (n) {
            *parent = n;
            out[n++] = '/';
        }
        xx_rt_memcpy(out + n, path + start, size);
        n += size;
    }
    out[n] = 0;
    *out_len = n;
    return lit_utf8_strict((const uint8_t *)out, n);
}
/* Index of a path, -1 when it is not there. -1 with b->fatal set: the work budget is used up. */
static int lit_fs_find(lit_book *b, const char *key, size_t len, uint32_t hash)
{
    uint64_t steps = 1;
    uint32_t h;
    int found = -1;
    if (!b->fs_slot_count || b->fatal) return -1;
    h = hash & (uint32_t)(b->fs_slot_count - 1U);
    for (;;) {
        const uint32_t other = b->fs_slots[h];
        if (!other) break;
        if (b->fs_nodes[other - 1U].hash == hash && b->fs_nodes[other - 1U].len == len) {
            steps += len;
            if (!xx_rt_memcmp(b->fs_nodes[other - 1U].key, key, len)) {
                found = (int)(other - 1U);
                break;
            }
        }
        h = (h + 1U) & (uint32_t)(b->fs_slot_count - 1U);
        ++steps;
    }
    return lit_work(b, steps * LIT_PROBE_COST) ? found : -1;
}
static bool lit_fs_add(lit_book *b, const char *key, size_t len, uint32_t hash, bool dir)
{
    lit_fs_node *node;
    uint64_t steps = 1;
    uint32_t h;
    if (b->fs_count >= LIT_MAX_FS_NODES) return lit_fatal(b, "LIT book has too many member names");
    if (b->fs_count == b->fs_capacity) {
        const size_t capacity = b->fs_capacity ? b->fs_capacity * 2U : 64U;
        lit_fs_node *grown;
        if (!lit_charge(b, (uint64_t)capacity * sizeof(*grown))) return false;
        grown = (lit_fs_node *)xx_mem_realloc(b->fs_nodes, capacity * sizeof(*grown));
        if (!grown) return lit_fatal(b, "LIT decoder is out of memory");
        lit_uncharge(b, (uint64_t)b->fs_capacity * sizeof(*grown));
        b->fs_nodes = grown;
        b->fs_capacity = capacity;
    }
    if ((b->fs_count + 1U) * 2U > b->fs_slot_count) {
        const size_t slots = b->fs_slot_count ? b->fs_slot_count * 2U : 256U;
        uint32_t *table;
        size_t i;
        if (!lit_charge(b, (uint64_t)slots * sizeof(uint32_t))) return false;
        table = (uint32_t *)xx_mem_calloc(slots, sizeof(uint32_t));
        if (!table) return lit_fatal(b, "LIT decoder is out of memory");
        for (i = 0; i < b->fs_count; ++i) {
            h = b->fs_nodes[i].hash & (uint32_t)(slots - 1U);
            ++steps;
            while (table[h]) {
                h = (h + 1U) & (uint32_t)(slots - 1U);
                ++steps;
            }
            table[h] = (uint32_t)i + 1U;
            if (steps > 0x100000U) {
                if (lit_stopped(b) || !lit_work(b, steps * LIT_PROBE_COST)) {
                    xx_mem_free(table);
                    lit_uncharge(b, (uint64_t)slots * sizeof(uint32_t));
                    return false;
                }
                steps = 0;
            }
        }
        xx_mem_free(b->fs_slots);
        lit_uncharge(b, (uint64_t)b->fs_slot_count * sizeof(uint32_t));
        b->fs_slots = table;
        b->fs_slot_count = slots;
    }
    node = &b->fs_nodes[b->fs_count];
    node->key = (char *)lit_alloc(b, (uint64_t)len + 1U);
    if (!node->key) return false;
    xx_rt_memcpy(node->key, key, len);
    node->key[len] = 0;
    node->len = (uint32_t)len;
    node->hash = hash;
    node->dir = dir;
    h = hash & (uint32_t)(b->fs_slot_count - 1U);
    while (b->fs_slots[h]) {
        h = (h + 1U) & (uint32_t)(b->fs_slot_count - 1U);
        ++steps;
    }
    b->fs_slots[h] = (uint32_t)++b->fs_count;
    return lit_work(b, steps * LIT_PROBE_COST);
}
/* A letter as the file system compares it: ASCII in lower case, any other letter of the Basic Multilingual Plane as
   the first letter of its group (lit_fold_table). The result never needs more UTF-8 bytes than the letter. */
static uint32_t lit_fold(uint32_t c)
{
    size_t low = 0, high = sizeof(lit_fold_table) / sizeof(lit_fold_table[0]);
    if (c < 0x80U) return lit_lower(c);
    if (c > 0xFFFFU) return c;
    while (low < high) {
        const size_t mid = low + (high - low) / 2U;
        if (lit_fold_table[mid].from == c) return lit_fold_table[mid].to;
        if (lit_fold_table[mid].from < c) low = mid + 1U;
        else high = mid;
    }
    return c;
}
/* Makes a folder (an existing one is fine) or a new file. On success s->norm holds the resolved path. */
static bool lit_fs_make(lit_book *b, lit_scratch *s, const char *path, size_t len, bool dir, size_t *norm_len)
{
    size_t n, parent, i = 0, folded = 0, folded_parent = 0;
    uint32_t hash;
    int node;
    if (!lit_work(b, len + 16U) || !lit_fs_normalize(path, len, s->norm, &n, &parent)) return false;
    /* the key: the path with every letter folded (s->norm is valid UTF-8 here) */
    while (i < n) {
        uint32_t c = 0;
        const unsigned k = lit_unit((const uint8_t *)s->norm + i, n - i, &c);
        if (!k) return false;
        if (i == parent) folded_parent = folded;
        c = lit_fold(c);
        if (c < 0x80U) s->lower[folded++] = (char)c;
        else if (c < 0x800U) {
            s->lower[folded++] = (char)(0xC0U | (c >> 6U));
            s->lower[folded++] = (char)(0x80U | (c & 0x3FU));
        } else if (c < 0x10000U) {
            s->lower[folded++] = (char)(0xE0U | (c >> 12U));
            s->lower[folded++] = (char)(0x80U | ((c >> 6U) & 0x3FU));
            s->lower[folded++] = (char)(0x80U | (c & 0x3FU));
        } else {
            s->lower[folded++] = (char)(0xF0U | (c >> 18U));
            s->lower[folded++] = (char)(0x80U | ((c >> 12U) & 0x3FU));
            s->lower[folded++] = (char)(0x80U | ((c >> 6U) & 0x3FU));
            s->lower[folded++] = (char)(0x80U | (c & 0x3FU));
        }
        i += k;
    }
    if (parent) {
        node = lit_fs_find(b, s->lower, folded_parent, lit_name_hash(b->seed, (const uint8_t *)s->lower, folded_parent));
        if (node < 0 || !b->fs_nodes[node].dir) return false;
    }
    hash = lit_name_hash(b->seed, (const uint8_t *)s->lower, folded);
    node = lit_fs_find(b, s->lower, folded, hash);
    if (b->fatal) return false;
    if (node >= 0) return dir && b->fs_nodes[node].dir;
    *norm_len = n;
    return lit_fs_add(b, s->lower, folded, hash, dir);
}
/* Number of code points of a name; decoding stops at an undecodable sequence. */
static size_t lit_name_units(const uint8_t *p, size_t n)
{
    size_t i = 0, count = 0;
    uint32_t c;
    unsigned k;
    while ((k = lit_unit(p + i, n - i, &c)) != 0) {
        i += k;
        ++count;
    }
    return count;
}
/* Tries one candidate name for a record: filters it, makes its folders and the file. */
static bool lit_name_try(lit_book *b, lit_scratch *s, size_t len, lit_record *r)
{
    const char *c = s->candidate;
    char *f = s->filtered, *out = s->result;
    size_t flen = 0, i = 0, fp = 0, wp = 0, rlen = len, norm_len = 0;
    uint32_t unit;
    unsigned k;
    if (!len || len > LIT_MAX_NAME) return false;
    while ((k = lit_unit((const uint8_t *)c + i, len - i, &unit)) != 0) {
        if (unit < 0x20U || unit == 0x7FU || unit == '?' || unit == '<' || unit == '>' || unit == '"' || unit == '*' || unit == '|' || unit == ';' || unit == ':')
            f[flen++] = '_';
        else if (unit == '/' || unit == '\\') f[flen++] = '/';
        else {
            xx_rt_memcpy(f + flen, c + i, k);
            flen += k;
        }
        i += k;
    }
    /* The result starts as the unfiltered candidate; the components that are kept are written over its start. */
    xx_rt_memcpy(out, c, len);
    while (fp < flen) {
        size_t end = fp;
        while (end < flen && f[end] != '/') ++end;
        if (end == fp) break;
        if (f[fp] == '.') {
            fp = end < flen ? end + 1U : flen;
            continue;
        }
        xx_rt_memcpy(out + wp, f + fp, end - fp);
        wp += end - fp;
        rlen = wp;
        if (end >= flen || end + 1U >= flen) break;
        b->relative_links = true;
        lit_fs_make(b, s, out, wp, true, &norm_len);
        if (b->fatal) return false;
        out[wp++] = '\\';
        rlen = len;
        fp = end + 1U;
    }
    if (!lit_fs_make(b, s, out, rlen, false, &norm_len)) return false;
    r->local = (char *)lit_alloc(b, (uint64_t)rlen + 1U);
    r->member = (char *)lit_alloc(b, (uint64_t)norm_len + 1U);
    if (!r->local || !r->member) return false;
    xx_rt_memcpy(r->local, out, rlen);
    r->local[rlen] = 0;
    r->local_len = (uint32_t)rlen;
    xx_rt_memcpy(r->member, s->norm, norm_len + 1U);
    return true;
}
static bool lit_reserve_names(lit_book *b, const char *package_name)
{
    lit_scratch *s;
    size_t common = 0, k, norm_len = 0;
    bool ok = false;
    s = (lit_scratch *)lit_alloc(b, sizeof(*s));
    if (!s) return false;
    /* the package file is there first, so that no member takes its name */
    if (!lit_fs_make(b, s, package_name, xx_rt_strlen(package_name), false, &norm_len)) {
        lit_fatal(b, "LIT package name cannot be used");
        goto done;
    }
    if (b->record_count) common = lit_name_units(b->records[0].original, b->records[0].original_len);
    for (k = 1; k < b->record_count && common; ++k) {
        const lit_record *a = &b->records[0], *r = &b->records[k];
        size_t i = 0, j = 0, same = 0;
        while (same < common) {
            uint32_t x, y;
            const unsigned kx = lit_unit(a->original + i, a->original_len - i, &x), ky = lit_unit(r->original + j, r->original_len - j, &y);
            if (!kx || !ky || x != y) break;
            i += kx;
            j += ky;
            ++same;
        }
        common = same;
    }
    for (k = 0; k < b->record_count; ++k) {
        lit_record *r = &b->records[k];
        size_t i = 0, start = 0, units = 0, kept, ext_at, ext_len, counter;
        const uint8_t *kept_text;
        bool made = false;
        if (lit_stopped(b)) goto done;
        while (units < common) {
            uint32_t c;
            const unsigned n = lit_unit(r->original + i, r->original_len - i, &c);
            if (!n) break;
            i += n;
            ++units;
            if (c == '/' || c == '\\') start = i;
        }
        kept_text = r->original + start;
        kept = r->original_len - start;
        for (ext_at = kept; ext_at && kept_text[ext_at - 1U] != '.'; --ext_at) {}
        ext_at = ext_at ? ext_at - 1U : 0; /* no dot: the whole kept part is the extension */
        ext_len = kept - ext_at;
        if (kept && kept <= LIT_MAX_NAME) {
            xx_rt_memcpy(s->candidate, kept_text, kept);
            made = lit_name_try(b, s, kept, r);
        }
        for (counter = 0; !made && !b->fatal && counter <= 999U; ++counter) {
            size_t n = r->internal_len;
            if (n + 4U + ext_len > LIT_MAX_NAME) break;
            xx_rt_memcpy(s->candidate, r->internal, n);
            if (counter) {
                char digits[3];
                unsigned d = 0, value = (unsigned)counter;
                s->candidate[n++] = '-';
                do {
                    digits[d++] = (char)('0' + value % 10U);
                    value /= 10U;
                } while (value);
                while (d) s->candidate[n++] = digits[--d];
            }
            xx_rt_memcpy(s->candidate + n, kept_text + ext_at, ext_len);
            made = lit_name_try(b, s, n + ext_len, r);
        }
        if (!made) {
            lit_fatal(b, "LIT member name cannot be used");
            goto done;
        }
    }
    ok = true;
done:
    xx_mem_free(s);
    lit_uncharge(b, sizeof(*s));
    return ok;
}

/* ---- expansion of a tag-compressed stream ---- */
#define LIT_FLAG_OPEN 1U
#define LIT_FLAG_CLOSE 2U
#define LIT_FLAG_BLOCK 4U
#define LIT_FLAG_HEAD 8U
#define LIT_FLAG_ATOM 16U
#define LIT_LITERAL_NAME 0x8000U

typedef struct lit_text {
    const uint8_t *p;
    size_t n;
} lit_text;
typedef struct lit_level {
    bool space, indented, map_atom;
    const lit_attr *map; /* attribute names of the last table element of this level */
    size_t map_count;
    /* the element whose content this level is */
    size_t name_at, name_len;
    uint32_t flags;
} lit_level;
typedef struct lit_doc {
    lit_book *b;
    const uint8_t *p;
    size_t n, pos;
    bool package, pending, text_seen;
    const lit_record *self;
    lit_text *atom_tags, *atom_attrs;
    size_t atom_tag_count, atom_attr_count;
    uint64_t atom_tags_charged, atom_attrs_charged;
    lit_level *levels;
    unsigned depth;
} lit_doc;

static bool lit_doc_unit(lit_doc *d, uint32_t *value)
{
    const unsigned k = lit_unit(d->p + d->pos, d->n - d->pos, value);
    if (!k) return lit_fail(d->b, d->pos < d->n ? "LIT document has invalid UTF-8" : "LIT document is truncated");
    d->pos += k;
    return true;
}
static void lit_doc_break(lit_doc *d)
{
    unsigned i;
    lit_out_char(d->b, '\n');
    for (i = 0; i < d->depth; ++i) lit_out_char(d->b, ' ');
}
/* Custom element and attribute names of one document. */
static bool lit_doc_atoms(lit_doc *d, const lit_stream *atom)
{
    const uint8_t *p = atom->p;
    const size_t n = atom->n;
    size_t pos = 4, count, i;
    if (n <= 4U) return true;
    count = lit_u32(p);
    if (count > LIT_MAX_ATOMS) count = LIT_MAX_ATOMS;
    if (count > n) count = n;
    d->atom_tags = (lit_text *)lit_alloc(d->b, (uint64_t)(count + 1U) * sizeof(lit_text));
    if (!d->atom_tags) return false;
    d->atom_tags_charged = (uint64_t)(count + 1U) * sizeof(lit_text);
    for (i = 0; i < count; ++i) {
        size_t len;
        if (pos >= n) break;
        len = p[pos];
        if (!len || len > n - pos - 1U) break;
        d->atom_tags[i].p = p + pos + 1U;
        d->atom_tags[i].n = len;
        pos += 1U + len;
    }
    d->atom_tag_count = i;
    if (i < lit_u32(p) || n - pos < 4U) return true;
    count = lit_u32(p + pos);
    pos += 4U;
    if (count > LIT_MAX_ATOMS) count = LIT_MAX_ATOMS;
    if (count > n) count = n;
    d->atom_attrs = (lit_text *)lit_alloc(d->b, (uint64_t)(count + 1U) * sizeof(lit_text));
    if (!d->atom_attrs) return false;
    d->atom_attrs_charged = (uint64_t)(count + 1U) * sizeof(lit_text);
    for (i = 0; i < count; ++i) {
        uint32_t len;
        if (n - pos < 4U) break;
        len = lit_u32(p + pos);
        if (len > n - pos - 4U) break;
        d->atom_attrs[i].p = p + pos + 4U;
        d->atom_attrs[i].n = len;
        pos += 4U + (size_t)len;
    }
    d->atom_attr_count = i;
    return true;
}
/* Value of an attribute: a counted string, or a number. */
static bool lit_doc_value(lit_doc *d, bool hidden)
{
    lit_book *b = d->b;
    uint32_t n, c;
    if (!lit_doc_unit(d, &n)) return false;
    if (!hidden) lit_out_char(b, '"');
    if (n == 0xFFFFU) {
        if (!lit_doc_unit(d, &c)) return false;
        if (!c) return lit_fail(b, "LIT document has an invalid attribute value");
        if (!hidden) lit_out_number(b, c - 1U);
    } else {
        if (!n || n - 1U > d->n - d->pos) return lit_fail(b, "LIT document has an invalid attribute value");
        for (--n; n; --n) {
            if (!lit_doc_unit(d, &c)) return false;
            if (!hidden) lit_out_escaped(b, c);
        }
    }
    if (!hidden) lit_out_char(b, '"');
    return !b->fatal;
}
/* Path of a link target as seen from the document that is being written. */
static void lit_doc_relative(lit_doc *d, const lit_record *target)
{
    const uint8_t *me = (const uint8_t *)d->self->local, *you = (const uint8_t *)target->local;
    const size_t me_len = d->self->local_len, you_len = target->local_len;
    size_t i = 0, j = 0, mark = 0;
    for (;;) {
        uint32_t x = 0, y = 0;
        const unsigned kx = lit_unit(me + i, me_len - i, &x), ky = lit_unit(you + j, you_len - j, &y);
        if (!kx && !ky) break;
        if (!kx || !ky || x != y) {
            i += kx; /* the differing unit of this document's path is not looked at again */
            break;
        }
        i += kx;
        j += ky;
        if (x == '/' || x == '\\') mark = j;
    }
    for (; i < me_len; ++i) {
        if (me[i] == '/') lit_out_text(d->b, "../", 3);
        else if (me[i] == '\\') lit_out_text(d->b, "..\\", 3);
    }
    lit_out_text(d->b, you + mark, you_len - mark);
}
/* Value of href/src: the target is looked up among the book's files by the start of its internal name. */
static bool lit_doc_link(lit_doc *d)
{
    lit_book *b = d->b;
    const lit_record *hit = NULL;
    const uint8_t *v;
    uint32_t n, c;
    size_t start, len, cut = 0, k;
    uint64_t steps = 0;
    if (!lit_doc_unit(d, &n)) return false;
    if (n < 2U || n - 1U > d->n - d->pos) return lit_fail(b, "LIT document has an invalid link");
    start = d->pos;
    for (--n; n; --n)
        if (!lit_doc_unit(d, &c)) return false;
    v = d->p + start + 1U; /* without the type byte */
    len = d->pos - start - 1U;
    while (cut < len && v[cut] != '#') ++cut;
    for (k = 0; k < b->record_count && !hit; ++k) {
        const lit_record *r = &b->records[k];
        ++steps;
        if (cut > r->internal_len || (cut && r->internal[0] != v[0])) continue;
        steps += cut;
        if (!xx_rt_memcmp(r->internal, v, cut)) hit = r;
    }
    if (!lit_work(b, steps)) return false;
    lit_out_char(b, '"');
    if (!hit) lit_out_text(b, v, len);
    else {
        if (d->self && b->relative_links) lit_doc_relative(d, hit);
        else lit_out_text(b, hit->local, hit->local_len);
        lit_out_text(b, v + cut, len - cut);
    }
    lit_out_char(b, '"');
    return !b->fatal;
}
static bool lit_doc_attributes(lit_doc *d, const lit_level *level)
{
    lit_book *b = d->b;
    for (;;) {
        uint32_t id, c;
        const char *name = NULL;
        size_t name_len = 0, i;
        bool hidden = false;
        if (!lit_doc_unit(d, &id)) return false;
        if (!id) return true;
        if (id == LIT_LITERAL_NAME) {
            uint32_t n;
            if (!lit_doc_unit(d, &n)) return false;
            if (n < 2U || n - 1U > d->n - d->pos) return lit_fail(b, "LIT document has an invalid attribute name");
            lit_out_char(b, ' ');
            for (--n; n; --n) {
                if (!lit_doc_unit(d, &c)) return false;
                lit_out_escaped(b, c);
            }
            lit_out_char(b, '=');
            if (!lit_doc_value(d, false)) return false;
            continue;
        }
        if (level->map_atom) {
            if (id <= d->atom_attr_count) {
                name = (const char *)d->atom_attrs[id - 1U].p;
                name_len = d->atom_attrs[id - 1U].n;
            }
        } else {
            for (i = 0; i < level->map_count; ++i)
                if (level->map[i].id == id) {
                    name = level->map[i].name;
                    name_len = xx_rt_strlen(name);
                    break;
                }
        }
        if (!name) {
            const lit_attr *table = d->package ? lit_package_attrs : lit_doc_attrs;
            const size_t count = d->package ? sizeof(lit_package_attrs) / sizeof(lit_package_attrs[0]) : sizeof(lit_doc_attrs) / sizeof(lit_doc_attrs[0]);
            for (i = 0; i < count; ++i)
                if (table[i].id == id) {
                    name = table[i].name;
                    name_len = xx_rt_strlen(name);
                    hidden = d->package && id >= LIT_PACKAGE_HIDDEN_FIRST && id <= LIT_PACKAGE_HIDDEN_LAST;
                    break;
                }
        }
        if (!name) {
            lit_out_text(b, " ?", 2);
            lit_out_number(b, id);
            lit_out_text(b, "?=", 2);
            if (!lit_doc_value(d, false)) return false;
        } else if (hidden) {
            if (!lit_doc_value(d, true)) return false;
        } else {
            lit_out_char(b, ' ');
            lit_out_text(b, name, name_len);
            lit_out_char(b, '=');
            if ((name_len == 4U && !xx_rt_memcmp(name, "href", 4)) || (name_len == 3U && !xx_rt_memcmp(name, "src", 3))) {
                if (!lit_doc_link(d)) return false;
            } else if (!lit_doc_value(d, false)) return false;
        }
    }
}
/* Start tag of an element with its attributes; enters a level for its content unless the element is empty. */
static bool lit_doc_open(lit_doc *d, uint32_t flags)
{
    lit_book *b = d->b;
    lit_level *level = &d->levels[d->depth];
    const bool block = (flags & (LIT_FLAG_BLOCK | LIT_FLAG_HEAD)) != 0;
    uint32_t tag, c;
    size_t name_at, name_len;
    if (!lit_doc_unit(d, &tag)) return false;
    if (!tag) return lit_fail(b, "LIT document has an element without a name");
    if (level->space && (!d->text_seen || block)) d->pending = true;
    if (d->pending || d->package) {
        lit_doc_break(d);
        level->indented = true;
        d->pending = false;
    }
    if (block || d->package || !d->depth) d->pending = true;
    lit_out_char(b, '<');
    name_at = b->out_size;
    if (tag == LIT_LITERAL_NAME) {
        uint32_t n;
        if (!lit_doc_unit(d, &n)) return false;
        if (n < 2U || n - 1U > d->n - d->pos) return lit_fail(b, "LIT document has an invalid element name");
        for (--n; n; --n) {
            if (!lit_doc_unit(d, &c)) return false;
            lit_out_char(b, c & 0x7FU);
        }
    } else if (flags & LIT_FLAG_ATOM) {
        if (tag > d->atom_tag_count) return lit_fail(b, "LIT document names an unknown custom element");
        lit_out_text(b, d->atom_tags[tag - 1U].p, d->atom_tags[tag - 1U].n);
        level->map_atom = true;
        level->map = NULL;
        level->map_count = 0;
    } else {
        const char *name = NULL;
        level->map_atom = false;
        level->map = NULL;
        level->map_count = 0;
        if (d->package) {
            if (tag < LIT_PACKAGE_TAGS) name = lit_package_tags[tag];
        } else if (tag < LIT_DOC_TAGS && lit_doc_tags[tag].name) {
            name = lit_doc_tags[tag].name;
            level->map = lit_doc_tags[tag].map;
            level->map_count = lit_doc_tags[tag].map_count;
        }
        if (name) lit_out_string(b, name);
        else {
            lit_out_char(b, '?');
            lit_out_number(b, tag);
            lit_out_char(b, '?');
        }
    }
    name_len = b->out_size - name_at;
    if (b->fatal || !lit_doc_attributes(d, level)) return false;
    if (flags & LIT_FLAG_CLOSE) {
        lit_out_text(b, " />", 3);
        d->text_seen = false;
        return !b->fatal;
    }
    lit_out_char(b, '>');
    if (!d->package && block) d->pending = true;
    if (d->depth + 1U >= LIT_MAX_DEPTH) return lit_fail(b, "LIT document is nested too deeply");
    level = &d->levels[++d->depth];
    xx_rt_memset(level, 0, sizeof(*level));
    level->space = true;
    level->name_at = name_at;
    level->name_len = name_len;
    level->flags = flags;
    return !b->fatal;
}
/* End tag: leaves the level of the element's content. */
static void lit_doc_close(lit_doc *d)
{
    lit_book *b = d->b;
    const lit_level child = d->levels[d->depth];
    const lit_level *level = &d->levels[--d->depth];
    if (child.space && level->indented && !d->text_seen) lit_doc_break(d);
    lit_out_text(b, "</", 2);
    /* the name as it was written (line ends are converted already) */
    if (lit_out_reserve(b, child.name_len)) {
        xx_rt_memcpy(b->out + b->out_size, b->out + child.name_at, child.name_len);
        b->out_size += child.name_len;
    }
    lit_out_char(b, '>');
    if (child.space && (d->package || (child.flags & (LIT_FLAG_BLOCK | LIT_FLAG_HEAD)))) d->pending = true;
    d->text_seen = false;
}
/* Writes the expansion of one stream behind its fixed header. r is NULL for the package file. A false result
   without b->fatal means this stream is damaged. */
static bool lit_expand(lit_book *b, const lit_record *r, const lit_stream *content, const lit_stream *atom)
{
    static const char package_header[] = "<?xml version=\"1.0\" encoding=\"UTF-8\" ?>\n<!DOCTYPE package \n"
                                         "  PUBLIC \"+//ISBN 0-9673008-1-9//DTD OEB 1.0.1 Package//EN\"\n"
                                         "  \"http://openebook.org/dtds/oeb-1.0.1/oebpkg101.dtd\">";
    static const char document_header[] = "<?xml version=\"1.0\" encoding=\"UTF-8\" ?>\n<!DOCTYPE html PUBLIC \n"
                                          " \"+//ISBN 0-9673008-1-9//DTD OEB 1.0.1 Document//EN\"\n"
                                          " \"http://openebook.org/dtds/oeb-1.0.1/oebdoc101.dtd\">";
    lit_doc d;
    size_t items = 0;
    bool ok = false;
    xx_rt_memset(&d, 0, sizeof(d));
    d.b = b;
    d.p = content->p;
    d.n = content->n;
    d.package = !r;
    d.self = r;
    d.levels = (lit_level *)lit_alloc(b, (uint64_t)LIT_MAX_DEPTH * sizeof(lit_level));
    if (!d.levels) return false;
    if (!lit_work(b, (uint64_t)content->n + (atom ? atom->n : 0U))) goto done;
    xx_rt_memset(&d.levels[0], 0, sizeof(lit_level));
    d.levels[0].space = true;
    if (atom && !lit_doc_atoms(&d, atom)) goto done;
    lit_out_string(b, r ? document_header : package_header);
    while (d.pos < d.n) {
        lit_level *level = &d.levels[d.depth];
        uint32_t c, flags;
        if (b->fatal || (!(++items & 0xFFFU) && lit_stopped(b))) goto done;
        if (!lit_doc_unit(&d, &c)) goto done;
        if (c) {
            if (!d.text_seen || level->space) {
                level->space = c == ' ' || c == '\t' || c == '\n' || c == '\r';
                if (!level->space) d.text_seen = true;
            }
            d.pending = false;
            lit_out_escaped(b, c == 0x0BU ? '\n' : c);
            continue;
        }
        if (!lit_doc_unit(&d, &flags)) goto done;
        if (!flags) continue;
        if (flags & LIT_FLAG_OPEN) {
            if (!lit_doc_open(&d, flags)) goto done;
        } else if (flags & LIT_FLAG_CLOSE) {
            if (!lit_doc_unit(&d, &c)) goto done;
            if (!d.depth) {
                lit_fail(b, "LIT document has an end tag without a start tag");
                goto done;
            }
            lit_doc_close(&d);
        } else {
            lit_fail(b, "LIT document has an invalid item");
            goto done;
        }
    }
    if (d.depth) {
        lit_fail(b, "LIT document is truncated");
        goto done;
    }
    ok = !b->fatal;
done:
    xx_mem_free(d.levels);
    lit_uncharge(b, (uint64_t)LIT_MAX_DEPTH * sizeof(lit_level));
    xx_mem_free(d.atom_tags);
    lit_uncharge(b, d.atom_tags_charged);
    xx_mem_free(d.atom_attrs);
    lit_uncharge(b, d.atom_attrs_charged);
    return ok;
}

/* ---- the whole book ---- */
static void lit_book_free(lit_book *b)
{
    size_t i;
    for (i = 0; i < LIT_MAX_SECTIONS; ++i) xx_mem_free(b->sections[i].data);
    for (i = 0; i < b->record_count; ++i) {
        xx_mem_free(b->records[i].local);
        xx_mem_free(b->records[i].member);
    }
    for (i = 0; i < b->fs_count; ++i) xx_mem_free(b->fs_nodes[i].key);
    for (i = 0; i < b->member_count; ++i) xx_mem_free(b->members[i].name);
    xx_mem_zero(b->book_key, sizeof(b->book_key));
    xx_mem_free(b->entries);
    xx_mem_free(b->entry_slots);
    xx_mem_free(b->manifest.owned);
    xx_mem_free(b->records);
    xx_mem_free(b->fs_nodes);
    xx_mem_free(b->fs_slots);
    xx_mem_free(b->members);
    xx_mem_free(b->out);
    xx_rt_memset(b, 0, sizeof(*b));
}
static bool lit_member_add(lit_book *b, const char *name)
{
    lit_member *m = &b->members[b->member_count];
    const size_t n = xx_rt_strlen(name);
    m->name = (char *)lit_alloc(b, (uint64_t)n + 1U);
    if (!m->name) return false;
    xx_rt_memcpy(m->name, name, n + 1U);
    m->at = b->out_size;
    m->size = 0;
    m->failed = false;
    ++b->member_count;
    return true;
}
/* Converts the book in `file` into b->members / b->out. `used` is the memory already taken (the file itself).
   On failure b->error says why. The caller frees with lit_book_free in both cases. */
static bool lit_book_convert(lit_book *b, const uint8_t *file, size_t size, const char *package_name, uint64_t limit, uint64_t used, xx_pd_struct *pd)
{
    lit_stream meta, content, atom;
    char name[LIT_MAX_NAME + 32U];
    size_t k;
    int level = -1;
    bool ok = false;
    xx_rt_memset(b, 0, sizeof(*b));
    b->file = file;
    b->file_size = size;
    b->pd = pd;
    b->limit = limit;
    b->used = used;
    b->peak = used;
    xx_rt_memset(&meta, 0, sizeof(meta));
    if (size > LIT_MAX_BLOB) return lit_fatal(b, "LIT input or decoder exceeds archive memory limit");
    if (!lit_read_container(b) || !lit_read_sections(b)) return false;
    if (!lit_find(b, "/meta", 5)) return lit_fatal(b, "LIT book has no package description");
    if (b->fatal) return false;
    b->drm_level = lit_find(b, "/DRMStorage/Licenses/EUL", 24)   ? 5U
                   : lit_find(b, "/DRMStorage/DRMBookplate", 24) ? 3U
                   : lit_find(b, "/DRMStorage/DRMSealed", 21)    ? 1U
                                                                 : 0U;
    if (b->fatal) return false;
    if (b->drm_level == 5U) return lit_fatal(b, "LIT owner-key DRM5 requires a personal key and is unsupported");
    if (b->drm_level) {
        bool unsealed;
        if (lit_stream_get_z(b, "/meta", &meta, false) <= 0) return lit_fatal(b, "LIT package description cannot be read");
        unsealed = lit_unseal(b, &meta);
        lit_stream_free(b, &meta);
        if (!unsealed) return false;
    }
    if (lit_stream_get_z(b, "/meta", &meta, false) <= 0) return lit_fatal(b, "LIT package description cannot be read");
    if (!lit_read_manifest(b) || !lit_reserve_names(b, package_name)) goto done;
    b->members = (lit_member *)lit_alloc(b, (uint64_t)(b->record_count + 1U) * sizeof(lit_member));
    if (!b->members) goto done;
    level = xx_pd_enter_level(pd, (uint64_t)b->record_count + 1U, "Decoding Microsoft Reader book");
    if (!lit_member_add(b, package_name)) goto done;
    if (!lit_expand(b, NULL, &meta, NULL)) {
        if (!b->fatal) {
            b->error = NULL;
            lit_fatal(b, "LIT package description is damaged");
        }
        goto done;
    }
    b->members[0].size = b->out_size;
    for (k = 0; k < b->record_count; ++k) {
        const lit_record *r = &b->records[k];
        lit_member *m;
        bool good = false;
        if (lit_stopped(b) || !lit_member_add(b, r->member)) goto done;
        m = &b->members[b->member_count - 1U];
        xx_pd_set_current(pd, level, (uint64_t)k + 1U);
        xx_rt_memset(&content, 0, sizeof(content));
        xx_rt_memset(&atom, 0, sizeof(atom));
        if (r->internal_len <= LIT_MAX_NAME) {
            size_t n = 6U + r->internal_len;
            xx_rt_memcpy(name, "/data/", 6);
            xx_rt_memcpy(name + 6, r->internal, r->internal_len);
            if (r->group < 2U) {
                xx_rt_memcpy(name + n, "/atom", 5);
                if (lit_stream_get(b, name, n + 5U, &atom, false) >= 0) {
                    xx_rt_memcpy(name + n, "/content", 8);
                    if (lit_stream_get(b, name, n + 8U, &content, false) > 0) good = lit_expand(b, r, &content, &atom);
                    else lit_fail(b, "LIT member has no data");
                }
            } else if (lit_stream_get(b, name, n, &content, false) > 0) {
                if (content.n > LIT_MAX_BLOB - b->out_size) lit_fatal(b, "LIT book exceeds archive memory limit");
                else if (lit_out_reserve(b, content.n)) {
                    if (content.n) xx_rt_memcpy(b->out + b->out_size, content.p, content.n);
                    b->out_size += content.n;
                    good = true;
                }
            } else lit_fail(b, "LIT member has no data");
        }
        lit_stream_free(b, &content);
        lit_stream_free(b, &atom);
        /* what was written is work, kept or not */
        if (b->fatal || !lit_work(b, b->out_size - m->at)) goto done;
        if (!good) {
            /* this member is damaged; the others are still wanted. Its output is dropped, but its share of the
               output limit is not given back: all members together never write more than the limit. */
            b->error = NULL;
            b->out_wasted += b->out_size - m->at;
            b->out_size = m->at;
            lit_out_limit(b);
            m->failed = true;
        }
        m->size = b->out_size - m->at;
    }
    ok = true;
done:
    if (level >= 0) xx_pd_leave_level(pd, level);
    lit_stream_free(b, &meta);
    return ok;
}
