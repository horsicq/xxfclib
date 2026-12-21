/* Copyright (c) 2026 hors<horsicq@gmail.com>. SPDX-License-Identifier: MIT */
#ifndef XX_ARCHIVE_OUTPUT_NAME_H
#define XX_ARCHIVE_OUTPUT_NAME_H

/* Private filename boundary for legacy readers. Metadata retains the stored
 * name. Never consult the host locale: each reader supplies its wire charset.
 * A character Windows forbids in a name is written as '_' there, as the
 * reference readers write it. %HH escapes stand for what else cannot be
 * stored (literal '%' and the generated-name marker '~' are escaped too, so
 * an escape is never mistaken for a stored name). Root stripping is an explicit reader policy, never the
 * default; a traversal component is rejected before any conversion.
 * CRT-free on every platform (xx_rt_* only): die_engine compiles it into the
 * /NODEFAULTLIB cdie console, where strcmp/snprintf are unresolved. */
#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/codepages/xx_codepage.h"
#include "xxfclib/data/xx_pd.h"
#include "xxfclib/io/xx_io.h"
#include "xx_extract_names.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/sort/xx_sort.h"
#include "xxfclib/strings/xx_string.h"
#include <limits.h>
#ifdef _WIN32
#include <windows.h>
#endif

/* Windows compares output paths the way its file system does (UTF-16,
 * ordinal, without regard to case); other hosts compare bytes. Defining
 * XX_ARCHIVE_OUTPUT_BYTEWISE selects the byte rule on Windows too, so that
 * the tests can check it there. */
#if defined(_WIN32) && !defined(XX_ARCHIVE_OUTPUT_BYTEWISE)
#define XX_ARCHIVE_OUTPUT_WIDE 1
#else
#define XX_ARCHIVE_OUTPUT_WIDE 0
#endif

#define XX_ARCHIVE_NAME_ROOTED 1U
#define XX_ARCHIVE_NAME_DRIVE 2U
#define XX_ARCHIVE_NAME_NATIVE_TAR 4U
/* A DOS drive prefix becomes a folder named after its letter: "C:\WINDOWS\x"
 * and "C:/x" are written as "C_/WINDOWS/x" and "C_/x" (the reference
 * readers' layout; Inno Setup builds its names the same way). */
#define XX_ARCHIVE_NAME_DRIVE_FOLDER 8U
/* LHA writes '_' for internal colons on all hosts. */
#define XX_ARCHIVE_NAME_ESCAPE_COLON 16U

/* The ASCII letter of a "C:" drive prefix. */
static inline bool xx_archive_name_drive_letter(char c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
}

/* A component that names the folder itself or its parent, or that Windows
 * aliases to one by dropping trailing dots and spaces: empty, or made only
 * of dots and spaces ("." "..", ".. ", ". .", "..."). */
static inline bool xx_archive_name_dot_component(const char *s, size_t n)
{
    size_t i;
    for (i = 0; i < n; ++i)
        if (s[i] != '.' && s[i] != ' ') return false;
    return true;
}

/* Member names of formats without folders, in place: '/', '\\' and ':'
 * become '_', and a name that is empty or only dots and spaces is made of
 * '_' ("..": "__", ".. ": "___"; Windows would trim a kept trailing space),
 * so every name is an ordinary file in the output folder. The buffer must
 * hold at least 2 bytes. */
static inline void xx_archive_flat_name(char *name)
{
    size_t i, n = xx_rt_strlen(name);
    for (i = 0; i < n; ++i)
        if (name[i] == '/' || name[i] == '\\' || name[i] == ':') name[i] = '_';
    if (!n) {
        name[0] = '_';
        name[1] = 0;
    } else if (xx_archive_name_dot_component(name, n)) {
        for (i = 0; i < n; ++i) name[i] = '_';
    }
}

/* A relative path a reader built from folder components ('/' or '\\'
 * separated): no root, no drive prefix or ':' anywhere, no control
 * character and no empty, ".", ".." or other dot-and-space-only component. */
static inline bool xx_archive_relative_name_ok(const char *name)
{
    const char *start = name, *p;
    if (!name || !*name) return false;
    for (p = name;; ++p) {
        unsigned char c = (unsigned char)*p;
        if (!c || c == '/' || c == '\\') {
            if (xx_archive_name_dot_component(start, (size_t)(p - start))) return false;
            if (!c) return true;
            start = p + 1;
        } else if (c == 0 || c == 127 || (!xx_io_extract_names_mapped() && (c < 32 || c == ':'))) {
            return false;
        }
    }
}

