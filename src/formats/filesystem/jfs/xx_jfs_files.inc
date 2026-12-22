/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * Native read-only Linux JFS (JFS1) lister (no external helper), written from
 * the published on-disk layout ("JFS Layout", IBM) and the test images.
 *
 * Supported: aggregate block sizes 512..4096; the fileset inode map (inode 16
 * of the aggregate inode table, primary copy, secondary as fallback) with its
 * IAG pages and inode extents; extent trees (xtree: root in the inode,
 * internal and leaf pages) for regular files of any size, holes and
 * allocated-but-not-recorded extents read as zeros; directories (dtree: root
 * in the inode, internal and leaf pages, sibling chain) with names of up to
 * 255 UCS-2 units in both slot layouts (with and without the directory index
 * field); symlinks stored in the inode and in extents; hard links (every name
 * gets the file bytes). Symlink targets are exported as ordinary file bytes,
 * as in the other volume readers.
 * Names: Linux stores the bytes of a UTF-8 name one per UCS-2 unit unless
 * the volume is mounted with iocharset=utf8; a name whose units are all below
 * 256 and form valid multi-byte UTF-8 is taken as such bytes, everything else
 * is converted from UTF-16.
 * Not supported: journal replay (the log is not read), compressed extents
 * (OS/2), extended attributes, ACLs, special files (left out and counted),
 * files larger than the volume (listed, not extracted).
 * Every extent is range-checked, page reads are budgeted and directories are
 * walked from a queue with a visited set. */
#define VR_JFS_PAGE 4096U
#define VR_JFS_INODE 512U
#define VR_JFS_TREE_AT 224U /* xtree / dtree root inside the inode, 288 bytes */

typedef struct vr_jfs_extent {
    uint64_t offset, address, length; /* blocks */
} vr_jfs_extent;

typedef struct vr_jfs {
    vw_walk walk;
    uint64_t blocks, bytes, reads, read_budget, iag_cached;
    uint32_t block_size;
    bool dir_index;
    vr_jfs_extent *imap; /* extents of the fileset inode map file */
    size_t imap_count, imap_capacity;
    uint8_t *iag, *xpage, *dpage; /* one 4 KiB page each */
    uint8_t inode[VR_JFS_INODE];
} vr_jfs;

/* callback of the extent-tree walk: one extent in ascending file order */
typedef bool (*vr_jfs_extent_fn)(vr_jfs *fs, void *context, uint64_t offset, uint64_t address, uint32_t length, unsigned flag);

/* pxd: 24-bit length and 40-bit address, both in aggregate blocks */
static uint32_t vr_jfs_pxd_length(const uint8_t *p)
{
    return xx_data_get_u32(p, 4, 0, false) & 0xffffffU;
}
static uint64_t vr_jfs_pxd_address(const uint8_t *p)
{
    return ((uint64_t)p[3] << 32u) | xx_data_get_u32(p + 4U, 4, 0, false);
}

static bool vr_jfs_read(vr_jfs *fs, uint64_t at, uint8_t *bytes, size_t size)
{
    if (fs->reads >= fs->read_budget || !vr_poll(fs->walk.pd)) {
        fs->walk.fatal = true;
        return false;
    }
    if (at > fs->bytes || size > fs->bytes - at) return false;
    ++fs->reads;
    return pm_read(fs->walk.format, (int64_t)at, bytes, size);
}

/* Sibling chains are followed with Brent's cycle check: the address is
 * compared with one remembered at doubling distances. */
typedef struct vr_jfs_chain {
    uint64_t mark, steps, lap;
} vr_jfs_chain;
static bool vr_jfs_chain_step(vr_jfs_chain *chain, uint64_t address)
{
    if (chain->lap && address == chain->mark) return false;
    if (!chain->lap) chain->lap = 1;
    if (++chain->steps >= chain->lap) {
        chain->mark = address;
        chain->steps = 0;
        chain->lap *= 2U;
    }
    return true;
}

