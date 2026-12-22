/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * Shared bookkeeping of the native tree-walking filesystem listers (F2FS,
 * JFS): a breadth-first directory queue instead of recursion, a set of the
 * directory inodes already listed (a directory reached twice is a loop), a
 * per-directory entry arena, name checks and the retained-memory budget.
 * Damage policy: an entry whose own metadata is damaged (unreadable inode,
 * bad extent, broken directory block) is still listed, but reading it fails,
 * so TEST and extraction report exactly that entry; the rest of the tree
 * stays readable. A file larger than the whole volume (possible only as a
 * sparse file, or with a damaged size field) is listed the same way and not
 * extracted. Running out of memory or of the read budget, a stop request and
 * damage to the volume structures or the root directory fail the whole
 * listing (`fatal`).
 * Limits: the budget (256 MiB, or the memory-limit option when lower) is
 * charged with what this code keeps: names, extent maps (trimmed to their
 * extent count; a file in one piece needs none), the directory queue, the
 * visited set and the entry arena. The member array itself belongs to the
 * shared stream and is bounded by its own cap of 1,000,000 members, so it is
 * not charged. When the budget or that cap is reached the walk stops
 * (`fatal` with `truncated`) and the listing made so far is returned with an
 * INCOMPLETE note in volume-info.txt. */
/* The stream holds 1,000,000 members; one is kept for volume-info.txt. (Macros so that a test build can lower them.) */
#ifndef VW_MEMBER_CAP
#define VW_MEMBER_CAP 999999U
#endif
#ifndef VW_BUDGET_BYTES
#define VW_BUDGET_BYTES (UINT64_C(256) * 1024U * 1024U)
#endif
typedef struct vw_dir {
    uint64_t ino;
    char *path;    /* "" for the root directory */
    size_t member; /* the directory's member in the stream, SIZE_MAX for the root */
} vw_dir;
typedef struct vw_walk {
    Abstractformat *format;
    pm_stream *stream;
    xx_pd_struct *pd;
    uint64_t budget, retained;
    vw_dir *dirs;
    size_t dir_count, dir_capacity, dir_next;
    uint64_t *seen; /* open addressing, key = inode + 1, 0 = free */
    size_t seen_count, seen_capacity;
    uint8_t *entries; /* [inode u64][length u16][name bytes] ... of the directory being read */
    size_t entries_size, entries_capacity;
    uint64_t omitted_names, omitted_special, omitted_unsupported, omitted_oversize, damaged;
    bool fatal, truncated;
    char path[4352];
} vw_walk;

static void vw_init(vw_walk *w, Abstractformat *f, pm_stream *s, xx_pd_struct *pd)
{
    const xx_var *limit;
    xx_mem_zero(w, sizeof(*w));
    w->format = f;
    w->stream = s;
    w->pd = pd;
    w->budget = VW_BUDGET_BYTES;
    limit = xx_format_resolve_extra_parameter(f, ((xx_volume *)f)->parse_options, XX_META_ID_OPT_MEMORY_LIMIT);
    if (limit && xx_var_get_u64(limit) < w->budget) w->budget = xx_var_get_u64(limit);
}

static void vw_free(vw_walk *w)
{
    for (size_t i = 0; i < w->dir_count; ++i) xx_str_free(w->dirs[i].path);
    xx_mem_free(w->dirs);
    xx_mem_free(w->seen);
    xx_mem_free(w->entries);
    w->dirs = NULL;
    w->seen = NULL;
    w->entries = NULL;
    w->dir_count = w->dir_capacity = w->seen_count = w->seen_capacity = w->entries_size = w->entries_capacity = 0;
}

static bool vw_charge(vw_walk *w, uint64_t bytes)
{
    if (w->retained > w->budget || bytes > w->budget - w->retained) {
        w->fatal = w->truncated = true;
        return false;
    }
    w->retained += bytes;
    return true;
}