static bool xx_archive_name_device(const char *s, size_t n)
{
    char b[9];
    size_t i = 0;
    while (i < n && i < sizeof(b) - 1 && s[i] != '.') {
        unsigned char c = (unsigned char)s[i];
        b[i++] = (char)(c >= 'a' && c <= 'z' ? c - 32 : c);
    }
    while (i && (b[i - 1] == ' ' || b[i - 1] == '.')) --i;
    b[i] = 0;
    return !xx_rt_strcmp(b, "CON") || !xx_rt_strcmp(b, "PRN") || !xx_rt_strcmp(b, "AUX") || !xx_rt_strcmp(b, "NUL") || !xx_rt_strcmp(b, "CLOCK$") ||
           !xx_rt_strcmp(b, "CONIN$") || !xx_rt_strcmp(b, "CONOUT$") ||
           (i == 4 && (!xx_rt_memcmp(b, "COM", 3) || !xx_rt_memcmp(b, "LPT", 3)) && b[3] >= '1' && b[3] <= '9') ||
           (i == 5 && (!xx_rt_memcmp(b, "COM", 3) || !xx_rt_memcmp(b, "LPT", 3)) && (unsigned char)b[3] == 0xc2 &&
            ((unsigned char)b[4] == 0xb9 || (unsigned char)b[4] == 0xb2 || (unsigned char)b[4] == 0xb3));
}

/* As xx_archive_output_name below. *out_of_memory (may be NULL) tells the two
 * kinds of NULL apart: true, there was no memory for the name; false, the
 * member has no output path. */