/* Walk an extent tree from its 288-byte root. Pages are 4 KiB: a 32-byte
 * header (next, prev, flag, next free index) and 16-byte extent slots from
 * index 2. Go down the leftmost children, then along the leaf sibling chain. */
static bool vr_jfs_xtree(vr_jfs *fs, const uint8_t *root, vr_jfs_extent_fn fn, void *context)
{
    const uint8_t *page = root;
    unsigned slots = 18U, depth = 0;
    vr_jfs_chain chain = {0, 0, 0};
    for (;;) {
        /* next free index and slot count of this page (the root of a file has fewer than 18 slots) */
        unsigned flag = page[16], next = xx_data_get_u16(page + 18U, 2, 0, false), limit = xx_data_get_u16(page + 20U, 2, 0, false);
        bool leaf = page != root && (flag & 0x02U);
        uint64_t address;
        if (next < 2U || next > slots || next > limit) return false;
        if (flag & 0x02U) { /* leaf */
            for (unsigned i = 2U; i < next; ++i) {
                const uint8_t *slot = page + i * 16U;
                if (!fn(fs, context, ((uint64_t)slot[3] << 32u) | xx_data_get_u32(slot + 4U, 4, 0, false), vr_jfs_pxd_address(slot + 8U),
                        vr_jfs_pxd_length(slot + 8U), slot[0]))
                    return false;
            }
            if (page == root) return true;
            address = xx_data_get_u64(page, 8, 0, false);
            if (!address) return true;
        } else {
            if (!(flag & 0x04U) || ++depth > 16U) return false;
            if (next == 2U) return true; /* empty tree */
            address = vr_jfs_pxd_address(page + 2U * 16U + 8U);
        }
        if (!address || address >= fs->blocks || !vr_jfs_chain_step(&chain, address) || !vr_jfs_read(fs, address * fs->block_size, fs->xpage, VR_JFS_PAGE)) return false;
        if (leaf && !(fs->xpage[16] & 0x02U)) return false; /* a leaf's sibling is a leaf */
        page = fs->xpage;
        slots = VR_JFS_PAGE / 16U;
    }
}

static bool vr_jfs_extent_valid(const vr_jfs *fs, uint64_t address, uint32_t length)
{
    return length && address && address < fs->blocks && length <= fs->blocks - address;
}

static bool vr_jfs_imap_extent(vr_jfs *fs, void *context, uint64_t offset, uint64_t address, uint32_t length, unsigned flag)
{
    (void)context;
    (void)flag;
    if (!vr_jfs_extent_valid(fs, address, length)) return false;
    if (fs->imap_count == fs->imap_capacity) {
        size_t capacity = fs->imap_capacity ? fs->imap_capacity * 2U : 16U;
        vr_jfs_extent *next;
        if (capacity > (size_t)1 << 20u || !vw_charge(&fs->walk, (uint64_t)(capacity - fs->imap_capacity) * sizeof(*next))) return false;
        next = (vr_jfs_extent *)xx_mem_realloc(fs->imap, capacity * sizeof(*next));
        if (!next) {
            fs->walk.fatal = true;
            return false;
        }
        fs->imap = next;
        fs->imap_capacity = capacity;
    }
    fs->imap[fs->imap_count].offset = offset;
    fs->imap[fs->imap_count].address = address;
    fs->imap[fs->imap_count++].length = length;
    return true;
}

/* Read a fileset inode: inode number = IAG number (4096 inodes each), extent
 * (32 inodes each) and index. IAG n is page n + 1 of the inode map file; its
 * extent table starts at byte 3072. */
