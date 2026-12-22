/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * Original bounded, read-only ReiserFS (version 3) traversal (no external helper).
 *
 * Supported: the 3.6 format ("ReIsEr2Fs", and "ReIsEr3Fs" with its version
 * field) and the 3.5 format ("ReIsErFs", superblock at 64 KiB or 8 KiB); the
 * S+tree with internal and leaf nodes of any height the format allows; keys
 * in both forms (v1: 32-bit offset + uniqueness, v2: 60-bit offset + 4-bit
 * type); stat data v1 (32 bytes) and v2 (44 bytes); regular files made of
 * indirect items (block pointers, a zero pointer is a hole) and direct items
 * (tails), sparse and empty files; directories of any size (entry headers
 * and names, hidden entries left out), names up to the item size; hard links
 * (every name is a member). Symlink targets are exported as ordinary file
 * bytes, as the other volume readers do. Device nodes, FIFOs and sockets are
 * omitted.
 * Journal: transactions that were committed but not yet flushed (those after
 * the journal header's last flushed transaction, in sequence, each with a
 * matching commit block) are applied in memory as a block overlay; nothing is
 * written. A header that never recorded a flush (transaction id 0) gives no
 * start: the journal area is then scanned and the replay starts at the valid
 * transaction with the lowest id. A journal on another device is not read.
 * Name hashes (r5, tea, rupasov) are not needed: directories are read in key
 * order, never searched by name.
 * Damage: the volume is refused only when the superblock, the tree root or
 * the root directory is unusable. An unreadable stat data item, file body,
 * directory item or entry skips that member, item or subtree; the counts and
 * the first skipped path are written to volume-info.txt. A directory without
 * any entry item is damaged (every directory holds "." and ".."). The walk
 * stops after 100,000 skipped things.
 * A file whose size ends more than the device size after its last item is
 * skipped as damaged (the unmapped tail would be zeros without end).
 * Work: every object is looked up and walked once (a table of objects serves
 * further names of a file, and remembers failures), every directory is listed
 * once, so the work is linear in the device size; the caps on item steps,
 * tree lookups and block reads are sized from the block count.
 * Not supported: extended attributes and ACLs (the directory .reiserfs_priv
 * in the root, their private storage, is left out as a mounted volume does),
 * Reiser4.
 *
 * Layout (little-endian, block size from the superblock):
 *   superblock: u32 blocks, u32 free, u32 root block, journal parameters at 12
 *   (u32 first block, u32 device, u32 size, u32 max transaction), u16 block
 *   size at 44, magic at 52, u16 tree height at 68, u16 version at 72, label
 *   at 100 (3.6);
 *   node: u16 level (1 = leaf), u16 items, u16 free, u16 reserved, 16 bytes;
 *   internal node: `items` 16-byte keys at 24, then items + 1 children
 *   (u32 block, u16 size, u16 reserved); child i holds the keys below key i;
 *   leaf: 24-byte item heads at 24 (key, u16 entry count or free space, u16
 *   length, u16 location in the block, u16 key version), bodies at the end;
 *   key: u32 directory id, u32 object id, then v1 u32 offset + u32 uniqueness
 *   (0 stat, 500 directory, 0xfffffffe indirect, 0xffffffff direct) or v2
 *   u64 = offset | type << 60 (0 stat, 1 indirect, 2 direct, 3 directory);
 *   stat data v1: u16 mode, u16 links, u16 uid, u16 gid, u32 size; v2: u16
 *   mode, u16 attributes, u32 links, u64 size;
 *   directory item: per entry u32 offset (hash), u32 directory id, u32 object
 *   id, u16 name location in the item, u16 state (bit 2 = visible); the name
 *   of entry i ends where the name of entry i - 1 starts (entry 0: item end)
 *   and may be zero padded;
 *   file body: item offsets are 1-based byte positions;
 *   journal: header in the block after the journal area (u32 last flushed
 *   transaction, u32 first unflushed offset, u32 mount id); a transaction is a
 *   description block (u32 id, u32 length, u32 mount id, block numbers from
 *   12, "ReIsErLB" 12 bytes before the block end), `length` logged blocks and
 *   a commit block (u32 id, u32 length, further block numbers from 8). */

#define VR_REISER_CACHE 64U
#define VR_REISER_LEVELS 16U
#define VR_REISER_PATH 4096U
#define VR_REISER_SKIP_CAP 100000U

/* States in the table of objects; from VR_REISER_MEMBER on: member index + VR_REISER_MEMBER. */
enum { VR_REISER_FREE = 0, VR_REISER_FAILED = 1, VR_REISER_DIRECTORY = 2, VR_REISER_OMITTED = 3, VR_REISER_MEMBER = 4 };

typedef struct vr_reiser_object {
    uint64_t key; /* directory id << 32 | object id */
    uint32_t state;
} vr_reiser_object;

enum { VR_REISER_STAT = 0, VR_REISER_INDIRECT = 1, VR_REISER_DIRECT = 2, VR_REISER_ENTRY = 3, VR_REISER_OTHER = 4 };

typedef struct vr_reiser_key {
    uint32_t dir, obj;
    uint64_t offset;
    unsigned type;
} vr_reiser_key;

/* A place in the tree: item `index` of leaf `block`; `next` is the smallest
 * key of the leaves to the right (when there are any). */
typedef struct vr_reiser_pos {
    uint64_t block;
    unsigned index, count;
    bool have_next;
    vr_reiser_key next;
} vr_reiser_pos;

typedef struct vr_reiser_dir {
    uint32_t dir, obj;
    char *path;
} vr_reiser_dir;