static inline char *xx_archive_output_name_checked(const char *raw, unsigned codepage, unsigned flags, bool *out_of_memory)
{
    const char *s = raw, *p, *start;
    char *out, *converted = NULL, drive = 0;
    size_t length, used, written, at = 0;
    bool converted_valid = true;
    const xx_codepage *utf8 = xx_codepage_by_number(65001), *cp = xx_codepage_by_number(codepage);
    static const char hex[] = "0123456789ABCDEF";
    if (out_of_memory) *out_of_memory = false;
    if (!s || !*s) return NULL;
    /* UNC/device paths are never reinterpreted as archive-relative names. */
    if ((s[0] == '/' || s[0] == '\\') && (s[1] == '/' || s[1] == '\\')) return NULL;
    if (s[0] == '/' || s[0] == '\\') {
        if (!(flags & XX_ARCHIVE_NAME_ROOTED)) return NULL;
        ++s;
    }
    /* Without a flag the ':' of a drive prefix is a character like any other
     * where '_' is written for it ("C:/x" becomes "C_/x"); elsewhere the
     * member has no output path. */
    if (xx_archive_name_drive_letter(s[0]) && s[1] == ':' && ((flags & (XX_ARCHIVE_NAME_DRIVE | XX_ARCHIVE_NAME_DRIVE_FOLDER)) || !xx_extract_maps_names())) {
        if (!(flags & (XX_ARCHIVE_NAME_DRIVE | XX_ARCHIVE_NAME_DRIVE_FOLDER))) return NULL;
        if (flags & XX_ARCHIVE_NAME_DRIVE_FOLDER) drive = s[0];
        s += 2;
        if (*s == '/' || *s == '\\') ++s;
    }
    for (start = p = s;; ++p) {
        unsigned char c = (unsigned char)*p;
        if (c && c < 32 && !xx_extract_maps_names()) return NULL;
        /* DEL (0x7F) is a legal name byte on AmigaOS and in real LHA archives
         * ("FINE EMU\x7f1"); it is kept, percent-escaped below, instead of
         * making the whole member unextractable. */
        if (!c || c == '/' || c == '\\') {
            if (p - start == 2 && start[0] == '.' && start[1] == '.') return NULL;
            if (!c) break;
            start = p + 1;
        }
    }
    length = xx_rt_strlen(s);
    if (length > (SIZE_MAX - 4) / 12) return NULL;
    converted = (char *)xx_mem_alloc(length * 4 + 1);
    if (!converted) {
        if (out_of_memory) *out_of_memory = true;
        return NULL;
    }
    /* A valid UTF-8 string wins over a historical single-byte fallback. */
    if (utf8 && xx_codepage_to_utf8(utf8, (const unsigned char *)s, length, (unsigned char *)converted, length * 4, &used, &written) == XX_CODEPAGE_OK) {
        converted[written] = 0;
    } else if (cp && xx_codepage_to_utf8(cp, (const unsigned char *)s, length, (unsigned char *)converted, length * 4, &used, &written) == XX_CODEPAGE_OK) {
        converted[written] = 0;
    } else {
        /* Unknown/undefined historical bytes remain distinguishable. */
        xx_rt_memcpy(converted, s, length + 1);
        converted_valid = false;
    }
    s = converted;
    length = xx_rt_strlen(s);
    out = (char *)xx_mem_alloc(length * 3 + 4);
    if (!out) {
        if (out_of_memory) *out_of_memory = true;
        xx_mem_free(converted);
        return NULL;
    }
    if (drive) {
        out[at++] = drive;
        out[at++] = '_';
    }
    for (start = p = s;; ++p) {
        if (!*p || *p == '/' || *p == '\\') {
            size_t n = (size_t)(p - start), i;
            if (n && !(n == 1 && start[0] == '.')) {
                bool device = xx_archive_name_device(start, n);
                if (at) out[at++] = '/';
                for (i = 0; i < n; ++i) {
                    unsigned char c = (unsigned char)start[i];
                    bool escape = (!(flags & XX_ARCHIVE_NAME_NATIVE_TAR) && (c == '%' || c == '~')) || c == 127;
                    bool forbidden = c == ':' && (flags & XX_ARCHIVE_NAME_ESCAPE_COLON);
#ifdef _WIN32
                    forbidden = forbidden || c < 32 || c == ':' || c == '<' || c == '>' || c == '"' || c == '|' || c == '?' || c == '*';
                    escape = escape || ((c == '.' || c == ' ') && i + 1 == n) || (device && i == 0);
#else
                    (void)device;
#endif
                    if (forbidden) {
                        out[at++] = '_';
                        continue;
                    }
                    /* If neither codec accepted the name, escape high bytes. */
                    if (c >= 128 && !converted_valid) escape = true;
                    if (escape) {
                        out[at++] = '%';
                        out[at++] = hex[c >> 4];
                        out[at++] = hex[c & 15];
                    } else out[at++] = (char)c;
                }
            }
            if (!*p) break;
            start = p + 1;
        }
    }
    xx_mem_free(converted);
    out[at] = 0;
    if (!at) {
        xx_mem_free(out);
        return NULL;
    }
    return out;
}

static inline char *xx_archive_output_name(const char *raw, unsigned codepage, unsigned flags)
{
    return xx_archive_output_name_checked(raw, codepage, flags, NULL);
}

/* 1 when `other` equals the output path `name` or lies inside it, 0 when not,
 * -1 when there is no memory to compare them. */
static inline int xx_archive_output_match(const char *name, const char *other)
{
#if XX_ARCHIVE_OUTPUT_WIDE
    wchar_t *a = xx_str_utf8_to_unicode(name), *b = xx_str_utf8_to_unicode(other);
    int match = -1;
    if (a && b) {
        size_t n = xx_str_wlen(a), m = xx_str_wlen(b);
        match = n <= m && (!b[n] || b[n] == '/') && CompareStringOrdinal(a, (int)n, b, (int)n, TRUE) == CSTR_EQUAL ? 1 : 0;
    }
    xx_str_wfree(a);
    xx_str_wfree(b);
    return match;
#else
    size_t n = xx_rt_strlen(name), m = xx_rt_strlen(other);
    if (n > m || (other[n] && other[n] != '/')) return 0;
    return xx_rt_memcmp(name, other, n) ? 0 : 1;
#endif
}

static inline bool xx_archive_output_equal_prefix(const char *name, const char *other)
{
    return xx_archive_output_match(name, other) > 0;
}

/* Stable suffixes cannot collide with literal archive names: '~' was escaped
 * above. The whole leaf is renamed when it would also be a directory. */
