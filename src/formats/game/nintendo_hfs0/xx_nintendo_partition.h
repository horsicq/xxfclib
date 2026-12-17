/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * Bounded PFS0 and HFS0 tables; offsets are relative to the data area.
 * Layout: https://github.com/SciresM/hactool/blob/master/hfs0.h
 */
#ifndef XX_NINTENDO_PARTITION_H
#define XX_NINTENDO_PARTITION_H

#include "../../xx_archive_name_policy.h"
#include "../../xx_payload_members.h"
#include "xxfclib/algo/sha/xx_sha.h"
#include "xxfclib/data/xx_data.h"
#include <stdlib.h>

typedef struct nx_partition_entry {
    uint64_t offset, size;
    uint32_t hashed_size;
    uint8_t hash[XX_SHA256_DIGEST_SIZE];
    const char *name;
    char fallback[32];
} nx_partition_entry;

typedef struct nx_partition {
    nx_partition_entry *entries;
    char *strings;
    uint32_t count;
    uint64_t header_size, end;
} nx_partition;

static inline void nx_partition_clear(nx_partition *p)
{
    xx_mem_free(p->entries);
    xx_mem_free(p->strings);
    xx_mem_zero(p, sizeof(*p));
}

/* Preserve portable leaf names. The reserved '~' keeps generated names
 * separate from stored names; the original formats contain no path tree. */
static inline bool nx_partition_name_safe(const char *name)
{
    size_t i;
    for (i = 0; i < 255U && name[i]; ++i) {
        unsigned char c = (unsigned char)name[i];
        if (c < 32U || c >= 127U || c == '/' || c == '\\' || c == ':' || c == '<' || c == '>' || c == '"' ||
            c == '|' || c == '?' || c == '*' || c == '~') return false;
    }
    return i && !name[i] && name[i - 1U] != '.' && name[i - 1U] != ' ' && !xx_archive_reserved_component_legacy(name, i);
}

static inline unsigned nx_partition_fold(unsigned char c)
{
    return c >= 'A' && c <= 'Z' ? (unsigned)c + ('a' - 'A') : c;
}

static inline int nx_partition_name_compare(const void *a, const void *b)
{
    const nx_partition_entry *const *left = (const nx_partition_entry *const *)a;
    const nx_partition_entry *const *right = (const nx_partition_entry *const *)b;
    const unsigned char *l = (const unsigned char *)(*left)->name, *r = (const unsigned char *)(*right)->name;
    while (*l && nx_partition_fold(*l) == nx_partition_fold(*r)) { ++l; ++r; }
    return (int)nx_partition_fold(*l) - (int)nx_partition_fold(*r);
}

static inline int nx_partition_extent_compare(const void *a, const void *b)
{
    const nx_partition_entry *const *left = (const nx_partition_entry *const *)a;
    const nx_partition_entry *const *right = (const nx_partition_entry *const *)b;
    return (*left)->offset > (*right)->offset ? 1 : (*left)->offset < (*right)->offset ? -1 : 0;
}