static bool vr_jfs_inode(vr_jfs *fs, uint64_t ino, uint8_t *bytes, uint64_t *where)
{
    uint64_t iag = ino >> 12u, at = (iag + 1U) * VR_JFS_PAGE, address;
    const uint8_t *pxd;
    uint32_t length;
    if (ino > UINT32_MAX) return false;
    if (fs->iag_cached != iag) {
        size_t low = 0, high = fs->imap_count;
        fs->iag_cached = UINT64_MAX;
        while (low < high) { /* last extent that starts at or before the page; the tree is sorted */
            size_t middle = low + (high - low) / 2U;
            if (fs->imap[middle].offset * fs->block_size <= at) low = middle + 1U;
            else high = middle;
        }
        if (!low) return false;
        --low;
        if (fs->imap[low].length * fs->block_size < VR_JFS_PAGE ||
            at - fs->imap[low].offset * fs->block_size > fs->imap[low].length * fs->block_size - VR_JFS_PAGE ||
            !vr_jfs_read(fs, fs->imap[low].address * fs->block_size + (at - fs->imap[low].offset * fs->block_size), fs->iag, VR_JFS_PAGE) ||
            xx_data_get_u32(fs->iag + 8U, 4, 0, false) != iag)
            return false;
        fs->iag_cached = iag;
    }
    pxd = fs->iag + 3072U + (size_t)((ino >> 5u) & 127U) * 8U;
    length = vr_jfs_pxd_length(pxd);
    address = vr_jfs_pxd_address(pxd);
    if (!vr_jfs_extent_valid(fs, address, length) || (uint64_t)length * fs->block_size < 32U * VR_JFS_INODE) return false;
    at = address * fs->block_size + (ino & 31U) * VR_JFS_INODE;
    if (!vr_jfs_read(fs, at, bytes, VR_JFS_INODE) || xx_data_get_u32(bytes + 8U, 4, 0, false) != ino || xx_data_get_u32(bytes + 4U, 4, 0, false) != 16U) return false;
    if (where) *where = at;
    return true;
}

typedef struct vr_jfs_file {
    mm_map *map;
    uint64_t size;
} vr_jfs_file;

static bool vr_jfs_file_extent(vr_jfs *fs, void *context, uint64_t offset, uint64_t address, uint32_t length, unsigned flag)
{
    vr_jfs_file *file = (vr_jfs_file *)context;
    uint64_t start, bytes;
    if (!vr_jfs_extent_valid(fs, address, length) || (flag & 0x04U)) return false; /* 0x04: compressed extent */
    start = offset * fs->block_size;
    if (start < file->map->size) return false; /* extents come in ascending order and do not overlap */
    if (start >= file->size) return true; /* allocated beyond EOF */
    if (start > file->map->size && !vw_map_add(&fs->walk, file->map, -1, start - file->map->size)) return false;
    bytes = (uint64_t)length * fs->block_size;
    if (bytes > file->size - start) bytes = file->size - start;
    /* 0x08: allocated but never written, reads as zeros */
    return vw_map_add(&fs->walk, file->map, (flag & 0x08U) ? -1 : (int64_t)(address * fs->block_size), bytes);
}

/* Regular file or symlink of w->path; `inode` is its 512 bytes at byte
 * `where`. False without `fatal`: its extent tree is damaged. */
static bool vr_jfs_file_emit(vr_jfs *fs, const uint8_t *inode, uint64_t where, bool symlink)
{
    vr_jfs_file file;
    file.size = xx_data_get_u64(inode + 24U, 8, 0, false);
    if (file.size > fs->bytes) return vw_emit_oversize(&fs->walk, file.size);
    file.map = mm_create();
    if (!file.map) {
        fs->walk.fatal = true;
        return false;
    }
    if (symlink && file.size < 256U) {
        /* Fast symlink: the target is in the inode, after the 32 bytes that
         * precede it in the tree-root area. */
        if (!vw_map_add(&fs->walk, file.map, (int64_t)(where + 256U), file.size)) goto invalid;
    } else if (!vr_jfs_xtree(fs, inode + VR_JFS_TREE_AT, vr_jfs_file_extent, &file)) goto invalid;
    if (file.map->size < file.size && !vw_map_add(&fs->walk, file.map, -1, file.size - file.map->size)) goto invalid;
    return vw_emit(&fs->walk, file.map);
invalid:
    mm_free(file.map);
    return false;
}