static inline bool xx_archive_output_suffix(char **name, size_t index)
{
    char suffix[40], *next;
    xx_rt_snprintf(suffix, sizeof(suffix), "~xx-%08llu", (unsigned long long)index);
    next = xx_str_concat(*name, suffix);
    if (!next) return false;
    xx_mem_free(*name);
    *name = next;
    return true;
}

/* Output paths that clash.
 *
 * A member is written under its output path unless another member of the
 * archive has the same output path, or one that lies inside it (a file named
 * like a folder that another member is in); then the member gets the suffix
 * of xx_archive_output_suffix. Both tests are xx_archive_output_equal_prefix
 * (path, other member's path).
 *
 * XX_ARCHIVE_OUTPUT_SCAN asks that of every other member: a scan of the
 * archive per member, quadratic per archive. XX_ARCHIVE_OUTPUT_RESOLVE gives
 * the same answer from an index built once per archive, on its first use:
 * every member's output path in comparison form (UTF-16 under the Windows
 * rule), and the members sorted by path. The order compares paths component
 * by component ('/' separated; components as the rule compares them, a path
 * before every longer path that starts with its components). The paths equal
 * to a path P or lying inside it are then one run of the sorted members, the
 * run that starts where P would be inserted, so a lookup is a binary search
 * and an exact test of the first member of the run that is not the asking
 * member itself (at most two tests). O(n log n) per archive, O(log n) per
 * member, no recursion.
 *
 * The index belongs to the reader's per-archive state: an
 * xx_archive_output_index field, zero-initialised with the state and released
 * with xx_archive_output_index_free when the state is freed. It is rebuilt
 * when the member array, the member count or the name conversion differs from
 * the one it was built for. Memory: one key (pointer and length) and one
 * order slot per member, and each output path in comparison form, allocated
 * with xx_mem_* like the reader's member table and in proportion to it.
 *
 * When there is no memory for the index it is freed at once and stays FAILED:
 * an archive of at most XX_ARCHIVE_OUTPUT_SCAN_MAX members is then scanned
 * member by member as before, and a member of a larger archive fails (result
 * NULL). A scan that runs out of memory itself fails the member too. Nothing
 * is renamed, and no clash is missed, for want of memory. A stop request
 * during the build empties the index and fails the member; the index is built
 * again when next asked. */
#define XX_ARCHIVE_OUTPUT_SCAN_MAX 2048U

#if XX_ARCHIVE_OUTPUT_WIDE
typedef wchar_t xx_archive_output_char;
#else
typedef char xx_archive_output_char;
#endif

typedef struct xx_archive_output_key_s {
    xx_archive_output_char *text; /* NUL-terminated comparison form; NULL: the member has no output path */
    size_t length;                /* characters before the NUL, at most INT_MAX */
} xx_archive_output_key;

#define XX_ARCHIVE_OUTPUT_INDEX_EMPTY 0
#define XX_ARCHIVE_OUTPUT_INDEX_BUILDING 1
#define XX_ARCHIVE_OUTPUT_INDEX_READY 2
#define XX_ARCHIVE_OUTPUT_INDEX_FAILED 3

typedef struct xx_archive_output_index_s {
    const void *array;          /* the member array it describes */
    size_t count;               /* its member count */
    unsigned codepage, flags;   /* the conversion it was built with */
    int state;                  /* XX_ARCHIVE_OUTPUT_INDEX_* */
    xx_archive_output_key *keys; /* one per member */
    size_t *order;              /* the members that have an output path, in path order */
    size_t ordered;             /* entries of order */
    const xx_pd_struct *pd;     /* stop requests, while building only */
    unsigned compared;          /* comparisons of the sort, to poll pd now and then */
    bool stopped;               /* pd asked to stop during the sort */
} xx_archive_output_index;

static inline void xx_archive_output_index_release(xx_archive_output_index *index)
{
    size_t i;
    if (index->keys)
        for (i = 0; i < index->count; ++i) xx_mem_free(index->keys[i].text);
    xx_mem_free(index->keys);
    xx_mem_free(index->order);
    index->keys = NULL;
    index->order = NULL;
    index->ordered = 0;
    index->pd = NULL;
}

static inline void xx_archive_output_index_free(xx_archive_output_index *index)
{
    if (!index) return;
    xx_archive_output_index_release(index);
    xx_rt_memset(index, 0, sizeof(*index));
}