/* Returns false when out of memory; *added is false when the inode was already there. */
static bool vw_seen_add(vw_walk *w, uint64_t ino, bool *added)
{
    uint64_t key = ino + 1U;
    size_t slot;
    *added = false;
    if (!key) return true;
    if ((w->seen_count + 1U) * 2U > w->seen_capacity) {
        size_t capacity = w->seen_capacity ? w->seen_capacity * 2U : 256U;
        uint64_t *table;
        if (capacity > (size_t)1 << 26u || !vw_charge(w, (uint64_t)(capacity - w->seen_capacity) * sizeof(*table))) {
            w->fatal = true;
            return false;
        }
        table = (uint64_t *)xx_mem_alloc(capacity * sizeof(*table));
        if (!table) {
            w->fatal = true;
            return false;
        }
        xx_mem_zero(table, capacity * sizeof(*table));
        for (size_t i = 0; i < w->seen_capacity; ++i) {
            if (!w->seen[i]) continue;
            slot = (size_t)((w->seen[i] * UINT64_C(0x9E3779B97F4A7C15)) >> 32u) & (capacity - 1U);
            while (table[slot]) slot = (slot + 1U) & (capacity - 1U);
            table[slot] = w->seen[i];
        }
        xx_mem_free(w->seen);
        w->seen = table;
        w->seen_capacity = capacity;
    }
    slot = (size_t)((key * UINT64_C(0x9E3779B97F4A7C15)) >> 32u) & (w->seen_capacity - 1U);
    while (w->seen[slot]) {
        if (w->seen[slot] == key) return true;
        slot = (slot + 1U) & (w->seen_capacity - 1U);
    }
    w->seen[slot] = key;
    ++w->seen_count;
    *added = true;
    return true;
}

static bool vw_is_dots(const uint8_t *name, size_t size)
{
    return (size == 1U && name[0] == '.') || (size == 2U && name[0] == '.' && name[1] == '.');
}

/* Remember one entry of the directory being read ("." and ".." are dropped). */
static bool vw_entry_add(vw_walk *w, uint64_t ino, const uint8_t *name, size_t size)
{
    size_t need = 10U + size;
    if (!size || size > 0xffffU) {
        ++w->omitted_names;
        return true;
    }
    if (vw_is_dots(name, size)) return true;
    if (need > w->entries_capacity - w->entries_size) {
        size_t capacity = w->entries_capacity ? w->entries_capacity : 4096U;
        uint8_t *next;
        while (capacity - w->entries_size < need) {
            if (capacity > (size_t)1 << 29u) {
                w->fatal = true;
                return false;
            }
            capacity *= 2U;
        }
        if (!vw_charge(w, capacity - w->entries_capacity)) return false;
        next = (uint8_t *)xx_mem_realloc(w->entries, capacity);
        if (!next) {
            w->fatal = true;
            return false;
        }
        w->entries = next;
        w->entries_capacity = capacity;
    }
    xx_rt_memcpy(w->entries + w->entries_size, &ino, 8);
    w->entries[w->entries_size + 8U] = (uint8_t)(size & 255U);
    w->entries[w->entries_size + 9U] = (uint8_t)(size >> 8u);
    xx_rt_memcpy(w->entries + w->entries_size + 10U, name, size);
    w->entries_size += need;
    return true;
}

/* Next remembered entry; *cursor starts at 0. */
static bool vw_entry_next(const vw_walk *w, size_t *cursor, uint64_t *ino, const uint8_t **name, size_t *size)
{
    if (*cursor >= w->entries_size) return false;
    xx_rt_memcpy(ino, w->entries + *cursor, 8);
    *size = (size_t)w->entries[*cursor + 8U] | ((size_t)w->entries[*cursor + 9U] << 8u);
    *name = w->entries + *cursor + 10U;
    *cursor += 10U + *size;
    return true;
}

