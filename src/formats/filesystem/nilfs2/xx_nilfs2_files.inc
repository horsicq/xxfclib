/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * Original bounded, read-only NILFS2 traversal (no external helper).
 *
 * Supported: both superblock copies (CRC checked, the newer checkpoint wins);
 * the log named by the superblock and newer complete logs after it (segment
 * summary and data CRC, sequence number), the super root with the highest
 * position; the DAT (virtual to physical block numbers), the checkpoint file
 * and the checkpoint's ifile; direct and B-tree block mappings of any depth
 * the format allows; regular files (multi-block, sparse, empty), directories
 * of any size, names up to 255 bytes, hard links (every name is a member).
 * Symlink targets are exported as ordinary file bytes, as the other volume
 * readers do. Device nodes, FIFOs and sockets are omitted.
 * Damage: the volume is refused only when no superblock copy, super root,
 * checkpoint or root directory is usable. An unreadable inode, block map,
 * directory block or record skips that member, block or subtree; the counts
 * and the first skipped path are written to volume-info.txt.
 * A file whose size exceeds the device size is skipped as damaged.
 * Not supported: snapshots other than the current checkpoint, roll-forward of
 * fsync-only logs written after the last super root, extended attributes,
 * unknown incompatible feature flags.
 *
 * Layout (little-endian, block = 1024 << s_log_block_size):
 *   superblock at byte 1024, copy in the last full 4096-byte unit of the device;
 *   segment n starts at block n * blocks_per_segment (segment 0 at
 *   s_first_data_block); a log = segment summary, payload blocks and, with
 *   flag SR, the super root as its last block;
 *   super root: u32 sum, u16 bytes, u16 flags, u64 time, then the DAT, cpfile
 *   and sufile inodes; inode: size at 8, mode at 48, 56-byte block map at 56;
 *   block map: byte 0 bit 0 clear = six direct pointers at 8; set = B-tree
 *   root (u8 flags, u8 level, u16 children, three keys at 8, pointers at 32);
 *   B-tree block: the same header, keys at 16, pointers after the key array;
 *   DAT and ifile: group descriptor block, per-group bitmap block, entry
 *   blocks; cpfile: checkpoint n is entry n (entry 0 is the file header). */

#define VR_NILFS_CACHE 64U
#define VR_NILFS_DEPTH 128U
#define VR_NILFS_LEVELS 14U

typedef struct vr_nilfs_frame {
    uint8_t bmap[56];
    uint64_t ino, blocks, key;
    uint32_t offset;
    size_t path_length;
} vr_nilfs_frame;

typedef struct vr_nilfs {
    Abstractformat *format;
    pm_stream *stream;
    xx_pd_struct *pd;
    uint64_t blocks, budget, retained, misses, lookups, miss_limit, lookup_limit;
    uint64_t segments, first_block, cno;
    uint64_t dat_key, dat_at; /* last DAT entry block: file block + 1, physical */
    uint64_t skipped_members, skipped_blocks, skipped_records, skipped_directories, skipped_paths, skipped_depth;
    bool exhausted, truncated;
    char first_skipped[200];
    uint64_t cached[VR_NILFS_CACHE];
    uint8_t *cache, *scratch;
    vr_nilfs_frame *frames;
    uint32_t block_size, segment_blocks, seed;
    unsigned inode_size, dat_entry_size, checkpoint_size;
    uint8_t dat[56], cpfile[56], ifile[56];
    char path[4096];
} vr_nilfs;

static uint16_t vr_nilfs_u16(const uint8_t *p)
{
    return xx_data_get_u16(p, 2, 0, false);
}
static uint32_t vr_nilfs_u32(const uint8_t *p)
{
    return xx_data_get_u32(p, 4, 0, false);
}
static uint64_t vr_nilfs_u64(const uint8_t *p)
{
    return xx_data_get_u64(p, 8, 0, false);
}
/* The format's checksum is the reflected CRC-32 register seeded with
 * s_crc_seed, without the initial and final complement. */
static uint32_t vr_nilfs_crc(uint32_t crc, const void *data, size_t size)
{
    return ~xx_crc32_calc(~crc, data, size);
}

/* One block through a small direct-mapped cache. The pointer is valid until
 * the next call. Block 0 holds the primary superblock and is never a target. */
static const uint8_t *vr_nilfs_block(vr_nilfs *fs, uint64_t block)
{
    size_t slot = (size_t)(block % VR_NILFS_CACHE);
    uint8_t *data = fs->cache + slot * fs->block_size;
    if (!block || block >= fs->blocks) return NULL;
    if (fs->cached[slot] == block) return data;
    fs->cached[slot] = 0;
    if (++fs->misses > fs->miss_limit) {
        fs->exhausted = true;
        return NULL;
    }
    if (!vr_poll(fs->pd) || !pm_read(fs->format, (int64_t)(block * fs->block_size), data, fs->block_size)) return NULL;
    fs->cached[slot] = block;
    return data;
}