/* No memory for the index: it keeps none, and is not tried again for the
 * same archive. */
static inline void xx_archive_output_index_fail(xx_archive_output_index *index)
{
    xx_archive_output_index_release(index);
    index->state = XX_ARCHIVE_OUTPUT_INDEX_FAILED;
}

/* Order of two path components. */
static inline int xx_archive_output_compare_part(const xx_archive_output_char *a, size_t an, const xx_archive_output_char *b, size_t bn)
{
#if XX_ARCHIVE_OUTPUT_WIDE
    int order = CompareStringOrdinal(a, (int)an, b, (int)bn, TRUE);
    return order == CSTR_LESS_THAN ? -1 : (order == CSTR_GREATER_THAN ? 1 : 0);
#else
    size_t i, n = an < bn ? an : bn;
    for (i = 0; i < n; ++i)
        if (a[i] != b[i]) return (unsigned char)a[i] < (unsigned char)b[i] ? -1 : 1;
    return an < bn ? -1 : (an > bn ? 1 : 0);
#endif
}

/* Order of two paths, component by component. */
static inline int xx_archive_output_compare_path(const xx_archive_output_char *a, size_t an, const xx_archive_output_char *b, size_t bn)
{
    size_t i = 0, j = 0;
    for (;;) {
        size_t ie = i, je = j;
        int order;
        while (ie < an && a[ie] != '/') ++ie;
        while (je < bn && b[je] != '/') ++je;
        order = xx_archive_output_compare_part(a + i, ie - i, b + j, je - j);
        if (order) return order;
        if (ie == an) return je == bn ? 0 : -1;
        if (je == bn) return 1;
        i = ie + 1;
        j = je + 1;
    }
}

/* xx_archive_output_equal_prefix(name, other) on comparison forms. */
static inline bool xx_archive_output_key_prefix(const xx_archive_output_char *name, size_t n, const xx_archive_output_key *other)
{
    if (n > other->length || (other->text[n] && other->text[n] != '/')) return false;
#if XX_ARCHIVE_OUTPUT_WIDE
    return CompareStringOrdinal(name, (int)n, other->text, (int)n, TRUE) == CSTR_EQUAL;
#else
    return !xx_rt_memcmp(name, other->text, n);
#endif
}

/* The comparison form of an output path; takes `name`. False when there is
 * no memory for it (or it is too long to compare). */
static inline bool xx_archive_output_make_key(char *name, xx_archive_output_key *key)
{
    key->text = NULL;
    key->length = 0;
    if (!name) return true;
#if XX_ARCHIVE_OUTPUT_WIDE
    key->text = xx_str_utf8_to_unicode(name);
    xx_mem_free(name);
    if (!key->text) return false;
    key->length = xx_str_wlen(key->text);
#else
    key->text = name;
    key->length = xx_rt_strlen(name);
#endif
    if (key->length > (size_t)INT_MAX) {
        xx_mem_free(key->text);
        key->text = NULL;
        key->length = 0;
        return false;
    }
    return true;
}

static inline int xx_archive_output_index_order(const void *left, const void *right, void *context)
{
    xx_archive_output_index *index = (xx_archive_output_index *)context;
    size_t a, b;
    int order;
    /* The sort cannot be left early: after a stop request every comparison
     * returns at once, and the order is thrown away. */
    if (index->stopped) return 0;
    if (!(++index->compared & 4095U) && xx_pd_is_stopped(index->pd)) {
        index->stopped = true;
        return 0;
    }
    xx_rt_memcpy(&a, left, sizeof(a));
    xx_rt_memcpy(&b, right, sizeof(b));
    order = xx_archive_output_compare_path(index->keys[a].text, index->keys[a].length, index->keys[b].text, index->keys[b].length);
    if (order) return order;
    return a < b ? -1 : (a > b ? 1 : 0);
}

/* True when the index has to be (re)built for this archive; it is then empty
 * and ready for xx_archive_output_index_add. False when it was already built
 * or already failed for the same array, count and conversion. `pd` (may be
 * NULL) is polled until xx_archive_output_index_finish. */