/* UCS-2 units of a name to UTF-8 (see the header comment about Linux names). */
static size_t vr_jfs_name(const uint16_t *units, size_t count, uint8_t *out)
{
    size_t n = 0, i, follow = 0;
    unsigned low = 0x80U, high = 0xbfU; /* allowed range of the next continuation byte */
    bool bytes = true, multi = false;
    /* Strict UTF-8: no overlong forms (C0, C1, E0 80-9F, F0 80-8F), no
     * surrogates (ED A0-BF), nothing above U+10FFFF (F4 90+, F5+). */
    for (i = 0; i < count && bytes; ++i) {
        unsigned c = units[i];
        if (c > 255U) bytes = false;
        else if (follow) {
            if (c < low || c > high) bytes = false;
            low = 0x80U;
            high = 0xbfU;
            --follow;
        } else if (c >= 0x80U) {
            multi = true;
            if (c >= 0xc2U && c < 0xe0U) follow = 1;
            else if (c >= 0xe0U && c < 0xf0U) {
                follow = 2;
                if (c == 0xe0U) low = 0xa0U;
                if (c == 0xedU) high = 0x9fU;
            } else if (c >= 0xf0U && c < 0xf5U) {
                follow = 3;
                if (c == 0xf0U) low = 0x90U;
                if (c == 0xf4U) high = 0x8fU;
            } else bytes = false;
        }
    }
    if (bytes && multi && !follow) {
        for (i = 0; i < count; ++i) out[n++] = (uint8_t)units[i];
        return n;
    }
    for (i = 0; i < count; ++i) {
        uint32_t c = units[i];
        if (c >= 0xd800U && c < 0xdc00U && i + 1U < count && units[i + 1U] >= 0xdc00U && units[i + 1U] < 0xe000U) {
            c = 0x10000U + ((c - 0xd800U) << 10u) + (units[++i] - 0xdc00U);
        } else if (c >= 0xd800U && c < 0xe000U) c = 0xfffdU; /* lone surrogate */
        if (c < 0x80U) out[n++] = (uint8_t)c;
        else if (c < 0x800U) {
            out[n++] = (uint8_t)(0xc0U | (c >> 6u));
            out[n++] = (uint8_t)(0x80U | (c & 63U));
        } else if (c < 0x10000U) {
            out[n++] = (uint8_t)(0xe0U | (c >> 12u));
            out[n++] = (uint8_t)(0x80U | ((c >> 6u) & 63U));
            out[n++] = (uint8_t)(0x80U | (c & 63U));
        } else {
            out[n++] = (uint8_t)(0xf0U | (c >> 18u));
            out[n++] = (uint8_t)(0x80U | ((c >> 12u) & 63U));
            out[n++] = (uint8_t)(0x80U | ((c >> 6u) & 63U));
            out[n++] = (uint8_t)(0x80U | (c & 63U));
        }
    }
    return n;
}

/* One leaf entry: inode, next slot, name length, the first 11 units (13
 * without the index field); the rest in chained 32-byte slots of 15 units. */
static bool vr_jfs_leaf_entry(vr_jfs *fs, const uint8_t *page, unsigned slots, unsigned index)
{
    const uint8_t *slot = page + index * 32U;
    uint16_t units[255];
    uint8_t name[768];
    unsigned length = slot[5], head = fs->dir_index ? 11U : 13U, done = 0, i;
    int next = (int8_t)slot[4];
    if (!length) {
        ++fs->walk.omitted_names;
        return true;
    }
    for (i = 0; i < head && done < length; ++i) units[done++] = xx_data_get_u16(slot + 6U + i * 2U, 2, 0, false);
    while (done < length) {
        const uint8_t *more;
        if (next < 1 || (unsigned)next >= slots) { /* broken chain: leave the entry out */
            ++fs->walk.omitted_names;
            return true;
        }
        more = page + (unsigned)next * 32U;
        next = (int8_t)more[0];
        for (i = 0; i < 15U && done < length; ++i) units[done++] = xx_data_get_u16(more + 2U + i * 2U, 2, 0, false);
    }
    return vw_entry_add(&fs->walk, xx_data_get_u32(slot, 4, 0, false), name, vr_jfs_name(units, length, name));
}

