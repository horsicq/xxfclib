/* Copyright (c) 2026 hors<horsicq@gmail.com>. SPDX-License-Identifier: MIT */
#ifndef XX_ARCHIVE_UNIQUE_NAMES_H
#define XX_ARCHIVE_UNIQUE_NAMES_H

/* Output names for members that share a name.
 *
 * Some containers hold two members under one name, or under names that
 * differ only by letter case (a TR-DOS catalogue with "demoDUNE" next to
 * "DEMODUNE", an install disk with two README files). Written as stored, the
 * later member replaces the earlier one and the extraction reports success
 * with a file missing.
 *
 * The rule is the reference extractor's (XBinary::unpackToFolder and
 * _unpAppendDuplicateSuffix). Members are taken in archive order and the
 * first one keeps its name. A later member whose whole relative path equals
 * a path that is already in use gets "_<n>" put in front of the last dot of
 * its leaf name - at the end when the leaf has no dot or only a leading one -
 * with the smallest n >= 2 that gives a free path:
 *
 *     README, README        ->  README, README_2
 *     MAXIMIZE.EXE (twice)  ->  MAXIMIZE.EXE, MAXIMIZE_2.EXE
 *     dir/a.tar.gz (twice)  ->  dir/a.tar.gz, dir/a.tar_2.gz
 *     .profile (twice)      ->  .profile, .profile_2
 *
 * A name given out this way is in use from then on, so a stored "A_2.TXT"
 * that follows two "A.TXT" becomes "A_2_2.TXT".
 *
 * Comparison: the whole path, ASCII letters without regard to case, '\\'
 * equal to '/'. Bytes of 0x80 and above are compared as they are: two names
 * that differ only by the case of a non-ASCII letter are not seen as equal.
 * Only whole paths are compared: a file named like a folder that another
 * member lies in is not handled here.
 *
 * Cost: one heapsort of the member indices and a binary search per lookup,
 * O(n log n) comparisons whatever the names are, and 32 bytes per member (on
 * a 64-bit host) for the duration of the call. No recursion.
 *
 * Why no growing set of used names is needed. A generated name can only be
 * equal to a stored name, never to another generated one: the "_<n>" in
 * front of the last dot gives back the name it was made from and n, and n
 * only grows per name. So "is this path in use" is answered by the sorted
 * stored names alone: the path is in use when a member in front of the
 * current one has it stored, or when it was handed to a renamed member (the
 * `taken` mark on the stored name's first member). The same argument bounds
 * the search for n: each stored name can refuse one candidate at most. */

#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/sort/xx_sort.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* "_" and the decimal digits of a size_t. */
#define XX_ARCHIVE_UNIQUE_SUFFIX_MAX 24U

typedef struct xx_archive_unique_state {
    char *renamed; /* the member's new name; NULL while it keeps the stored one */
    size_t next;   /* first member of a name: the next n to try, 0 before any */
    bool taken;    /* first member of a name: the name went to a renamed member */
} xx_archive_unique_state;

typedef struct xx_archive_unique_view {
    const unsigned char *items; /* the caller's member array */
    size_t stride;              /* size of one member */
    size_t name_offset;         /* offset of its `char *` name */
} xx_archive_unique_view;

static inline char *xx_archive_unique_name_at(const xx_archive_unique_view *view, size_t index)
{
    char *name;
    xx_rt_memcpy(&name, view->items + index * view->stride + view->name_offset, sizeof(name));
    return name;
}

static inline unsigned char xx_archive_unique_fold(unsigned char c)
{
    if (c >= 'A' && c <= 'Z') return (unsigned char)(c - 'A' + 'a');
    return c == '\\' ? (unsigned char)'/' : c;
}

static inline int xx_archive_unique_compare(const char *left, const char *right)
{
    for (;; ++left, ++right) {
        unsigned char a = xx_archive_unique_fold((unsigned char)*left);
        unsigned char b = xx_archive_unique_fold((unsigned char)*right);
        if (a != b) return a < b ? -1 : 1;
        if (!a) return 0;
    }
}

/* Sort order: folded name, then archive position, so the first index of a
 * run of equal names is the first member that has the name. */
static inline int xx_archive_unique_order(const void *left, const void *right, void *context)
{
    const xx_archive_unique_view *view = (const xx_archive_unique_view *)context;
    size_t a, b;
    int order;
    xx_rt_memcpy(&a, left, sizeof(a));
    xx_rt_memcpy(&b, right, sizeof(b));
    order = xx_archive_unique_compare(xx_archive_unique_name_at(view, a), xx_archive_unique_name_at(view, b));
    if (order != 0) return order;
    return a < b ? -1 : (a > b ? 1 : 0);
}