typedef struct vr_reiser {
    Abstractformat *format;
    pm_stream *stream;
    xx_pd_struct *pd;
    uint64_t blocks, budget, retained, misses, lookups, steps, miss_limit, lookup_limit, step_limit;
    uint64_t root, physical; /* physical: device block behind the last vr_reiser_block() */
    uint64_t skipped_members, skipped_items, skipped_records, skipped_directories, skipped_paths, skipped_total;
    uint64_t replayed_transactions, replayed_blocks;
    bool exhausted, truncated, flooded, journal_scanned;
    char first_skipped[200];
    uint64_t cached[VR_REISER_CACHE], cached_physical[VR_REISER_CACHE];
    uint8_t *cache, *scratch;
    uint32_t *overlay; /* open hash: pairs of logged block, journal block */
    size_t overlay_slots, overlay_count;
    vr_reiser_object *objects; /* open hash of the objects met so far */
    size_t object_slots, object_count;
    vr_reiser_dir *dirs;
    size_t dir_count, dir_capacity;
    uint32_t block_size;
    size_t path_length;
    char path[VR_REISER_PATH];
} vr_reiser;

static uint16_t vr_reiser_u16(const uint8_t *p)
{
    return xx_data_get_u16(p, 2, 0, false);
}
static uint32_t vr_reiser_u32(const uint8_t *p)
{
    return xx_data_get_u32(p, 4, 0, false);
}
static uint64_t vr_reiser_u64(const uint8_t *p)
{
    return xx_data_get_u64(p, 8, 0, false);
}

static bool vr_reiser_charge(vr_reiser *fs, uint64_t bytes)
{
    if (fs->retained > fs->budget || bytes > fs->budget - fs->retained) return false;
    fs->retained += bytes;
    return true;
}

static size_t vr_reiser_hash(uint64_t value, size_t slots)
{
    value *= UINT64_C(0x9e3779b97f4a7c15);
    return (size_t)(value >> 32u) & (slots - 1U);
}

/* Journal overlay: the journal block that holds the newest logged copy of
 * `block`, or `block` itself. */
static uint64_t vr_reiser_translate(const vr_reiser *fs, uint64_t block)
{
    size_t slot;
    if (!fs->overlay_count) return block;
    for (slot = vr_reiser_hash(block, fs->overlay_slots); fs->overlay[2U * slot]; slot = (slot + 1U) & (fs->overlay_slots - 1U))
        if (fs->overlay[2U * slot] == block) return fs->overlay[2U * slot + 1U];
    return block;
}

static bool vr_reiser_overlay_put(vr_reiser *fs, uint32_t block, uint32_t journal_block)
{
    size_t slot;
    if ((fs->overlay_count + 1U) * 2U > fs->overlay_slots) {
        size_t slots = fs->overlay_slots ? fs->overlay_slots * 2U : 1024U, i;
        uint32_t *old = fs->overlay, *next;
        if (slots > ((size_t)1 << 26u) || !vr_reiser_charge(fs, (uint64_t)slots * 8U)) return false;
        next = (uint32_t *)xx_mem_alloc(slots * 8U);
        if (!next) return false;
        xx_mem_zero(next, slots * 8U);
        for (i = 0; i < fs->overlay_slots; ++i) {
            if (!old[2U * i]) continue;
            for (slot = vr_reiser_hash(old[2U * i], slots); next[2U * slot]; slot = (slot + 1U) & (slots - 1U)) {}
            next[2U * slot] = old[2U * i];
            next[2U * slot + 1U] = old[2U * i + 1U];
        }
        xx_mem_free(old);
        fs->overlay = next;
        fs->overlay_slots = slots;
    }
    for (slot = vr_reiser_hash(block, fs->overlay_slots); fs->overlay[2U * slot]; slot = (slot + 1U) & (fs->overlay_slots - 1U))
        if (fs->overlay[2U * slot] == block) {
            fs->overlay[2U * slot + 1U] = journal_block;
            return true;
        }
    fs->overlay[2U * slot] = block;
    fs->overlay[2U * slot + 1U] = journal_block;
    ++fs->overlay_count;
    return true;
}

/* State of an object, VR_REISER_FREE when it was not met yet. Slots are free
 * by their state, so every key (also all ones) is a valid entry. */
static uint32_t vr_reiser_object_get(const vr_reiser *fs, uint64_t key)
{
    size_t slot;
    if (!fs->object_slots) return VR_REISER_FREE;
    for (slot = vr_reiser_hash(key, fs->object_slots); fs->objects[slot].state; slot = (slot + 1U) & (fs->object_slots - 1U))
        if (fs->objects[slot].key == key) return fs->objects[slot].state;
    return VR_REISER_FREE;
}

static bool vr_reiser_object_put(vr_reiser *fs, uint64_t key, uint32_t state)
{
    size_t slot;
    if ((fs->object_count + 1U) * 2U > fs->object_slots) {
        size_t slots = fs->object_slots ? fs->object_slots * 2U : 256U, i;
        vr_reiser_object *old = fs->objects, *next;
        if (slots > ((size_t)1 << 22u) || !vr_reiser_charge(fs, (uint64_t)slots * sizeof(*next))) return false;
        next = (vr_reiser_object *)xx_mem_alloc(slots * sizeof(*next));
        if (!next) return false;
        xx_mem_zero(next, slots * sizeof(*next));
        for (i = 0; i < fs->object_slots; ++i) {
            if (!old[i].state) continue;
            for (slot = vr_reiser_hash(old[i].key, slots); next[slot].state; slot = (slot + 1U) & (slots - 1U)) {}
            next[slot] = old[i];
        }
        xx_mem_free(old);
        fs->objects = next;
        fs->object_slots = slots;
    }
    for (slot = vr_reiser_hash(key, fs->object_slots); fs->objects[slot].state; slot = (slot + 1U) & (fs->object_slots - 1U))
        if (fs->objects[slot].key == key) {
            fs->objects[slot].state = state;
            return true;
        }
    fs->objects[slot].key = key;
    fs->objects[slot].state = state;
    ++fs->object_count;
    return true;
}

static bool vr_reiser_stopped(const vr_reiser *fs)
{
    return fs->exhausted || fs->truncated || fs->flooded;
}

/* One block (through the journal overlay) from a small direct-mapped cache.
 * The pointer is valid until the next call. Block 0 is never a tree block. */