/* Collect the entries of a directory tree whose 288-byte root (9 slots of 32
 * bytes) is in the inode. Other pages are up to 4 KiB: header with flag,
 * entry count, slot count and the slot holding the sorted index table. */
static bool vr_jfs_dtree(vr_jfs *fs, const uint8_t *root)
{
    const uint8_t *page = root, *table = root + 24U;
    unsigned slots = 9U, count = root[17], depth = 0;
    vr_jfs_chain chain = {0, 0, 0};
    if (count > 8U) return false;
    for (;;) {
        unsigned flag = page[16];
        uint64_t address, available;
        size_t size;
        if (flag & 0x02U) { /* leaf */
            for (unsigned i = 0; i < count; ++i) {
                unsigned index = (unsigned)(int8_t)table[i];
                if (index < 1U || index >= slots) return false;
                if (!vr_jfs_leaf_entry(fs, page, slots, index)) return false;
            }
            if (page == root) return true;
            address = xx_data_get_u64(page, 8, 0, false);
            if (!address) return true;
        } else {
            unsigned index;
            if (!(flag & 0x04U) || ++depth > 16U) return false;
            if (!count) return true;
            index = (unsigned)(int8_t)table[0];
            if (index < 1U || index >= slots) return false;
            address = vr_jfs_pxd_address(page + index * 32U); /* internal entry: child extent first */
        }
        if (!address || address >= fs->blocks || !vr_jfs_chain_step(&chain, address)) return false;
        available = (fs->blocks - address) * fs->block_size;
        size = available < VR_JFS_PAGE ? (size_t)available : VR_JFS_PAGE;
        if (page != root && (page[16] & 0x02U)) flag = 0x02U; else flag = 0;
        if (!vr_jfs_read(fs, address * fs->block_size, fs->dpage, size)) return false;
        if (flag && !(fs->dpage[16] & 0x02U)) return false; /* a leaf's sibling is a leaf */
        page = fs->dpage;
        count = page[17];
        slots = page[20];
        if (slots < 2U || slots > size / 32U || count > slots || page[21] < 1U || (size_t)page[21] * 32U + count > (size_t)slots * 32U) return false;
        table = page + (size_t)page[21] * 32U;
    }
}

/* List one queued directory. False = fatal (see xx_volume_walk.inc). */
static bool vr_jfs_directory(vr_jfs *fs, const vw_dir *dir)
{
    size_t cursor = 0, size;
    uint64_t child, where;
    const uint8_t *name;
    fs->walk.entries_size = 0;
    if (!vr_jfs_inode(fs, dir->ino, fs->inode, NULL) || (xx_data_get_u32(fs->inode + 52U, 4, 0, false) & 0xf000U) != 0x4000U ||
        !vr_jfs_dtree(fs, fs->inode + VR_JFS_TREE_AT)) {
        /* A damaged directory keeps the entries read so far and is marked; the root must be whole. */
        if (fs->walk.fatal || dir->member == SIZE_MAX) return false;
        vw_mark_damaged(&fs->walk, dir->member);
    }
    while (vw_entry_next(&fs->walk, &cursor, &child, &name, &size)) {
        unsigned type;
        uint64_t bytes;
        if (!vr_poll(fs->walk.pd)) return false;
        if (!vw_path(&fs->walk, dir->path, name, size)) continue;
        if (!vr_jfs_inode(fs, child, fs->inode, &where)) {
            if (fs->walk.fatal || !vw_emit_damaged(&fs->walk, false, 0)) return false;
            continue;
        }
        type = xx_data_get_u32(fs->inode + 52U, 4, 0, false) & 0xf000U;
        bytes = xx_data_get_u64(fs->inode + 24U, 8, 0, false);
        if (type == 0x4000U) {
            if (!vw_emit_dir(&fs->walk, child)) return false;
        } else if (type == 0x8000U || type == 0xa000U) {
            if (!vr_jfs_file_emit(fs, fs->inode, where, type == 0xa000U) && (fs->walk.fatal || !vw_emit_damaged(&fs->walk, false, bytes <= fs->bytes ? bytes : 0)))
                return false;
        } else ++fs->walk.omitted_special;
    }
    return true;
}