/* The first member that has `name` stored, or `count` when none has. */
static inline size_t xx_archive_unique_first(const xx_archive_unique_view *view, const size_t *order, size_t count, const char *name)
{
    size_t low = 0U, high = count;
    while (low < high) {
        size_t middle = low + (high - low) / 2U;
        if (xx_archive_unique_compare(xx_archive_unique_name_at(view, order[middle]), name) < 0) low = middle + 1U;
        else high = middle;
    }
    if (low < count && xx_archive_unique_compare(xx_archive_unique_name_at(view, order[low]), name) == 0) return order[low];
    return count;
}

/* `name` with "_<n>" in front of the last dot of its leaf, or at the end. */
static inline char *xx_archive_unique_candidate(const char *name, size_t n)
{
    char digits[XX_ARCHIVE_UNIQUE_SUFFIX_MAX];
    size_t length = xx_rt_strlen(name), leaf = 0U, dot, used = 0U, at, i;
    char *result;

    for (i = 0U; i < length; ++i)
        if (name[i] == '/' || name[i] == '\\') leaf = i + 1U;
    dot = length;
    for (i = length; i > leaf + 1U; --i)
        if (name[i - 1U] == '.') {
            dot = i - 1U;
            break;
        }
    do {
        digits[used++] = (char)('0' + (int)(n % 10U));
        n /= 10U;
    } while (n != 0U && used < sizeof(digits));
    if (length > SIZE_MAX - used - 2U) return NULL;
    result = (char *)xx_mem_alloc(length + used + 2U);
    if (!result) return NULL;
    xx_rt_memcpy(result, name, dot);
    at = dot;
    result[at++] = '_';
    while (used != 0U) result[at++] = digits[--used];
    xx_rt_memcpy(result + at, name + dot, length - dot);
    result[at + (length - dot)] = 0;
    return result;
}

/* Give every member of `items` a path of its own. `items` is an array of
 * `count` structures of `stride` bytes; each holds, `name_offset` bytes in,
 * a `char *` name that is not NULL and was allocated with xx_mem_alloc or
 * xx_str_dup. A member that has to be renamed gets a new allocation and its
 * stored name is freed. Returns false when memory runs out or a name is
 * NULL; no name has changed then. */
static inline bool xx_archive_unique_names(void *items, size_t count, size_t stride, size_t name_offset)
{
    xx_archive_unique_view view;
    xx_archive_unique_state *state = NULL;
    size_t *order = NULL;
    size_t i;
    bool ok = false;

    if (count < 2U) return true;
    if (!items || stride < sizeof(char *) || name_offset > stride - sizeof(char *)) return false;
    if (count > SIZE_MAX / sizeof(*state) || count > SIZE_MAX / sizeof(*order) || count > SIZE_MAX / stride) return false;
    view.items = (const unsigned char *)items;
    view.stride = stride;
    view.name_offset = name_offset;
    for (i = 0U; i < count; ++i)
        if (!xx_archive_unique_name_at(&view, i)) return false;

    order = (size_t *)xx_mem_alloc(count * sizeof(*order));
    state = (xx_archive_unique_state *)xx_mem_calloc(count, sizeof(*state));
    if (!order || !state) goto done;
    for (i = 0U; i < count; ++i) order[i] = i;
    xx_sort_context(order, count, sizeof(*order), xx_archive_unique_order, &view);

    for (i = 0U; i < count; ++i) {
        const char *name = xx_archive_unique_name_at(&view, i);
        size_t first = xx_archive_unique_first(&view, order, count, name);
        char *candidate;
        size_t n;

        if (first >= count) goto done; /* cannot happen: member i has the name */
        if (first == i && !state[i].taken) continue;
        n = state[first].next ? state[first].next : 2U;
        for (;;) {
            size_t owner;
            candidate = xx_archive_unique_candidate(name, n);
            if (!candidate) goto done;
            owner = xx_archive_unique_first(&view, order, count, candidate);
            if (owner >= count) break;
            if (owner > i && !state[owner].taken) {
                /* Stored further on: this member is first, that one will move. */
                state[owner].taken = true;
                break;
            }
            xx_mem_free(candidate);
            ++n;
        }
        state[first].next = n + 1U;
        state[i].renamed = candidate;
    }

    /* Nothing can fail from here on: publish the new names. */
    for (i = 0U; i < count; ++i) {
        if (state[i].renamed) {
            unsigned char *slot = (unsigned char *)items + i * stride + name_offset;
            xx_mem_free(xx_archive_unique_name_at(&view, i));
            xx_rt_memcpy(slot, &state[i].renamed, sizeof(char *));
            state[i].renamed = NULL;
        }
    }
    ok = true;

done:
    if (state)
        for (i = 0U; i < count; ++i) xx_mem_free(state[i].renamed);
    xx_mem_free(state);
    xx_mem_free(order);
    return ok;
}

#endif /* XX_ARCHIVE_UNIQUE_NAMES_H */