static bool vr_nilfs_virtual(vr_nilfs *fs, uint64_t virtual_block, uint64_t *physical);

/* Smallest mapped key >= from. Returns 1 (key and physical block set), 0 (no
 * such key) or -1 (damaged). Pointers of the DAT itself are physical; all
 * others are virtual and go through the DAT. With `leaf`, the physical block
 * of the B-tree leaf that holds the key and the key's index in it are
 * returned (0 when the key sits in the inode), so a caller can continue
 * through that leaf without a new descent. */
static int vr_nilfs_next(vr_nilfs *fs, const uint8_t *bmap, bool dat, uint64_t from, uint64_t *key, uint64_t *physical, uint64_t *leaf,
                         unsigned *leaf_index)
{
    unsigned retry;
    uint64_t pointer;
    if (leaf) *leaf = 0;
    if (++fs->lookups > fs->lookup_limit) {
        fs->exhausted = true;
        return -1;
    }
    if (!(bmap[0] & 1U)) {
        for (; from < 6U; ++from) {
            pointer = vr_nilfs_u64(bmap + 8U + (size_t)from * 8U);
            if (!pointer) continue;
            *key = from;
            if (dat) *physical = pointer;
            else if (!vr_nilfs_virtual(fs, pointer, physical)) return -1;
            return *physical && *physical < fs->blocks ? 1 : -1;
        }
        return 0;
    }
    for (retry = 0; retry < 64U; ++retry) {
        const uint8_t *keys = bmap + 8U, *pointers = bmap + 32U;
        unsigned level = bmap[1], count = vr_nilfs_u16(bmap + 2U);
        unsigned capacity = (fs->block_size - 16U) / 16U;
        uint64_t candidate = 0, node_block = 0;
        bool have_candidate = false;
        if (!level || level > VR_NILFS_LEVELS || count > 3U) return -1;
        if (!count) return 0;
        for (;;) {
            unsigned low = 0, high = count;
            const uint8_t *node;
            if (level == 1U) {
                /* first key >= from */
                while (low < high) {
                    unsigned middle = low + (high - low) / 2U;
                    if (vr_nilfs_u64(keys + (size_t)middle * 8U) < from) low = middle + 1U;
                    else high = middle;
                }
                if (low == count) break;
                *key = vr_nilfs_u64(keys + (size_t)low * 8U);
                pointer = vr_nilfs_u64(pointers + (size_t)low * 8U);
                if (*key < from || !pointer) return -1;
                if (leaf) {
                    *leaf = node_block;
                    *leaf_index = low;
                }
                if (dat) *physical = pointer;
                else if (!vr_nilfs_virtual(fs, pointer, physical)) return -1;
                return *physical && *physical < fs->blocks ? 1 : -1;
            }
            /* last child whose first key <= from (the first child otherwise) */
            while (high - low > 1U) {
                unsigned middle = low + (high - low) / 2U;
                if (vr_nilfs_u64(keys + (size_t)middle * 8U) <= from) low = middle;
                else high = middle;
            }
            if (low + 1U < count) {
                candidate = vr_nilfs_u64(keys + (size_t)(low + 1U) * 8U);
                have_candidate = true;
            }
            pointer = vr_nilfs_u64(pointers + (size_t)low * 8U);
            if (!pointer) return -1;
            if (!dat && !vr_nilfs_virtual(fs, pointer, &pointer)) return -1;
            node = vr_nilfs_block(fs, pointer);
            node_block = pointer;
            --level;
            if (!node || (node[0] & 1U) || node[1] != level) return -1;
            count = vr_nilfs_u16(node + 2U);
            if (!count || count > capacity) return -1;
            keys = node + 16U;
            pointers = keys + (size_t)capacity * 8U;
        }
        /* The leaf ends before `from`: continue with the next subtree. */
        if (!have_candidate) return 0;
        if (candidate <= from) return -1;
        from = candidate;
    }
    return -1;
}

/* Block of a persistent-object-allocator file (DAT, ifile) holding entry
 * `number`: per group one bitmap block and the entry blocks, per descriptor
 * block as many groups as it has 4-byte descriptors. */
static uint64_t vr_nilfs_entry_block(const vr_nilfs *fs, uint64_t number, unsigned entry_size, unsigned *index)
{
    uint64_t per_block = fs->block_size / entry_size;
    uint64_t per_group = (uint64_t)fs->block_size * 8U;
    uint64_t group_blocks = (per_group + per_block - 1U) / per_block + 1U;
    uint64_t groups = fs->block_size / 4U;
    uint64_t group = number / per_group, offset = number % per_group;
    *index = (unsigned)(offset % per_block);
    return group / groups * (groups * group_blocks + 1U) + 1U + group % groups * group_blocks + 1U + offset / per_block;
}