static const uint8_t *vr_reiser_block(vr_reiser *fs, uint64_t block)
{
    size_t slot = (size_t)(block % VR_REISER_CACHE);
    uint8_t *data = fs->cache + slot * fs->block_size;
    uint64_t physical;
    if (!block || block >= fs->blocks) return NULL;
    if (fs->cached[slot] == block) {
        fs->physical = fs->cached_physical[slot];
        return data;
    }
    fs->cached[slot] = 0;
    if (++fs->misses > fs->miss_limit) {
        fs->exhausted = true;
        return NULL;
    }
    physical = vr_reiser_translate(fs, block);
    if (!vr_poll(fs->pd) || !pm_read(fs->format, (int64_t)(physical * fs->block_size), data, fs->block_size)) return NULL;
    fs->cached[slot] = block;
    fs->cached_physical[slot] = physical;
    fs->physical = physical;
    return data;
}

/* version: 0 = v1 key, 1 = v2 key, -1 = unknown (keys of internal nodes carry
 * no version). A v2 key holds its type in the top four bits; a v1 key has
 * there the top of its uniqueness, which is 0 (stat data, directory entry)
 * or 15 (indirect, direct). v2 stat data (offset 0, type 0) reads the same
 * either way, and no other v2 key has type 0 or 15. */
static void vr_reiser_key_get(const uint8_t *p, int version, vr_reiser_key *key)
{
    uint64_t value = vr_reiser_u64(p + 8U);
    unsigned type = (unsigned)(value >> 60u);
    key->dir = vr_reiser_u32(p);
    key->obj = vr_reiser_u32(p + 4U);
    if (version < 0) version = (type == 0U || type == 15U) ? 0 : 1;
    if (version == 0) {
        uint32_t uniqueness = vr_reiser_u32(p + 12U);
        key->offset = vr_reiser_u32(p + 8U);
        key->type = uniqueness == 0U ? (unsigned)VR_REISER_STAT
                    : uniqueness == 500U ? (unsigned)VR_REISER_ENTRY
                    : uniqueness == UINT32_C(0xfffffffe) ? (unsigned)VR_REISER_INDIRECT
                    : uniqueness == UINT32_C(0xffffffff) ? (unsigned)VR_REISER_DIRECT
                    : (unsigned)VR_REISER_OTHER;
    } else {
        key->offset = value & UINT64_C(0x0fffffffffffffff);
        key->type = type <= 3U ? type : (unsigned)VR_REISER_OTHER;
    }
}

static int vr_reiser_compare(const vr_reiser_key *a, const vr_reiser_key *b)
{
    if (a->dir != b->dir) return a->dir < b->dir ? -1 : 1;
    if (a->obj != b->obj) return a->obj < b->obj ? -1 : 1;
    if (a->offset != b->offset) return a->offset < b->offset ? -1 : 1;
    if (a->type != b->type) return a->type < b->type ? -1 : 1;
    return 0;
}

/* First item whose key is >= `want`. Returns 1 (pos set), 0 (no such item)
 * or -1 (damaged). The level falls by one per step from at most
 * VR_REISER_LEVELS, so the descent is bounded and cannot loop. */
static int vr_reiser_seek(vr_reiser *fs, const vr_reiser_key *want, vr_reiser_pos *pos)
{
    vr_reiser_key target = *want, key;
    unsigned retry;
    for (retry = 0; retry < 8U; ++retry) {
        uint64_t block = fs->root;
        unsigned level = 0, count, low, high;
        const uint8_t *node;
        bool first = true;
        if (++fs->lookups > fs->lookup_limit) {
            fs->exhausted = true;
            return -1;
        }
        pos->have_next = false;
        for (;;) {
            unsigned node_level;
            uint64_t child;
            node = vr_reiser_block(fs, block);
            if (!node) return -1;
            node_level = vr_reiser_u16(node);
            count = vr_reiser_u16(node + 2U);
            if (first ? (node_level < 1U || node_level > VR_REISER_LEVELS) : node_level != level - 1U) return -1;
            level = node_level;
            first = false;
            if (level == 1U) break;
            if (!count || 24U + (uint64_t)count * 24U + 8U > fs->block_size) return -1;
            /* number of keys <= target = index of the child to follow */
            low = 0;
            high = count;
            while (low < high) {
                unsigned middle = low + (high - low) / 2U;
                vr_reiser_key_get(node + 24U + (size_t)middle * 16U, -1, &key);
                if (vr_reiser_compare(&key, &target) <= 0) low = middle + 1U;
                else high = middle;
            }
            if (low < count) {
                vr_reiser_key_get(node + 24U + (size_t)low * 16U, -1, &pos->next);
                pos->have_next = true;
            }
            child = vr_reiser_u32(node + 24U + (size_t)count * 16U + (size_t)low * 8U);
            if (!child || child >= fs->blocks) return -1;
            block = child;
        }
        if (!count || 24U + (uint64_t)count * 24U > fs->block_size) return -1;
        low = 0;
        high = count;
        while (low < high) {
            unsigned middle = low + (high - low) / 2U;
            const uint8_t *head = node + 24U + (size_t)middle * 24U;
            vr_reiser_key_get(head, vr_reiser_u16(head + 22U) ? 1 : 0, &key);
            if (vr_reiser_compare(&key, &target) < 0) low = middle + 1U;
            else high = middle;
        }
        if (low < count) {
            pos->block = block;
            pos->index = low;
            pos->count = count;
            return 1;
        }
        /* The leaf ends before the target: continue with the leaf to the right. */
        if (!pos->have_next) return 0;
        if (vr_reiser_compare(&pos->next, &target) <= 0) return -1;
        target = pos->next;
    }
    return -1;
}

/* The item at `pos`: its key, body (in the block cache, valid until the next
 * block is read), length and the entry-count field. Only `length` bytes of
 * the body may be read (a body of length 0 may start at the block's end).
 * Every call is a step against the work limit. The body's byte position
 * on the device is fs->physical * block size + (body - block). */