static inline bool xx_archive_output_index_begin(xx_archive_output_index *index, const void *array, size_t count, unsigned codepage, unsigned flags,
                                                 const xx_pd_struct *pd)
{
    if (index->state != XX_ARCHIVE_OUTPUT_INDEX_EMPTY && index->array == array && index->count == count && index->codepage == codepage && index->flags == flags)
        return false;
    xx_archive_output_index_free(index);
    index->array = array;
    index->count = count;
    index->codepage = codepage;
    index->flags = flags;
    if (count && count <= SIZE_MAX / sizeof(*index->keys) && count <= SIZE_MAX / sizeof(*index->order)) {
        index->keys = (xx_archive_output_key *)xx_mem_calloc(count, sizeof(*index->keys));
        index->order = (size_t *)xx_mem_alloc(count * sizeof(*index->order));
    }
    if (!index->keys || !index->order) {
        xx_archive_output_index_fail(index);
        return false;
    }
    index->pd = pd;
    index->state = XX_ARCHIVE_OUTPUT_INDEX_BUILDING;
    return true;
}

/* True while the index takes members. A stop request empties it. */
static inline bool xx_archive_output_index_building(xx_archive_output_index *index)
{
    if (index->state != XX_ARCHIVE_OUTPUT_INDEX_BUILDING) return false;
    if (!xx_pd_is_stopped(index->pd)) return true;
    xx_archive_output_index_free(index);
    return false;
}

/* Member `member`'s output path (NULL: it has none); takes `name`.
 * `out_of_memory`: there was no memory to work it out. */
static inline void xx_archive_output_index_add(xx_archive_output_index *index, size_t member, char *name, bool out_of_memory)
{
    if (index->state != XX_ARCHIVE_OUTPUT_INDEX_BUILDING || member >= index->count) {
        xx_mem_free(name);
        return;
    }
    if (out_of_memory || !xx_archive_output_make_key(name, &index->keys[member])) xx_archive_output_index_fail(index);
}

/* The same for a path that is already in output form; it is copied. */
static inline void xx_archive_output_index_add_copy(xx_archive_output_index *index, size_t member, const char *name)
{
    char *copy = name ? xx_str_dup(name) : NULL;
    xx_archive_output_index_add(index, member, copy, name && !copy);
}

static inline void xx_archive_output_index_finish(xx_archive_output_index *index)
{
    size_t i;
    if (!xx_archive_output_index_building(index)) return;
    index->ordered = 0;
    for (i = 0; i < index->count; ++i)
        if (index->keys[i].text) index->order[index->ordered++] = i;
    xx_sort_context(index->order, index->ordered, sizeof(*index->order), xx_archive_output_index_order, index);
    if (index->stopped) {
        xx_archive_output_index_free(index);
        return;
    }
    index->pd = NULL;
    index->state = XX_ARCHIVE_OUTPUT_INDEX_READY;
}

/* Whether a member the index gave no answer for may be scanned for: not in a
 * large archive, and not after a stop request. */
static inline bool xx_archive_output_index_may_scan(const xx_archive_output_index *index)
{
    return index->state != XX_ARCHIVE_OUTPUT_INDEX_EMPTY && index->count <= XX_ARCHIVE_OUTPUT_SCAN_MAX;
}

/* 1 when a member other than `self` has an output path equal to `name` or
 * lying inside it, 0 when none has, -1 when there is no index to ask (or no
 * memory for the question). */
static inline int xx_archive_output_index_lookup(const xx_archive_output_index *index, const char *name, size_t self)
{
    size_t low = 0, high, i, length;
    int hit = 0;
#if XX_ARCHIVE_OUTPUT_WIDE
    wchar_t *text;
#else
    const char *text;
#endif
    if (!index || index->state != XX_ARCHIVE_OUTPUT_INDEX_READY || !name) return -1;
#if XX_ARCHIVE_OUTPUT_WIDE
    text = xx_str_utf8_to_unicode(name);
    if (!text) return -1;
    length = xx_str_wlen(text);
#else
    text = name;
    length = xx_rt_strlen(name);
#endif
    if (length > (size_t)INT_MAX) hit = -1;
    high = hit < 0 ? 0 : index->ordered;
    while (low < high) {
        size_t middle = low + (high - low) / 2U;
        const xx_archive_output_key *other = &index->keys[index->order[middle]];
        if (xx_archive_output_compare_path(other->text, other->length, text, length) < 0) low = middle + 1U;
        else high = middle;
    }
    /* The run of paths equal to `name` or inside it starts at `low`; the
     * asking member can be its first entry, never two of them. */
    for (i = low; hit == 0 && i < index->ordered && i < low + 2U; ++i) {
        if (index->order[i] == self) continue;
        hit = xx_archive_output_key_prefix(text, length, &index->keys[index->order[i]]) ? 1 : 0;
        break;
    }
#if XX_ARCHIVE_OUTPUT_WIDE
    xx_str_wfree(text);
#endif
    return hit;
}