static bool vr_nilfs_virtual(vr_nilfs *fs, uint64_t virtual_block, uint64_t *physical)
{
    unsigned index;
    uint64_t block = vr_nilfs_entry_block(fs, virtual_block, fs->dat_entry_size, &index), key, at;
    const uint8_t *data;
    if (fs->dat_key == block + 1U) at = fs->dat_at;
    else {
        if (vr_nilfs_next(fs, fs->dat, true, block, &key, &at, NULL, NULL) != 1 || key != block) return false;
        fs->dat_key = block + 1U;
        fs->dat_at = at;
    }
    data = vr_nilfs_block(fs, at);
    if (!data) return false;
    *physical = vr_nilfs_u64(data + (size_t)index * fs->dat_entry_size);
    return *physical && *physical < fs->blocks;
}

static bool vr_nilfs_inode(vr_nilfs *fs, uint64_t ino, uint8_t inode[128])
{
    unsigned index;
    uint64_t block = vr_nilfs_entry_block(fs, ino, fs->inode_size, &index), key, at;
    const uint8_t *data;
    if (vr_nilfs_next(fs, fs->ifile, false, block, &key, &at, NULL, NULL) != 1 || key != block) return false;
    data = vr_nilfs_block(fs, at);
    if (!data) return false;
    xx_rt_memcpy(inode, data + (size_t)index * fs->inode_size, 128);
    return true;
}

static bool vr_nilfs_map_add(vr_nilfs *fs, mm_map *map, int64_t source, uint64_t bytes, uint64_t size)
{
    if (bytes > size - map->size) bytes = size - map->size;
    return !bytes || mm_add(fs->format, map, source, bytes);
}

typedef struct vr_nilfs_run {
    mm_map *map;
    uint64_t size, position, start, blocks;
} vr_nilfs_run;

static bool vr_nilfs_run_flush(vr_nilfs *fs, vr_nilfs_run *run)
{
    bool ok = !run->blocks || vr_nilfs_map_add(fs, run->map, (int64_t)(run->start * fs->block_size), run->blocks * fs->block_size, run->size);
    run->blocks = 0;
    return ok;
}

/* File block `key` (>= run->position) lives in `physical`. */
static bool vr_nilfs_run_block(vr_nilfs *fs, vr_nilfs_run *run, uint64_t key, uint64_t physical)
{
    if (run->blocks && (key != run->position || physical != run->start + run->blocks) && !vr_nilfs_run_flush(fs, run)) return false;
    if (key != run->position && !vr_nilfs_map_add(fs, run->map, -1, (key - run->position) * fs->block_size, run->size)) return false;
    if (!run->blocks) run->start = physical;
    ++run->blocks;
    run->position = key + 1U;
    return true;
}

/* Extent map of a file: runs of consecutive physical blocks, holes as zeros.
 * One descent finds a B-tree leaf; its remaining keys are then taken in order. */
static mm_map *vr_nilfs_map(vr_nilfs *fs, const uint8_t *bmap, uint64_t size)
{
    unsigned capacity = (fs->block_size - 16U) / 16U, index = 0;
    uint64_t blocks, key = 0, physical = 0, leaf = 0;
    vr_nilfs_run run = {0};
    int found;
    if (size > (uint64_t)INT64_MAX - fs->block_size) return NULL;
    blocks = (size + fs->block_size - 1U) / fs->block_size;
    run.size = size;
    run.map = mm_create();
    if (!run.map) return NULL;
    while (run.position < blocks) {
        found = vr_nilfs_next(fs, bmap, false, run.position, &key, &physical, &leaf, &index);
        if (found < 0 || !vr_poll(fs->pd)) goto invalid;
        if (!found || key >= blocks) break;
        if (!vr_nilfs_run_block(fs, &run, key, physical)) goto invalid;
        while (leaf && run.position < blocks) {
            const uint8_t *node = vr_nilfs_block(fs, leaf); /* may have left the cache during the DAT lookup */
            uint64_t pointer;
            if (!node || !vr_poll(fs->pd) || vr_nilfs_u16(node + 2U) > capacity) goto invalid;
            if (++index >= vr_nilfs_u16(node + 2U)) break;
            key = vr_nilfs_u64(node + 16U + (size_t)index * 8U);
            pointer = vr_nilfs_u64(node + 16U + ((size_t)capacity + index) * 8U);
            if (key < run.position || !pointer) goto invalid;
            if (key >= blocks) {
                leaf = 0;
                blocks = run.position; /* nothing mapped below the end of the file is left */
                break;
            }
            if (!vr_nilfs_virtual(fs, pointer, &physical) || !vr_nilfs_run_block(fs, &run, key, physical)) goto invalid;
        }
    }
    if (!vr_nilfs_run_flush(fs, &run)) goto invalid;
    if (run.map->size < size && !mm_add(fs->format, run.map, -1, size - run.map->size)) goto invalid;
    return run.map;
invalid:
    mm_free(run.map);
    return NULL;
}