static const uint8_t *vr_reiser_item(vr_reiser *fs, const vr_reiser_pos *pos, vr_reiser_key *key, unsigned *length, unsigned *entries, uint64_t *source)
{
    const uint8_t *node, *head;
    unsigned location;
    if (++fs->steps > fs->step_limit) {
        fs->exhausted = true;
        return NULL;
    }
    node = vr_reiser_block(fs, pos->block);
    if (!node || vr_reiser_u16(node) != 1U || vr_reiser_u16(node + 2U) != pos->count || pos->index >= pos->count ||
        24U + (uint64_t)pos->count * 24U > fs->block_size)
        return NULL;
    head = node + 24U + (size_t)pos->index * 24U;
    *entries = vr_reiser_u16(head + 16U);
    *length = vr_reiser_u16(head + 18U);
    location = vr_reiser_u16(head + 20U);
    if (location < 24U + pos->count * 24U || location > fs->block_size || *length > fs->block_size - location) return NULL;
    vr_reiser_key_get(head, vr_reiser_u16(head + 22U) ? 1 : 0, key);
    if (source) *source = fs->physical * fs->block_size + location;
    return node + location;
}

/* Moves to the item after the one with key `current`. Returns 1, 0 (end of
 * the tree) or -1. The caller checks that keys keep rising. */
static int vr_reiser_step(vr_reiser *fs, vr_reiser_pos *pos, const vr_reiser_key *current)
{
    if (pos->index + 1U < pos->count) {
        ++pos->index;
        return 1;
    }
    if (!pos->have_next) return 0;
    if (vr_reiser_compare(&pos->next, current) <= 0) return -1;
    {
        vr_reiser_key next = pos->next;
        return vr_reiser_seek(fs, &next, pos);
    }
}

/* Stat data of an object: pos is left at the item. */
static bool vr_reiser_stat(vr_reiser *fs, uint32_t dir, uint32_t obj, vr_reiser_pos *pos, vr_reiser_key *key, unsigned *mode, uint64_t *size)
{
    vr_reiser_key want;
    const uint8_t *body;
    unsigned length, entries;
    want.dir = dir;
    want.obj = obj;
    want.offset = 0;
    want.type = VR_REISER_STAT;
    if (vr_reiser_seek(fs, &want, pos) != 1) return false;
    body = vr_reiser_item(fs, pos, key, &length, &entries, NULL);
    if (!body || vr_reiser_compare(key, &want)) return false;
    if (length == 44U) *size = vr_reiser_u64(body + 8U);
    else if (length == 32U) *size = vr_reiser_u32(body + 8U);
    else return false;
    *mode = vr_reiser_u16(body);
    return true;
}

typedef struct vr_reiser_run {
    mm_map *map;
    uint64_t size, start, blocks; /* pending run of consecutive device blocks */
} vr_reiser_run;

static bool vr_reiser_map_add(vr_reiser *fs, vr_reiser_run *run, int64_t source, uint64_t bytes)
{
    mm_map *map = run->map;
    if (bytes > run->size - map->size) bytes = run->size - map->size;
    if (!bytes) return true;
    /* A hole after a hole is one extent: a sparse file costs one extent per
     * hole, not one per unmapped block. (size <= INT64_MAX is checked by the caller.) */
    if (source < 0 && map->count && map->extents[map->count - 1U].source < 0) {
        map->extents[map->count - 1U].length += bytes;
        map->size += bytes;
        return true;
    }
    return mm_add(fs->format, map, source, bytes);
}

static bool vr_reiser_run_flush(vr_reiser *fs, vr_reiser_run *run)
{
    bool ok = !run->blocks || vr_reiser_map_add(fs, run, (int64_t)(run->start * fs->block_size), run->blocks * fs->block_size);
    run->blocks = 0;
    return ok;
}

/* Extent map of a file body: the items after the stat data at `pos` with the
 * same directory and object id, in rising offset order. Indirect items give
 * whole blocks (0 = hole), direct items give the bytes of the tail inside
 * the leaf. Gaps and the part after the last item read as zeros; holes that
 * follow each other are one extent. */
static mm_map *vr_reiser_map(vr_reiser *fs, vr_reiser_pos *pos, const vr_reiser_key *stat, uint64_t size)
{
    vr_reiser_key previous = *stat, key;
    vr_reiser_run run = {0};
    if (size > (uint64_t)INT64_MAX - fs->block_size) return NULL;
    run.size = size;
    run.map = mm_create();
    if (!run.map) return NULL;
    for (;;) {
        const uint8_t *body;
        unsigned length, entries, i;
        uint64_t source, start, position = run.map->size + run.blocks * fs->block_size;
        int found;
        if (position >= size) break;
        found = vr_reiser_step(fs, pos, &previous);
        if (found < 0 || !vr_poll(fs->pd)) goto invalid;
        if (!found) break;
        body = vr_reiser_item(fs, pos, &key, &length, &entries, &source);
        if (!body || vr_reiser_compare(&key, &previous) <= 0) goto invalid;
        if (key.dir != stat->dir || key.obj != stat->obj) break;
        previous = key;
        if ((key.type != VR_REISER_INDIRECT && key.type != VR_REISER_DIRECT) || !key.offset) goto invalid;
        start = key.offset - 1U;
        if (start < position) goto invalid;
        if (start >= size) break;
        if (start > position) {
            if (!vr_reiser_run_flush(fs, &run) || !vr_reiser_map_add(fs, &run, -1, start - position)) goto invalid;
        }
        if (key.type == VR_REISER_DIRECT) {
            if (!vr_reiser_run_flush(fs, &run) || !vr_reiser_map_add(fs, &run, (int64_t)source, length)) goto invalid;
            continue;
        }
        if ((start % fs->block_size) || (length & 3U)) goto invalid;
        for (i = 0; i < length / 4U; ++i) {
            uint64_t pointer = vr_reiser_u32(body + (size_t)i * 4U);
            if (run.map->size + run.blocks * fs->block_size >= size) break;
            if (!pointer) {
                if (!vr_reiser_run_flush(fs, &run) || !vr_reiser_map_add(fs, &run, -1, fs->block_size)) goto invalid;
                continue;
            }
            if (pointer >= fs->blocks) goto invalid;
            pointer = vr_reiser_translate(fs, pointer);
            if (run.blocks && pointer != run.start + run.blocks && !vr_reiser_run_flush(fs, &run)) goto invalid;
            if (!run.blocks) run.start = pointer;
            ++run.blocks;
        }
    }
    if (!vr_reiser_run_flush(fs, &run)) goto invalid;
    /* The part after the last item reads as zeros (a file grown by truncate).
     * More of it than the device holds is taken as a damaged size: it would
     * be zeros without end. */
    if (size - run.map->size > fs->blocks * fs->block_size || !vr_reiser_map_add(fs, &run, -1, size - run.map->size)) goto invalid;
    return run.map;
invalid:
    mm_free(run.map);
    return NULL;
}