/* Build parent/name in w->path. A name is one path component. A backslash
 * is an ordinary character on these filesystems (systemd unit names) but a
 * separator where the output may be written, so it becomes '_'; control
 * bytes pass through (the shared output layer replaces what the host cannot
 * store). Left out and counted: an empty name, "." and "..", a name with '/'
 * or NUL, and a path over 4096 bytes. */
static bool vw_path(vw_walk *w, const char *parent, const uint8_t *name, size_t size)
{
    size_t parent_size = xx_rt_strlen(parent), at = parent_size ? parent_size + 1U : 0U;
    if (!size || vw_is_dots(name, size) || at > 4096U || size > 4096U - at) {
        ++w->omitted_names;
        return false;
    }
    for (size_t i = 0; i < size; ++i)
        if (!name[i] || name[i] == '/') {
            ++w->omitted_names;
            return false;
        }
    if (parent_size) {
        xx_rt_memcpy(w->path, parent, parent_size);
        w->path[parent_size] = '/';
    }
    for (size_t i = 0; i < size; ++i) w->path[at + i] = name[i] == '\\' ? '_' : (char)name[i];
    w->path[at + size] = 0;
    return true;
}

/* Emit w->path: a file with its extent map (ownership taken) or, with a NULL
 * map, a directory. An empty file and a file in one piece become plain
 * members (offset and size) and keep no map; other maps are trimmed to their
 * extent count. A failure here is fatal; at the member cap (one member is
 * kept for volume-info.txt) or the budget it is also `truncated`. */
static bool vw_emit(vw_walk *w, mm_map *map)
{
    size_t name_bytes = xx_rt_strlen(w->path) + 1U;
    uint64_t bytes = name_bytes;
    bool directory = map == NULL, plain = directory;
    int64_t at = 0, size = 0;
    char *name;
    if (map && (map->count == 0U || (map->count == 1U && map->extents[0].source >= 0))) {
        plain = true;
        if (map->count) at = map->extents[0].source;
        size = (int64_t)map->size;
        mm_free(map);
        map = NULL;
    }
    if (map) {
        if (map->capacity > map->count) {
            mm_extent *trimmed = (mm_extent *)xx_mem_realloc(map->extents, map->count * sizeof(*trimmed));
            if (trimmed) {
                map->extents = trimmed;
                map->capacity = map->count;
            }
        }
        bytes += sizeof(*map) + map->capacity * sizeof(mm_extent);
    }
    if (w->stream->count >= VW_MEMBER_CAP) {
        w->fatal = w->truncated = true;
        mm_free(map);
        return false;
    }
    if (!vw_charge(w, bytes)) {
        mm_free(map);
        return false;
    }
    name = xx_str_dup(w->path);
    if (!name) {
        mm_free(map);
        w->fatal = true;
        return false;
    }
    if (!(plain ? pm_add(w->format, w->stream, directory ? "directory" : "file", at, size) : mm_emit(w->format, w->stream, "file", map))) {
        xx_str_free(name);
        w->fatal = true;
        return false;
    }
    w->stream->items[w->stream->count - 1U].display_name = name;
    w->stream->items[w->stream->count - 1U].directory = directory;
    return true;
}

/* Reader of a damaged entry: it is listed, and reading it fails. */
static bool vw_damaged_read(Abstractformat *f, pm_member *member, xx_io_device *output, xx_pd_struct *pd)
{
    (void)f;
    (void)member;
    (void)output;
    (void)pd;
    return false;
}

static void vw_mark_damaged(vw_walk *w, size_t member)
{
    if (member < w->stream->count && w->stream->items[member].read_all != vw_damaged_read) {
        w->stream->items[member].read_all = vw_damaged_read;
        ++w->damaged;
    }
}

/* Emit w->path as a damaged file (size as far as known) or directory. */
static bool vw_emit_damaged(vw_walk *w, bool directory, uint64_t size)
{
    mm_map *map = NULL;
    if (!directory) {
        map = mm_create();
        if (!map) {
            w->fatal = true;
            return false;
        }
    }
    if (!vw_emit(w, map)) return false;
    if (!directory && size <= (uint64_t)INT64_MAX) w->stream->items[w->stream->count - 1U].size = (int64_t)size;
    vw_mark_damaged(w, w->stream->count - 1U);
    return true;
}