static bool vr_jfs_files(Abstractformat *f, pm_stream *s, xx_pd_struct *pd, const uint8_t *super)
{
    xx_volume *volume = (xx_volume *)f;
    vr_jfs *fs = (vr_jfs *)xx_mem_alloc(sizeof(*fs));
    uint8_t *pages = (uint8_t *)xx_mem_alloc(3U * VR_JFS_PAGE);
    char notes[1024];
    bool result = false, mapped = false;
    if (fs) xx_mem_zero(fs, sizeof(*fs)); /* before any exit: the cleanup reads its pointers */
    if (!fs || !pages || pm_available(f) < 0) goto done;
    vw_init(&fs->walk, f, s, pd);
    fs->iag = pages;
    fs->xpage = pages + VR_JFS_PAGE;
    fs->dpage = pages + 2U * VR_JFS_PAGE;
    fs->iag_cached = UINT64_MAX;
    fs->block_size = (uint32_t)volume->block_size;
    if (fs->block_size < 512U || fs->block_size > 4096U || !vw_charge(&fs->walk, sizeof(*fs) + 3U * VR_JFS_PAGE)) goto done;
    fs->bytes = (uint64_t)pm_available(f);
    fs->blocks = fs->bytes / fs->block_size;
    fs->read_budget = fs->blocks * 8U + 65536U;
    fs->dir_index = (xx_data_get_u32(super + 36U, 4, 0, false) & UINT32_C(0x00200000)) != 0;
    /* The fileset inode map is the file of aggregate inode 16. The primary
     * aggregate inode table is at a fixed byte offset; the superblock names
     * the secondary copy. */
    for (unsigned copy = 0; copy < 2U && !mapped; ++copy) {
        uint64_t table = copy ? vr_jfs_pxd_address(super + 48U) * fs->block_size : UINT64_C(0xB000);
        fs->imap_count = 0;
        fs->iag_cached = UINT64_MAX; /* a page cached through the other copy's map is not this map's */
        mapped = table && vr_jfs_read(fs, table + 16U * VR_JFS_INODE, fs->inode, VR_JFS_INODE) && xx_data_get_u32(fs->inode + 8U, 4, 0, false) == 16U &&
                 vr_jfs_xtree(fs, fs->inode + VR_JFS_TREE_AT, vr_jfs_imap_extent, NULL) && fs->imap_count;
        for (size_t i = 1; mapped && i < fs->imap_count; ++i)
            if (fs->imap[i].offset < fs->imap[i - 1U].offset + fs->imap[i - 1U].length) mapped = false;
        /* the root directory is fileset inode 2 */
        if (mapped && !(vr_jfs_inode(fs, 2U, fs->inode, NULL) && (xx_data_get_u32(fs->inode + 52U, 4, 0, false) & 0xf000U) == 0x4000U)) mapped = false;
    }
    if (!mapped || !vw_push_dir(&fs->walk, 2U, true)) goto done;
    while (fs->walk.dir_next < fs->walk.dir_count) {
        vw_dir dir = fs->walk.dirs[fs->walk.dir_next++];
        if (!vr_jfs_directory(fs, &dir)) {
            if (fs->walk.truncated && vr_poll(pd)) break; /* member or memory limit: return what was listed */
            goto done;
        }
    }
    volume->capability = "JFS files, symlink bytes and directories: extent trees, directory trees, sparse files, hard links";
    vw_notes(&fs->walk, notes, sizeof(notes), "Read without mounting or replaying the journal.\nSymlink targets are exported as ordinary file bytes.\n");
    result = vr_info(f, s, notes);
done:
    if (fs) {
        vw_free(&fs->walk);
        xx_mem_free(fs->imap);
    }
    xx_mem_free(fs);
    xx_mem_free(pages);
    if (!result && pd && !pd->last_error && vr_poll(pd)) xx_pd_set_error(pd, 1, "Unsupported or damaged JFS inode map, extent tree or directory layout");
    return result;
}