static bool vr_reiser_emit(vr_reiser *fs, mm_map *map)
{
    size_t name_bytes = xx_rt_strlen(fs->path) + 1U;
    uint64_t bytes = 2U * sizeof(pm_member) + name_bytes;
    char *name;
    if (map) bytes += sizeof(*map) + map->capacity * sizeof(mm_extent);
    if (fs->stream->count >= 999999U || fs->retained > fs->budget || bytes > fs->budget - fs->retained) { /* pm_add holds 1,000,000; one is kept for volume-info */
        mm_free(map);
        return false;
    }
    name = xx_str_dup(fs->path);
    if (!name) {
        mm_free(map);
        return false;
    }
    if (!(map ? mm_emit(fs->format, fs->stream, "file", map) : pm_add(fs->format, fs->stream, "directory", 0, 0))) {
        xx_str_free(name);
        return false;
    }
    fs->stream->items[fs->stream->count - 1U].display_name = name;
    fs->stream->items[fs->stream->count - 1U].directory = map == NULL;
    fs->retained += bytes;
    return true;
}

/* Count a skipped item and remember the first path. */
static void vr_reiser_skip(vr_reiser *fs, uint64_t *counter, size_t path_length)
{
    ++*counter;
    if (++fs->skipped_total >= VR_REISER_SKIP_CAP) fs->flooded = true;
    if (!fs->first_skipped[0]) {
        size_t n = path_length;
        if (n > sizeof(fs->first_skipped) - 1U) {
            n = sizeof(fs->first_skipped) - 1U;
            while (n && ((unsigned char)fs->path[n] & 0xc0U) == 0x80U) --n; /* keep UTF-8 sequences whole */
        }
        if (n) xx_rt_memcpy(fs->first_skipped, fs->path, n);
        else fs->first_skipped[n++] = '/';
        fs->first_skipped[n] = 0;
    }
}

/* A further name of a file that is already a member gets its own copy of the
 * extent map (each member frees its own). */
static mm_map *vr_reiser_clone(const mm_map *map)
{
    mm_map *copy = mm_create();
    if (!copy) return NULL;
    if (map->count) {
        copy->extents = (mm_extent *)xx_mem_alloc(map->count * sizeof(*copy->extents));
        if (!copy->extents) {
            mm_free(copy);
            return NULL;
        }
        xx_rt_memcpy(copy->extents, map->extents, map->count * sizeof(*copy->extents));
    }
    copy->count = copy->capacity = map->count;
    copy->size = map->size;
    return copy;
}

static bool vr_reiser_push(vr_reiser *fs, uint32_t dir, uint32_t obj)
{
    char *path;
    if (!vr_reiser_charge(fs, 2U * sizeof(vr_reiser_dir) + xx_rt_strlen(fs->path) + 1U)) return false;
    if (fs->dir_count == fs->dir_capacity) {
        size_t capacity = fs->dir_capacity ? fs->dir_capacity * 2U : 64U;
        void *next = xx_mem_realloc(fs->dirs, capacity * sizeof(*fs->dirs));
        if (!next) return false;
        fs->dirs = (vr_reiser_dir *)next;
        fs->dir_capacity = capacity;
    }
    path = xx_str_dup(fs->path);
    if (!path) return false;
    fs->dirs[fs->dir_count].dir = dir;
    fs->dirs[fs->dir_count].obj = obj;
    fs->dirs[fs->dir_count++].path = path;
    return true;
}

/* One directory entry of the directory in fs->path (fs->path_length bytes).
 * False only for a stop request. */