static inline bool nx_partition_load(Abstractformat *f, nx_partition *p, uint64_t start, uint64_t limit, bool hashed,
                                     uint32_t max_entries, xx_pd_struct *pd)
{
    uint8_t header[16], raw[64];
    uint32_t string_size, i;
    uint64_t stride = hashed ? 64U : 24U, table_size, data, end;
    size_t terminated;
    int64_t available = pm_available(f);
    nx_partition_entry **order = NULL;
    bool ok = false;

    if (available < 0 || limit > (uint64_t)available || start > limit || limit - start < sizeof(header) ||
        !pm_read(f, (int64_t)start, header, sizeof(header)) || xx_rt_memcmp(header, hashed ? "HFS0" : "PFS0", 4U) ||
        xx_data_get_le32(header + 12U)) return false;
    p->count = xx_data_get_le32(header + 4U);
    string_size = xx_data_get_le32(header + 8U);
    if (p->count > max_entries || string_size > 16U * 1024U * 1024U || (p->count && !string_size)) return false;
    table_size = sizeof(header) + stride * p->count;
    p->header_size = table_size + string_size;
    if (p->header_size > limit - start) return false;
    data = start + p->header_size;
    p->end = data;
    if (!p->count) return true;

    p->strings = (char *)xx_mem_alloc(string_size);
    p->entries = (nx_partition_entry *)xx_mem_alloc(p->count * sizeof(*p->entries));
    order = (nx_partition_entry **)xx_mem_alloc(p->count * sizeof(*order));
    if (!p->strings || !p->entries || !order || !pm_read(f, (int64_t)(start + table_size), p->strings, string_size)) goto done;
    terminated = string_size;
    while (terminated && p->strings[terminated - 1U]) --terminated;
    for (i = 0; i < p->count; ++i) {
        nx_partition_entry *e = &p->entries[i];
        uint64_t offset;
        uint32_t name_offset;
        if ((pd && xx_pd_is_stopped(pd)) || !pm_read(f, (int64_t)(start + sizeof(header) + stride * i), raw, (size_t)stride)) goto done;
        offset = xx_data_get_le64(raw);
        e->size = xx_data_get_le64(raw + 8U);
        name_offset = xx_data_get_le32(raw + 16U);
        if (name_offset >= terminated || offset > limit - data || e->size > limit - data - offset) goto done;
        e->offset = data + offset;
        e->hashed_size = xx_data_get_le32(raw + 20U);
        if (hashed) {
            if (e->hashed_size > e->size || xx_data_get_le64(raw + 24U)) goto done;
            xx_rt_memcpy(e->hash, raw + 32U, sizeof(e->hash));
        } else if (e->hashed_size) goto done;
        (void)xx_rt_snprintf(e->fallback, sizeof(e->fallback), "~xx-%08u.bin", (unsigned)i);
        e->name = p->strings + name_offset;
        if (!nx_partition_name_safe(e->name)) e->name = e->fallback;
        order[i] = e;
        if (e->offset + e->size > p->end) p->end = e->offset + e->size;
    }

    /* Reject overlapping payloads (empty entries need no extent); preserve
     * table order while checking ranges and case-insensitive name collisions. */
    qsort(order, p->count, sizeof(*order), nx_partition_extent_compare);
    end = data;
    for (i = 0; i < p->count; ++i) {
        const nx_partition_entry *e = order[i];
        if (!e->size) continue;
        if (e->offset < end) goto done;
        end = e->offset + e->size;
    }
    qsort(order, p->count, sizeof(*order), nx_partition_name_compare);
    for (i = 0; i < p->count;) {
        uint32_t j = i + 1U;
        while (j < p->count && nx_partition_name_compare(&order[i], &order[j]) == 0) ++j;
        if (j > i + 1U)
            for (; i < j; ++i) order[i]->name = order[i]->fallback;
        i = j;
    }
    ok = true;
done:
    xx_mem_free(order);
    if (!ok) nx_partition_clear(p);
    return ok;
}

static inline bool nx_partition_has_hash(const uint8_t hash[XX_SHA256_DIGEST_SIZE])
{
    size_t i;
    for (i = 0; i < XX_SHA256_DIGEST_SIZE; ++i) if (hash[i]) return true;
    return false;
}

static inline bool nx_partition_verify(Abstractformat *f, const nx_partition_entry *e, xx_pd_struct *pd)
{
    uint8_t digest[XX_SHA256_DIGEST_SIZE];
    if (!e->hashed_size && !nx_partition_has_hash(e->hash)) return true;
    return xx_sha256_device(f->device, f->base_address + (int64_t)e->offset, e->hashed_size, digest, sizeof(digest), pd) &&
           !xx_mem_compare(digest, e->hash, sizeof(digest));
}

static inline bool nx_partition_add(Abstractformat *f, pm_stream *s, const nx_partition_entry *e, const char *parent, bool directory)
{
    pm_member *member;
    if (!pm_add(f, s, e->name, (int64_t)e->offset, directory ? 0 : (int64_t)e->size)) return false;
    member = &s->items[s->count - 1U];
    member->directory = directory;
    member->display_name = parent ? xx_str_concat3(parent, "/", e->name) : xx_str_dup(e->name);
    return member->display_name != NULL;
}

#endif