/* Emit w->path as a file that is larger than the volume: listed with its size, not readable. */
static bool vw_emit_oversize(vw_walk *w, uint64_t size)
{
    if (!vw_emit_damaged(w, false, size)) return false;
    --w->damaged;
    ++w->omitted_oversize;
    return true;
}

/* Queue a directory (path = w->path and member = the last emitted one, or ""
 * for the root). False without `fatal` for a directory that was already
 * queued: a loop or a second name of a directory. */
static bool vw_push_dir(vw_walk *w, uint64_t ino, bool root)
{
    bool added;
    char *path;
    if (!vw_seen_add(w, ino, &added) || !added) return false;
    if (w->dir_count == w->dir_capacity) {
        size_t capacity = w->dir_capacity ? w->dir_capacity * 2U : 64U;
        vw_dir *next;
        if (!vw_charge(w, (uint64_t)(capacity - w->dir_capacity) * sizeof(*next))) return false;
        next = (vw_dir *)xx_mem_realloc(w->dirs, capacity * sizeof(*next));
        if (!next) {
            w->fatal = true;
            return false;
        }
        w->dirs = next;
        w->dir_capacity = capacity;
    }
    if (!vw_charge(w, xx_rt_strlen(root ? "" : w->path) + 1U)) return false;
    path = xx_str_dup(root ? "" : w->path);
    if (!path) {
        w->fatal = true;
        return false;
    }
    w->dirs[w->dir_count].ino = ino;
    w->dirs[w->dir_count].member = root ? SIZE_MAX : w->stream->count - 1U;
    w->dirs[w->dir_count++].path = path;
    return true;
}

/* Emit w->path as a directory and queue it; a directory met twice is listed as damaged. */
static bool vw_emit_dir(vw_walk *w, uint64_t ino)
{
    if (!vw_emit(w, NULL)) return false;
    if (vw_push_dir(w, ino, false)) return true;
    if (w->fatal) return false;
    vw_mark_damaged(w, w->stream->count - 1U);
    return true;
}

/* Append bytes to an extent map (source < 0 = zeros), joining it to the last extent when contiguous. */
static bool vw_map_add(vw_walk *w, mm_map *map, int64_t source, uint64_t size)
{
    if (!size) return true;
    if (map->count) {
        mm_extent *last = &map->extents[map->count - 1U];
        int64_t available = pm_available(w->format);
        bool join = false;
        if (source < 0) join = last->source < 0;
        else if (last->source >= 0 && last->length <= (uint64_t)INT64_MAX - (uint64_t)last->source && (uint64_t)source == (uint64_t)last->source + last->length)
            join = available >= 0 && (uint64_t)source <= (uint64_t)available && size <= (uint64_t)available - (uint64_t)source;
        if (join) {
            if (size > (uint64_t)INT64_MAX - map->size) return false;
            last->length += size;
            map->size += size;
            return true;
        }
    }
    return mm_add(w->format, map, source, size);
}

static void vw_notes(const vw_walk *w, char *text, size_t size, const char *lead)
{
    xx_rt_snprintf(text, size,
                   "%s%sDamaged entries (listed; reading them fails): %llu.\nOmitted entries: %llu with unusable names, %llu special files (devices, pipes, sockets), %llu unsupported (encrypted or compressed).\nFiles larger than the volume (listed; not extracted): %llu.\n",
                   w->truncated ? "Listing is INCOMPLETE: stopped at the member or memory limit.\n" : "", lead, (unsigned long long)w->damaged, (unsigned long long)w->omitted_names, (unsigned long long)w->omitted_special, (unsigned long long)w->omitted_unsupported,
                   (unsigned long long)w->omitted_oversize);
}