static bool vr_reiser_entry(vr_reiser *fs, const uint8_t *name, size_t length, uint32_t dir, uint32_t obj)
{
    vr_reiser_pos pos;
    vr_reiser_key key;
    size_t start = fs->path_length + (fs->path_length ? 1U : 0U), end, i;
    unsigned mode = 0;
    uint64_t size = 0, object = (uint64_t)dir << 32u | obj;
    uint32_t state;
    if (!length || (length == 1U && name[0] == '.') || (length == 2U && name[0] == '.' && name[1] == '.')) return true;
    fs->path[fs->path_length] = 0;
    for (i = 0; i < length; ++i)
        if (name[i] == '/') {
            vr_reiser_skip(fs, &fs->skipped_records, fs->path_length);
            return true;
        }
    end = start + length;
    if (end >= sizeof(fs->path)) {
        vr_reiser_skip(fs, &fs->skipped_paths, fs->path_length);
        return true;
    }
    if (fs->path_length) fs->path[fs->path_length] = '/';
    /* '\' would be read as a separator when the member is written on Windows. */
    for (i = 0; i < length; ++i) fs->path[start + i] = name[i] == '\\' ? '_' : (char)name[i];
    fs->path[end] = 0;
    /* An object met before is not looked up again: a failure stays a failure,
     * a directory is listed once (a second name or a cycle is skipped), a
     * file's further names (hard links) reuse its extent map. */
    state = vr_reiser_object_get(fs, object);
    if (state == VR_REISER_OMITTED) return true;
    if (state == VR_REISER_FAILED || state == VR_REISER_DIRECTORY) {
        vr_reiser_skip(fs, &fs->skipped_members, end);
        return true;
    }
    if (state >= VR_REISER_MEMBER) {
        size_t index = (size_t)(state - VR_REISER_MEMBER);
        mm_map *map = index < fs->stream->count && fs->stream->items[index].context ? vr_reiser_clone((const mm_map *)fs->stream->items[index].context) : NULL;
        if (!map || !vr_reiser_emit(fs, map)) fs->truncated = true;
        return true;
    }
    if (!vr_reiser_stat(fs, dir, obj, &pos, &key, &mode, &size)) {
        if (!vr_poll(fs->pd)) return false;
        if (!fs->exhausted && !vr_reiser_object_put(fs, object, VR_REISER_FAILED)) fs->truncated = true;
        vr_reiser_skip(fs, &fs->skipped_members, end);
        return true;
    }
    mode &= 0xf000U;
    if (mode == 0x4000U) {
        /* The private root of the driver (extended attribute storage), which
         * a mounted volume does not show. */
        if (!fs->path_length && length == 14U && !xx_rt_memcmp(name, ".reiserfs_priv", 14)) return true;
        if (!vr_reiser_object_put(fs, object, VR_REISER_DIRECTORY) || !vr_reiser_emit(fs, NULL) || !vr_reiser_push(fs, dir, obj)) fs->truncated = true;
    } else if (mode == 0x8000U || mode == 0xa000U) {
        mm_map *map = vr_reiser_map(fs, &pos, &key, size);
        if (!map) {
            if (!vr_poll(fs->pd)) return false;
            if (!fs->exhausted && !vr_reiser_object_put(fs, object, VR_REISER_FAILED)) fs->truncated = true;
            vr_reiser_skip(fs, &fs->skipped_members, end);
            return true;
        }
        if (!vr_reiser_emit(fs, map) || fs->stream->count - 1U > UINT32_MAX - VR_REISER_MEMBER ||
            !vr_reiser_object_put(fs, object, (uint32_t)(fs->stream->count - 1U) + VR_REISER_MEMBER))
            fs->truncated = true;
    } else if (mode == 0x1000U || mode == 0x2000U || mode == 0x6000U || mode == 0xc000U) {
        if (!vr_reiser_object_put(fs, object, VR_REISER_OMITTED)) fs->truncated = true;
    } else {
        if (!vr_reiser_object_put(fs, object, VR_REISER_FAILED)) fs->truncated = true;
        vr_reiser_skip(fs, &fs->skipped_members, end); /* not a known file type */
    }
    return true;
}

/* Lists one directory: its entry items in key order. Every item is copied
 * before its entries are followed (looking up a child replaces cached
 * blocks). Returns 1, 0 (no entry item of the directory could be read) or
 * -1 (stop request). */
static int vr_reiser_list(vr_reiser *fs, uint32_t dir, uint32_t obj)
{
    vr_reiser_pos pos;
    vr_reiser_key previous, key;
    bool any = false;
    int found;
    previous.dir = dir;
    previous.obj = obj;
    previous.offset = 1; /* the first entry (".") has offset 1 */
    previous.type = VR_REISER_STAT;
    found = vr_reiser_seek(fs, &previous, &pos);
    previous.offset = 0;
    while (found == 1 && !vr_reiser_stopped(fs)) {
        const uint8_t *body;
        unsigned length, entries, i, end;
        if (!vr_poll(fs->pd)) return -1;
        body = vr_reiser_item(fs, &pos, &key, &length, &entries, NULL);
        if (!body || vr_reiser_compare(&key, &previous) <= 0) {
            found = -1;
            break;
        }
        if (key.dir != dir || key.obj != obj) break;
        previous = key;
        any = true;
        if (key.type != VR_REISER_ENTRY || (uint64_t)entries * 16U > length) {
            fs->path[fs->path_length] = 0;
            vr_reiser_skip(fs, &fs->skipped_items, fs->path_length);
        } else {
            xx_rt_memcpy(fs->scratch, body, length);
            end = length;
            for (i = 0; i < entries && !vr_reiser_stopped(fs); ++i) {
                const uint8_t *entry = fs->scratch + (size_t)i * 16U;
                unsigned location = vr_reiser_u16(entry + 12U), name_length;
                if (++fs->steps > fs->step_limit) {
                    fs->exhausted = true;
                    break;
                }
                if (location < entries * 16U || location > end) {
                    /* The chain of name positions is broken: the rest of the item cannot be cut into names. */
                    fs->path[fs->path_length] = 0;
                    vr_reiser_skip(fs, &fs->skipped_items, fs->path_length);
                    break;
                }
                for (name_length = 0; name_length < end - location && fs->scratch[location + name_length]; ++name_length) {}
                end = location;
                if (!(vr_reiser_u16(entry + 14U) & 4U)) continue; /* hidden: being removed */
                if (!vr_reiser_entry(fs, fs->scratch + location, name_length, vr_reiser_u32(entry + 4U), vr_reiser_u32(entry + 8U))) return -1;
            }
        }
        found = vr_reiser_step(fs, &pos, &previous);
    }
    if (!vr_poll(fs->pd)) return -1;
    /* Every directory holds at least the entries "." and "..": one without
     * any entry item is damaged, not empty. */
    if (!any) return vr_reiser_stopped(fs) ? 1 : 0;
    if (found < 0) {
        fs->path[fs->path_length] = 0;
        vr_reiser_skip(fs, &fs->skipped_directories, fs->path_length);
    }
    return 1;
}

/* Depth-first over a stack of directories still to list; every directory is
 * listed once (the table of objects stops cycles). */
static bool vr_reiser_walk(vr_reiser *fs)
{
    bool root = true;
    fs->path[0] = 0;
    if (!vr_reiser_object_put(fs, UINT64_C(1) << 32u | 2U, VR_REISER_DIRECTORY) || !vr_reiser_push(fs, 1U, 2U)) return false;
    while (fs->dir_count && !vr_reiser_stopped(fs)) {
        vr_reiser_dir *entry = &fs->dirs[--fs->dir_count];
        uint32_t dir = entry->dir, obj = entry->obj;
        size_t length = xx_rt_strlen(entry->path);
        int listed;
        xx_rt_memcpy(fs->path, entry->path, length + 1U);
        fs->path_length = length;
        xx_str_free(entry->path);
        entry->path = NULL;
        listed = vr_reiser_list(fs, dir, obj);
        if (listed < 0 || (!listed && root)) return false;
        if (!listed) {
            fs->path[fs->path_length] = 0;
            vr_reiser_skip(fs, &fs->skipped_directories, fs->path_length);
        }
        root = false;
    }
    return vr_poll(fs->pd);
}