/* The exact rule, one member against every other: the reference the index
 * is checked against, and its fallback when it cannot be built. `hit` (int):
 * 1 a clash, 0 none, -1 none found but some member could not be compared for
 * want of memory. */
#define XX_ARCHIVE_OUTPUT_SCAN(hit, result, array, count, index, field, cp, flags)                                    \
    do {                                                                                                              \
        const size_t xx_onscount = (count), xx_onsself = (index);                                                     \
        const unsigned xx_onscp = (cp), xx_onsflags = (flags);                                                        \
        size_t xx_oni;                                                                                                \
        (hit) = 0;                                                                                                    \
        for (xx_oni = 0; (hit) <= 0 && (result) && xx_oni < xx_onscount; ++xx_oni) {                                  \
            bool xx_onsmemory;                                                                                        \
            char *xx_onother;                                                                                         \
            int xx_onsame;                                                                                            \
            if (xx_oni == xx_onsself) continue;                                                                       \
            xx_onother = xx_archive_output_name_checked((array)[xx_oni].field, xx_onscp, xx_onsflags, &xx_onsmemory); \
            xx_onsame = xx_onsmemory ? -1 : (xx_onother ? xx_archive_output_match((result), xx_onother) : 0);         \
            if (xx_onsame) (hit) = xx_onsame;                                                                         \
            xx_mem_free(xx_onother);                                                                                  \
        }                                                                                                             \
    } while (0)

/* `result` is member `index`'s output path (xx_mem_alloc, may be NULL); it
 * gets its suffix when it clashes, and becomes NULL when that cannot be
 * worked out: no memory, or a stop request of `pd` (may be NULL) during the
 * build. `outindex` is the reader's xx_archive_output_index for this archive;
 * `array`/`count` its members, whose `field` names are converted with `cp`
 * and `flags`. `result` and `array` are used more than once. */
#define XX_ARCHIVE_OUTPUT_RESOLVE(result, outindex, array, count, index, field, cp, flags, pd)                                  \
    do {                                                                                                                        \
        if (result) {                                                                                                           \
            xx_archive_output_index *xx_onx = (outindex);                                                                       \
            const size_t xx_oncount = (count), xx_onself = (index);                                                             \
            const unsigned xx_oncp = (cp), xx_onflags = (flags);                                                                \
            size_t xx_onj;                                                                                                      \
            int xx_onhit;                                                                                                       \
            if (xx_archive_output_index_begin(xx_onx, (array), xx_oncount, xx_oncp, xx_onflags, (pd))) {                        \
                for (xx_onj = 0; xx_onj < xx_oncount && xx_archive_output_index_building(xx_onx); ++xx_onj) {                   \
                    bool xx_onmemory;                                                                                           \
                    char *xx_onname = xx_archive_output_name_checked((array)[xx_onj].field, xx_oncp, xx_onflags, &xx_onmemory); \
                    xx_archive_output_index_add(xx_onx, xx_onj, xx_onname, xx_onmemory);                                        \
                }                                                                                                               \
                xx_archive_output_index_finish(xx_onx);                                                                         \
            }                                                                                                                   \
            xx_onhit = xx_archive_output_index_lookup(xx_onx, (result), xx_onself);                                             \
            if (xx_onhit < 0 && xx_archive_output_index_may_scan(xx_onx))                                                       \
                XX_ARCHIVE_OUTPUT_SCAN(xx_onhit, result, array, xx_oncount, xx_onself, field, xx_oncp, xx_onflags);             \
            if (xx_onhit < 0 || (xx_onhit > 0 && !xx_archive_output_suffix(&(result), xx_onself))) {                            \
                xx_mem_free(result);                                                                                            \
                (result) = NULL;                                                                                                \
            }                                                                                                                   \
        }                                                                                                                       \
    } while (0)

#endif