static bool vr_nilfs_emit(vr_nilfs *fs, mm_map *map)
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
static void vr_nilfs_skip(vr_nilfs *fs, uint64_t *counter, size_t path_length)
{
    ++*counter;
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

/* Iterative directory walk: one frame per open directory, the current
 * directory block is re-read after a child directory was finished. A
 * directory block is a chain of records: u64 inode, u16 record length,
 * u8 name length, u8 type, name; records are 8-byte aligned and never cross
 * the block. Damage skips the member, the rest of the block or the rest of
 * the directory; false only for a stop request or an unusable root. */
static bool vr_nilfs_walk(vr_nilfs *fs, const uint8_t *root)
{
    unsigned depth = 1;
    bool loaded = false;
    xx_mem_zero(&fs->frames[0], sizeof(fs->frames[0]));
    xx_rt_memcpy(fs->frames[0].bmap, root + 56U, 56);
    fs->frames[0].ino = 2U;
    fs->frames[0].blocks = vr_nilfs_u64(root + 8U) / fs->block_size;
    while (depth && !fs->exhausted && !fs->truncated) {
        vr_nilfs_frame *frame = &fs->frames[depth - 1U];
        const uint8_t *entry;
        uint8_t inode[128];
        uint64_t ino, size;
        uint32_t record;
        size_t length, start, end, i;
        unsigned mode;
        bool bad_name = false;
        if (!vr_poll(fs->pd)) return false;
        if (loaded && frame->offset >= fs->block_size) {
            ++frame->key;
            frame->offset = 0;
            loaded = false;
        }
        if (!loaded) {
            uint64_t key = 0, physical = 0;
            const uint8_t *data;
            int found = frame->key < frame->blocks ? vr_nilfs_next(fs, frame->bmap, false, frame->key, &key, &physical, NULL, NULL) : 0;
            if (found < 0) {
                /* The block map cannot be followed any further. */
                if (!vr_poll(fs->pd) || (depth == 1U && !fs->stream->count && !frame->key && !frame->offset)) return false;
                vr_nilfs_skip(fs, &fs->skipped_directories, frame->path_length);
                --depth;
                continue;
            }
            if (!found || key >= frame->blocks) {
                --depth;
                continue;
            }
            if (key != frame->key) {
                frame->key = key;
                frame->offset = 0;
            }
            data = vr_nilfs_block(fs, physical);
            if (!data) {
                if (!vr_poll(fs->pd)) return false;
                vr_nilfs_skip(fs, &fs->skipped_blocks, frame->path_length);
                ++frame->key;
                frame->offset = 0;
                continue;
            }
            xx_rt_memcpy(fs->scratch, data, fs->block_size);
            loaded = true;
            if (frame->offset >= fs->block_size) continue;
        }
        entry = fs->scratch + frame->offset;
        record = fs->block_size - frame->offset >= 12U ? vr_nilfs_u16(entry + 8U) : 0;
        length = record ? entry[10] : 0;
        if (record == 65535U && fs->block_size == 65536U) record = 65536U;
        if (record < 12U || (record & 7U) || record > fs->block_size - frame->offset || ((12U + length + 7U) & ~(size_t)7U) > record) {
            /* The chain is broken: the rest of this block cannot be parsed. */
            vr_nilfs_skip(fs, &fs->skipped_blocks, frame->path_length);
            frame->offset = fs->block_size;
            continue;
        }
        ino = vr_nilfs_u64(entry);
        frame->offset += record;
        if (!ino || (length == 1U && entry[12] == '.') || (length == 2U && entry[12] == '.' && entry[13] == '.')) continue;
        start = frame->path_length + (frame->path_length ? 1U : 0U);
        end = start + length;
        for (i = 0; i < length; ++i)
            if (!entry[12U + i] || entry[12U + i] == '/') bad_name = true;
        if (!length || bad_name) {
            vr_nilfs_skip(fs, &fs->skipped_records, frame->path_length);
            continue;
        }
        if (end >= sizeof(fs->path)) {
            vr_nilfs_skip(fs, &fs->skipped_paths, frame->path_length);
            continue;
        }
        if (frame->path_length) fs->path[frame->path_length] = '/';
        for (i = 0; i < length; ++i) {
            char c = (char)entry[12U + i];
            /* A backslash or a trailing dot/space would change the path on Windows. */
            if (c == '\\' || (i + 1U == length && (c == '.' || c == ' '))) c = '_';
            fs->path[start + i] = c;
        }
        fs->path[end] = 0;
        if (!vr_nilfs_inode(fs, ino, inode)) {
            if (!vr_poll(fs->pd)) return false;
            vr_nilfs_skip(fs, &fs->skipped_members, end);
            continue;
        }
        mode = vr_nilfs_u16(inode + 48U) & 0xf000U;
        size = vr_nilfs_u64(inode + 8U);
        if (mode == 0x4000U) {
            vr_nilfs_frame *child;
            bool cycle = false;
            for (i = 0; i < depth; ++i)
                if (fs->frames[i].ino == ino) cycle = true;
            if (cycle) {
                vr_nilfs_skip(fs, &fs->skipped_members, end);
                continue;
            }
            if (depth >= VR_NILFS_DEPTH) {
                vr_nilfs_skip(fs, &fs->skipped_depth, end);
                continue;
            }
            if (!vr_nilfs_emit(fs, NULL)) {
                fs->truncated = true;
                break;
            }
            child = &fs->frames[depth++];
            xx_mem_zero(child, sizeof(*child));
            xx_rt_memcpy(child->bmap, inode + 56U, 56);
            child->ino = ino;
            child->blocks = size / fs->block_size;
            child->path_length = end;
            loaded = false;
        } else if (mode == 0x8000U || mode == 0xa000U) {
            /* A size beyond the device is taken as damage (as the ext reader
             * does): such a member would be zeros without end. */
            mm_map *map = (mode == 0xa000U && size > fs->block_size) || size > fs->blocks * fs->block_size ? NULL : vr_nilfs_map(fs, inode + 56U, size);
            if (!map) {
                if (!vr_poll(fs->pd)) return false;
                vr_nilfs_skip(fs, &fs->skipped_members, end);
                continue;
            }
            if (!vr_nilfs_emit(fs, map)) {
                fs->truncated = true;
                break;
            }
        } else if (mode != 0x1000U && mode != 0x2000U && mode != 0x6000U && mode != 0xc000U) {
            vr_nilfs_skip(fs, &fs->skipped_members, end); /* not an inode in use */
        }
    }
    return vr_poll(fs->pd);
}

/* A superblock copy: magic, sane size, CRC over s_bytes with s_sum as zero. */
static bool vr_nilfs_super(Abstractformat *f, int64_t at, uint8_t *super, uint64_t block_size)
{
    static const uint8_t zero[4] = {0};
    unsigned bytes;
    uint32_t crc, log;
    if (!pm_read(f, at, super, 1024) || vr_nilfs_u16(super + 6U) != 0x3434U) return false;
    bytes = vr_nilfs_u16(super + 8U);
    log = vr_nilfs_u32(super + 20U);
    if (bytes < 152U || bytes > 1024U || log > 6U || (UINT64_C(1024) << log) != block_size) return false;
    crc = vr_nilfs_crc(vr_nilfs_u32(super + 12U), super, 16U);
    crc = vr_nilfs_crc(crc, zero, 4U);
    crc = vr_nilfs_crc(crc, super + 20U, bytes - 20U);
    if (crc != vr_nilfs_u32(super + 16U)) return false;
    /* s_feature_compat, _compat_ro and _incompat are the last three u64 of the
     * 280-byte superblock (256, 264, 272). No incompatible feature is known
     * to the layout read here. */
    return bytes < 280U || !vr_nilfs_u64(super + 272U);
}

/* CRC of the byte range [at, at + size) of the device. */
static bool vr_nilfs_range_crc(vr_nilfs *fs, uint64_t at, uint64_t size, uint32_t *crc)
{
    uint32_t value = fs->seed;
    while (size) {
        size_t part = size > fs->block_size ? fs->block_size : (size_t)size;
        if (!vr_poll(fs->pd) || !pm_read(fs->format, (int64_t)at, fs->scratch, part)) return false;
        value = vr_nilfs_crc(value, fs->scratch, part);
        at += part;
        size -= part;
    }
    *crc = value;
    return true;
}

typedef struct vr_nilfs_log {
    uint64_t next, cno;
    uint32_t blocks;
    unsigned flags;
    bool has_cno;
} vr_nilfs_log;

/* Segment summary at block `at`: magic 0x1eaffa11, the expected sequence
 * number, the log inside its segment, the summary CRC (from byte 8 to
 * ss_sumbytes) and optionally the data CRC (from byte 4 to the log's end). */
static bool vr_nilfs_summary(vr_nilfs *fs, uint64_t at, uint64_t sequence, bool check_data, vr_nilfs_log *log)
{
    uint8_t head[64];
    uint64_t segment = at / fs->segment_blocks, start, end;
    uint32_t sum_bytes, crc;
    unsigned bytes;
    if (segment >= fs->segments) return false;
    start = segment ? segment * fs->segment_blocks : fs->first_block;
    end = (segment + 1U) * fs->segment_blocks;
    if (at < start || !pm_read(fs->format, (int64_t)(at * fs->block_size), head, sizeof(head)) || vr_nilfs_u32(head + 8U) != UINT32_C(0x1eaffa11)) return false;
    bytes = vr_nilfs_u16(head + 12U);
    log->flags = vr_nilfs_u16(head + 14U);
    log->next = vr_nilfs_u64(head + 32U);
    log->blocks = vr_nilfs_u32(head + 40U);
    sum_bytes = vr_nilfs_u32(head + 48U);
    log->has_cno = bytes >= 64U;
    log->cno = log->has_cno ? vr_nilfs_u64(head + 56U) : 0;
    if (bytes < 56U || bytes > fs->block_size || vr_nilfs_u64(head + 16U) != sequence || log->blocks < 2U || log->blocks > end - at ||
        sum_bytes < bytes || sum_bytes > (uint64_t)log->blocks * fs->block_size) return false;
    if (!vr_nilfs_range_crc(fs, at * fs->block_size + 8U, sum_bytes - 8U, &crc) || crc != vr_nilfs_u32(head + 4U)) return false;
    if (check_data && (!vr_nilfs_range_crc(fs, at * fs->block_size + 4U, (uint64_t)log->blocks * fs->block_size - 4U, &crc) || crc != vr_nilfs_u32(head))) return false;
    return true;
}

/* Super root in the last block of a log; copies the DAT and cpfile maps. */
static bool vr_nilfs_super_root(vr_nilfs *fs, uint64_t at, const vr_nilfs_log *log)
{
    unsigned bytes;
    if (!(log->flags & 4U) || !pm_read(fs->format, (int64_t)((at + log->blocks - 1U) * fs->block_size), fs->scratch, fs->block_size)) return false;
    bytes = vr_nilfs_u16(fs->scratch + 4U);
    if (bytes < 16U + 3U * fs->inode_size || bytes > fs->block_size ||
        vr_nilfs_crc(fs->seed, fs->scratch + 4U, bytes - 4U) != vr_nilfs_u32(fs->scratch)) return false;
    xx_rt_memcpy(fs->dat, fs->scratch + 16U + 56U, 56);
    xx_rt_memcpy(fs->cpfile, fs->scratch + 16U + fs->inode_size + 56U, 56);
    return true;
}

/* The checkpoint entry `cno` of the cpfile gives the ifile; then the root
 * directory inode (number 2) must be readable. */
static bool vr_nilfs_checkpoint(vr_nilfs *fs, uint8_t root[128])
{
    uint64_t per_block = fs->block_size / fs->checkpoint_size, key, at;
    const uint8_t *data;
    if (vr_nilfs_next(fs, fs->cpfile, false, fs->cno / per_block, &key, &at, NULL, NULL) != 1 || key != fs->cno / per_block) return false;
    data = vr_nilfs_block(fs, at);
    if (!data) return false;
    data += (size_t)(fs->cno % per_block) * fs->checkpoint_size;
    /* cp_flags bit 1: invalid (deleted) checkpoint; cp_cno at 24. */
    if ((vr_nilfs_u32(data) & 2U) || vr_nilfs_u64(data + 24U) != fs->cno) return false;
    xx_rt_memcpy(fs->ifile, data + 64U + 56U, 56);
    return vr_nilfs_inode(fs, 2U, root) && (vr_nilfs_u16(root + 48U) & 0xf000U) == 0x4000U;
}

/* A newer super root whose summary carries no checkpoint number (ss_bytes <
 * 64). Checkpoint numbers are handed out one by one and every cpfile entry
 * stores its own number (cp_cno), so the entries after the previous
 * checkpoint are probed and the highest valid one is taken. */
static bool vr_nilfs_checkpoint_after(vr_nilfs *fs, uint64_t previous, uint8_t root[128])
{
    uint8_t ifile[56], found_root[128];
    uint64_t best = 0, step;
    unsigned misses = 0;
    for (step = 1; step <= 1024U && misses < 64U && previous + step > previous; ++step) {
        fs->cno = previous + step;
        if (vr_nilfs_checkpoint(fs, found_root)) {
            best = fs->cno;
            misses = 0;
            xx_rt_memcpy(ifile, fs->ifile, 56);
            xx_rt_memcpy(root, found_root, 128);
        } else if (!vr_poll(fs->pd) || fs->exhausted) return false;
        else ++misses;
    }
    if (!best) return false;
    fs->cno = best;
    xx_rt_memcpy(fs->ifile, ifile, 56);
    return true;
}

/* Current state for one superblock copy: the log named by it, then every
 * newer complete log (same or next sequence number); the last readable super
 * root with a usable checkpoint wins. The scan ends at the first block that
 * is not a complete log of the expected sequence and reads no more blocks
 * than the device has. */
static bool vr_nilfs_mount(vr_nilfs *fs, const uint8_t *super, uint8_t root[128])
{
    vr_nilfs_log log;
    uint64_t at = vr_nilfs_u64(super + 64U), sequence = vr_nilfs_u64(super + 72U), scanned = 0;
    uint8_t dat[56], cpfile[56], ifile[56], best_root[128];
    uint64_t cno;
    fs->seed = vr_nilfs_u32(super + 12U);
    fs->segments = vr_nilfs_u64(super + 24U);
    fs->first_block = vr_nilfs_u64(super + 40U);
    fs->segment_blocks = vr_nilfs_u32(super + 48U);
    fs->inode_size = vr_nilfs_u16(super + 144U);
    fs->dat_entry_size = vr_nilfs_u16(super + 146U);
    fs->checkpoint_size = vr_nilfs_u16(super + 148U);
    fs->cno = vr_nilfs_u64(super + 56U);
    fs->dat_key = 0;
    if (fs->segment_blocks < 16U || !fs->segments || fs->segments > fs->blocks / fs->segment_blocks || !fs->first_block ||
        fs->first_block >= fs->segment_blocks || fs->inode_size < 128U || fs->inode_size > (fs->block_size - 16U) / 3U ||
        fs->dat_entry_size < 8U || fs->dat_entry_size > fs->block_size || fs->checkpoint_size < 64U + 128U ||
        fs->checkpoint_size > fs->block_size) return false;
    if (!vr_nilfs_summary(fs, at, sequence, false, &log) || !vr_nilfs_super_root(fs, at, &log) || !vr_nilfs_checkpoint(fs, root)) return false;
    for (;;) {
        uint64_t end = (at / fs->segment_blocks + 1U) * fs->segment_blocks, next = at + log.blocks;
        if (end - next < 2U) {
            /* The segment is full: the summary names the next segment. */
            next = log.next;
            ++sequence;
            if (next >= fs->segments * fs->segment_blocks || (next != fs->first_block && next % fs->segment_blocks)) break;
        }
        if (!vr_poll(fs->pd)) return false;
        if (!vr_nilfs_summary(fs, next, sequence, true, &log)) break;
        at = next;
        scanned += log.blocks;
        if (scanned > fs->blocks) break; /* every block at most once */
        if (!(log.flags & 4U)) continue;
        /* Keep the previous state when the newer super root is not usable. */
        xx_rt_memcpy(dat, fs->dat, 56);
        xx_rt_memcpy(cpfile, fs->cpfile, 56);
        xx_rt_memcpy(ifile, fs->ifile, 56);
        xx_rt_memcpy(best_root, root, 128);
        cno = fs->cno;
        fs->cno = log.cno;
        fs->dat_key = 0;
        if (!vr_nilfs_super_root(fs, at, &log) || !(log.has_cno ? vr_nilfs_checkpoint(fs, root) : vr_nilfs_checkpoint_after(fs, cno, root))) {
            xx_rt_memcpy(fs->dat, dat, 56);
            xx_rt_memcpy(fs->cpfile, cpfile, 56);
            xx_rt_memcpy(fs->ifile, ifile, 56);
            xx_rt_memcpy(root, best_root, 128);
            fs->cno = cno;
            fs->dat_key = 0;
            if (!vr_poll(fs->pd)) return false;
        }
    }
    return vr_poll(fs->pd);
}

static bool vr_nilfs2_files(Abstractformat *f, pm_stream *s, xx_pd_struct *pd, const uint8_t *primary)
{
    xx_volume *volume = (xx_volume *)f;
    vr_nilfs *fs = NULL;
    uint8_t supers[2][1024], root[128];
    bool valid[2], ok = false;
    char damage[640], notes[896];
    const xx_var *limit;
    uint64_t device, reserve;
    unsigned first, i;
    if (volume->block_size < 1024U || volume->block_size > 65536U || !volume->blocks) goto unsupported;
    fs = (vr_nilfs *)xx_mem_alloc(sizeof(*fs));
    if (!fs) goto unsupported;
    xx_mem_zero(fs, sizeof(*fs));
    fs->format = f;
    fs->stream = s;
    fs->pd = pd;
    fs->blocks = volume->blocks;
    fs->block_size = (uint32_t)volume->block_size;
    fs->budget = UINT64_C(256) * 1024U * 1024U;
    limit = xx_format_resolve_extra_parameter(f, volume->parse_options, XX_META_ID_OPT_MEMORY_LIMIT);
    if (limit && xx_var_get_u64(limit) < fs->budget) fs->budget = xx_var_get_u64(limit);
    /* Work limits grow with the device: a healthy volume needs a few block
     * reads and lookups per block it holds. (The member-size option is
     * applied per member when it is extracted.) */
    fs->miss_limit = UINT64_C(4000000) + 16U * fs->blocks;
    fs->lookup_limit = UINT64_C(0x8000000) + 64U * fs->blocks;
    reserve = sizeof(*fs) + (uint64_t)(VR_NILFS_CACHE + 1U) * fs->block_size + VR_NILFS_DEPTH * sizeof(vr_nilfs_frame);
    if (reserve >= fs->budget) goto unsupported;
    fs->retained = reserve;
    fs->cache = (uint8_t *)xx_mem_alloc((size_t)VR_NILFS_CACHE * fs->block_size);
    fs->scratch = (uint8_t *)xx_mem_alloc(fs->block_size);
    fs->frames = (vr_nilfs_frame *)xx_mem_alloc(VR_NILFS_DEPTH * sizeof(vr_nilfs_frame));
    if (!fs->cache || !fs->scratch || !fs->frames) goto unsupported;

    /* Primary copy at 1024; the second copy sits in the last full 4096-byte
     * unit of the device size recorded in the primary. */
    device = vr_nilfs_u64(primary + 32U);
    valid[0] = vr_nilfs_super(f, 1024, supers[0], fs->block_size);
    valid[1] = device >= 8192U && device <= (uint64_t)pm_available(f) &&
               vr_nilfs_super(f, (int64_t)(((device >> 12u) - 1U) << 12u), supers[1], fs->block_size);
    first = valid[1] && (!valid[0] || vr_nilfs_u64(supers[1] + 56U) > vr_nilfs_u64(supers[0] + 56U)) ? 1U : 0U;
    for (i = 0; i < 2U && !ok; ++i) {
        unsigned copy = i ? 1U - first : first;
        if (!valid[copy] || !vr_poll(pd)) continue;
        if (vr_nilfs_mount(fs, supers[copy], root)) {
            ok = true;
            vr_label(volume, supers[copy] + 168U, 80);
        }
    }
    if (!ok || !vr_nilfs_walk(fs, root)) goto unsupported;
    damage[0] = 0;
    if (fs->exhausted || fs->truncated || fs->skipped_members || fs->skipped_blocks || fs->skipped_records || fs->skipped_directories ||
        fs->skipped_paths || fs->skipped_depth)
        xx_rt_snprintf(damage, sizeof(damage),
                       "Listing is INCOMPLETE (damaged or over a limit): %llu member(s) with an unreadable inode or block map, "
                       "%llu directory block(s), %llu directory record(s) with a bad name, %llu directory(ies) cut short, "
                       "%llu path(s) over 4095 bytes, %llu directory(ies) nested deeper than 127 skipped.%s%s\nFirst skipped at: %s\n",
                       (unsigned long long)fs->skipped_members, (unsigned long long)fs->skipped_blocks, (unsigned long long)fs->skipped_records,
                       (unsigned long long)fs->skipped_directories, (unsigned long long)fs->skipped_paths, (unsigned long long)fs->skipped_depth,
                       fs->truncated ? " Stopped at the member or memory limit." : "", fs->exhausted ? " Stopped at the work limit." : "",
                       fs->first_skipped[0] ? fs->first_skipped : "-");
    xx_rt_snprintf(notes, sizeof(notes), "%sFilesystem is read without mounting; fsync-only logs after the last super root are not replayed. Symlink targets are exported as ordinary file bytes. Special device nodes are omitted.\n", damage);
    xx_mem_free(fs->frames);
    xx_mem_free(fs->scratch);
    xx_mem_free(fs->cache);
    xx_mem_free(fs);
    volume->capability = "NILFS2 regular files, directories and symlink bytes of the current checkpoint: direct and B-tree block maps, sparse files";
    return vr_info(f, s, notes);
unsupported:
    if (fs) {
        xx_mem_free(fs->frames);
        xx_mem_free(fs->scratch);
        xx_mem_free(fs->cache);
        xx_mem_free(fs);
    }
    if (pd && !pd->last_error && vr_poll(pd)) xx_pd_set_error(pd, 1, "Unsupported or damaged NILFS2 checkpoint, directory or block mapping");
    return false;
}