/* A transaction at journal offset `offset`: description block (magic, id,
 * length), commit block with the same id and length, every logged block
 * number inside the device. `blocks` (two blocks) receives both. */
static bool vr_reiser_transaction(vr_reiser *fs, uint64_t first, uint64_t size, uint64_t offset, uint8_t *blocks, uint32_t *id, uint32_t *length)
{
    uint8_t *description = blocks, *commit = blocks + fs->block_size;
    unsigned half = (fs->block_size - 24U) / 4U;
    uint32_t i;
    if (!pm_read(fs->format, (int64_t)((first + offset) * fs->block_size), description, fs->block_size) ||
        xx_rt_memcmp(description + fs->block_size - 12U, "ReIsErLB", 8))
        return false;
    *id = vr_reiser_u32(description);
    *length = vr_reiser_u32(description + 4U);
    if (!*length || *length > 2U * half || (uint64_t)*length + 2U > size) return false;
    if (!pm_read(fs->format, (int64_t)((first + (offset + *length + 1U) % size) * fs->block_size), commit, fs->block_size) ||
        vr_reiser_u32(commit) != *id || vr_reiser_u32(commit + 4U) != *length)
        return false;
    for (i = 0; i < *length; ++i) {
        uint32_t block = i < half ? vr_reiser_u32(description + 12U + (size_t)i * 4U) : vr_reiser_u32(commit + 8U + (size_t)(i - half) * 4U);
        if (!block || block >= fs->blocks) return false;
    }
    return true;
}

/* Committed transactions the journal header does not count as flushed are
 * taken into the overlay, oldest first, as long as they follow in sequence
 * (id by id) and each has its commit block. The header names the start (last
 * flushed id + 1 at the first unflushed offset). A header that never
 * recorded a flush has id 0 and names no start (the first id a driver uses
 * is not 1): the whole journal area is then scanned once and the valid
 * transaction with the lowest id is the start. Returns false only for a stop
 * request. */
static bool vr_reiser_journal(vr_reiser *fs, const uint8_t *super, const char **note)
{
    uint64_t first = vr_reiser_u32(super + 12U), size = vr_reiser_u32(super + 20U), offset, used = 0;
    uint32_t expected, id = 0, length = 0;
    unsigned half = (fs->block_size - 24U) / 4U;
    uint8_t *blocks;
    *note = "Journal: no unflushed transactions.";
    if (vr_reiser_u32(super + 16U)) {
        *note = "Journal is on another device and was not read.";
        return true;
    }
    if (!first || size < 3U || first >= fs->blocks || size >= fs->blocks - first || fs->block_size < 64U) {
        *note = "Journal area is not valid and was not read.";
        return true;
    }
    blocks = (uint8_t *)xx_mem_alloc(2U * (size_t)fs->block_size);
    if (!blocks) return true;
    if (!pm_read(fs->format, (int64_t)((first + size) * fs->block_size), blocks, 12)) {
        *note = "Journal header is not readable; the journal was not read.";
        goto done;
    }
    expected = vr_reiser_u32(blocks) + 1U;
    offset = vr_reiser_u32(blocks + 4U);
    if (!vr_reiser_u32(blocks)) {
        uint64_t at = 0, best_offset = 0;
        bool found = false;
        fs->journal_scanned = true;
        while (at < size) {
            if (!vr_poll(fs->pd)) {
                xx_mem_free(blocks);
                return false;
            }
            if (!vr_reiser_transaction(fs, first, size, at, blocks, &id, &length)) {
                ++at;
                continue;
            }
            if (!found || id < expected) {
                expected = id;
                best_offset = at;
                found = true;
            }
            at += (uint64_t)length + 2U;
        }
        if (!found) goto done;
        offset = best_offset;
    }
    if (offset >= size) goto done;
    while (used < size) {
        uint32_t i;
        if (!vr_poll(fs->pd)) {
            xx_mem_free(blocks);
            return false;
        }
        if (!vr_reiser_transaction(fs, first, size, offset, blocks, &id, &length) || id != expected || (uint64_t)length + 2U > size - used) break;
        for (i = 0; i < length; ++i) {
            uint32_t block = i < half ? vr_reiser_u32(blocks + 12U + (size_t)i * 4U) : vr_reiser_u32(blocks + fs->block_size + 8U + (size_t)(i - half) * 4U);
            if (!vr_reiser_overlay_put(fs, block, (uint32_t)(first + (offset + 1U + i) % size))) {
                *note = "Journal: unflushed transactions were applied only in part (memory limit).";
                goto done;
            }
        }
        ++fs->replayed_transactions;
        fs->replayed_blocks += length;
        used += (uint64_t)length + 2U;
        offset = (offset + length + 2U) % size;
        ++expected;
    }
done:
    xx_mem_free(blocks);
    return true;
}

static void vr_reiser_free(vr_reiser *fs)
{
    size_t i;
    if (!fs) return;
    for (i = 0; i < fs->dir_count; ++i) xx_str_free(fs->dirs[i].path);
    xx_mem_free(fs->dirs);
    xx_mem_free(fs->objects);
    xx_mem_free(fs->overlay);
    xx_mem_free(fs->scratch);
    xx_mem_free(fs->cache);
    xx_mem_free(fs);
}

/* `super`: the first 512 bytes of the superblock that identified the volume. */
static bool vr_reiserfs_files(Abstractformat *f, pm_stream *s, xx_pd_struct *pd, const uint8_t *super, int64_t super_at)
{
    xx_volume *volume = (xx_volume *)f;
    vr_reiser *fs = NULL;
    vr_reiser_pos pos;
    vr_reiser_key key;
    char damage[720], notes[1200], journal[224];
    const char *journal_note = "";
    const xx_var *limit;
    uint64_t reserve, size = 0;
    unsigned mode = 0;
    bool old_format = !xx_rt_memcmp(super + 52U, "ReIsErFs", 8);
    if (volume->block_size < 512U || volume->block_size > 32768U || volume->blocks < 2U || super_at < 0) goto unsupported;
    fs = (vr_reiser *)xx_mem_alloc(sizeof(*fs));
    if (!fs) goto unsupported;
    xx_mem_zero(fs, sizeof(*fs));
    fs->format = f;
    fs->stream = s;
    fs->pd = pd;
    fs->blocks = volume->blocks;
    fs->block_size = (uint32_t)volume->block_size;
    fs->root = vr_reiser_u32(super + 8U);
    fs->budget = UINT64_C(256) * 1024U * 1024U;
    limit = xx_format_resolve_extra_parameter(f, volume->parse_options, XX_META_ID_OPT_MEMORY_LIMIT);
    if (limit && xx_var_get_u64(limit) < fs->budget) fs->budget = xx_var_get_u64(limit);
    /* Work limits follow the device size. Every item is visited once as a
     * directory item or a file body and once more as the stat data of an
     * entry (at most block size / 16 entries and / 24 items per block): one
     * step each. A tree lookup is needed per object (at least 56 bytes of
     * stat data item) and per leaf that a directory or file continues into;
     * each may read a block per tree level. */
    fs->step_limit = UINT64_C(100000) + fs->blocks * (fs->block_size / 4U);
    fs->lookup_limit = UINT64_C(200000) + fs->blocks * (fs->block_size / 16U);
    fs->miss_limit = 8U * fs->lookup_limit;
    reserve = sizeof(*fs) + (uint64_t)(VR_REISER_CACHE + 1U) * fs->block_size;
    if (reserve >= fs->budget) goto unsupported;
    fs->retained = reserve;
    fs->cache = (uint8_t *)xx_mem_alloc((size_t)VR_REISER_CACHE * fs->block_size);
    fs->scratch = (uint8_t *)xx_mem_alloc(fs->block_size);
    if (!fs->cache || !fs->scratch) goto unsupported;
    if (!old_format) vr_label(volume, super + 100U, 16);

    if (!vr_reiser_journal(fs, super, &journal_note)) goto unsupported;
    if (fs->overlay_count) {
        /* The superblock is logged too: the newest copy names the tree root. */
        uint64_t block = (uint64_t)super_at / fs->block_size, logged = vr_reiser_translate(fs, block);
        size_t inside = (size_t)((uint64_t)super_at % fs->block_size);
        if (logged != block && inside + 80U <= fs->block_size && pm_read(f, (int64_t)(logged * fs->block_size), fs->scratch, fs->block_size) &&
            !xx_rt_memcmp(fs->scratch + inside + 52U, "ReIsEr", 6) && vr_reiser_u16(fs->scratch + inside + 44U) == fs->block_size)
            fs->root = vr_reiser_u32(fs->scratch + inside + 8U);
    }
    journal[0] = 0;
    if (fs->replayed_transactions)
        xx_rt_snprintf(journal, sizeof(journal), "Journal: %llu committed, unflushed transaction(s) with %llu block(s) applied in memory%s.",
                       (unsigned long long)fs->replayed_transactions, (unsigned long long)fs->replayed_blocks,
                       fs->journal_scanned ? " (header without a flushed transaction: start found by scanning the journal)" : "");

    /* The root directory is the object (1, 2). */
    if (!fs->root || fs->root >= fs->blocks || !vr_reiser_stat(fs, 1U, 2U, &pos, &key, &mode, &size) || (mode & 0xf000U) != 0x4000U) goto unsupported;
    if (!vr_reiser_walk(fs)) goto unsupported;
    damage[0] = 0;
    if (fs->exhausted || fs->truncated || fs->flooded || fs->skipped_members || fs->skipped_items || fs->skipped_records || fs->skipped_directories || fs->skipped_paths)
        xx_rt_snprintf(damage, sizeof(damage),
                       "Listing is INCOMPLETE (damaged or over a limit): %llu member(s) with unreadable stat data or body (or a directory named twice), "
                       "%llu directory item(s), %llu directory entry(ies) with a bad name, %llu directory(ies) cut short, "
                       "%llu path(s) over 4095 bytes skipped.%s%s%s\nFirst skipped at: %s\n",
                       (unsigned long long)fs->skipped_members, (unsigned long long)fs->skipped_items, (unsigned long long)fs->skipped_records,
                       (unsigned long long)fs->skipped_directories, (unsigned long long)fs->skipped_paths,
                       fs->truncated ? " Stopped at the member or memory limit." : "", fs->exhausted ? " Stopped at the work limit." : "",
                       fs->flooded ? " Stopped after 100000 skipped items." : "",
                       fs->first_skipped[0] ? fs->first_skipped : "-");
    xx_rt_snprintf(notes, sizeof(notes),
                   "%sOn-disk format: %s. %s\nFilesystem is read without mounting. Symlink targets are exported as ordinary file bytes. Special device nodes are omitted.\n",
                   damage, old_format ? "3.5" : vr_reiser_u16(super + 72U) == 0U && !xx_rt_memcmp(super + 52U, "ReIsEr3Fs", 9) ? "3.5 (non-standard journal)" : "3.6",
                   journal[0] ? journal : journal_note);
    vr_reiser_free(fs);
    volume->capability = "ReiserFS regular files, directories and symlink bytes: S+tree, direct and indirect items, sparse files, key and stat data formats 3.5 and 3.6";
    return vr_info(f, s, notes);
unsupported:
    vr_reiser_free(fs);
    if (pd && !pd->last_error && vr_poll(pd)) xx_pd_set_error(pd, 1, "Unsupported or damaged ReiserFS superblock, tree root or root directory");
    return false;
}
