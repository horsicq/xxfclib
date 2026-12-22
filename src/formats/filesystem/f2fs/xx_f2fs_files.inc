/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * Native read-only F2FS lister (no external helper), written from the
 * published on-disk layout (Linux Documentation/filesystems/f2fs).
 *
 * Supported: 4 KiB blocks; the newer of the two checkpoint packs (CRC-32 of
 * both pack ends checked); the node address table (NAT) with its version
 * bitmap (classic, cp_payload and large-bitmap positions) and the NAT journal
 * of the checkpoint (compact and normal summaries); inodes with and without
 * extra attributes, inline xattr space (fixed and flexible); regular files
 * and symlinks stored inline, in the inode's address slots and behind direct,
 * indirect and double-indirect nodes; holes and preallocated blocks read as
 * zeros; directories stored inline and in dentry blocks of any size; hard
 * links (every name gets the file bytes). Symlink targets are exported as
 * ordinary file bytes, as in the other volume readers.
 * Not supported: compressed files and encrypted files/directories (left out
 * and counted in volume-info.txt), files larger than the volume (listed, not
 * extracted), roll-forward of nodes fsync'ed after the
 * last checkpoint, multi-device volumes, block sizes other than 4 KiB.
 * Every address is range-checked against the main area, node reads are
 * budgeted, and directories are walked from a queue with a visited set. */
#define VR_F2FS_BLOCK 4096U
#define VR_F2FS_NAT_PER_BLOCK 455U   /* 9-byte entries: version, inode, block address */
#define VR_F2FS_NODE_ADDRS 1018U     /* 4-byte slots of a direct or indirect node */
#define VR_F2FS_INODE_ADDRS 923U     /* 4-byte slots of an inode, before deductions */
#define VR_F2FS_ADDR_AT 360U         /* i_addr[] in the inode */
#define VR_F2FS_NID_AT 4052U         /* i_nid[5]: 2 direct, 2 indirect, 1 double indirect */
#define VR_F2FS_FOOTER 4072U         /* node footer: nid, ino, flag, cp_ver, next */
#define VR_F2FS_JOURNAL 38U

typedef struct vr_f2fs {
    vw_walk walk;
    uint64_t blocks, reads, read_budget, nat_cached;
    uint32_t main_blkaddr, nat_blkaddr, nat_blocks, feature;
    unsigned log_bps, journal_count;
    uint32_t journal_nid[VR_F2FS_JOURNAL], journal_addr[VR_F2FS_JOURNAL];
    uint8_t *nat_bitmap;
    uint32_t nat_bitmap_bytes;
    uint8_t *nat_block, *inode, *data; /* one block each */
    uint8_t *level[3];                 /* direct / indirect / double-indirect node being walked */
} vr_f2fs;

typedef struct vr_f2fs_inode {
    uint64_t size, address; /* address = block of the inode */
    uint32_t flags;
    uint16_t mode;
    uint8_t advise, inline_flags;
    unsigned addrs, addr_at; /* usable i_addr slots and their byte offset */
} vr_f2fs_inode;

typedef bool (*vr_f2fs_block_fn)(vr_f2fs *fs, void *context, uint32_t address, uint64_t count);

/* F2FS checksums: reflected CRC-32 seeded with the superblock magic, no final complement. */
static uint32_t vr_f2fs_crc(uint32_t seed, const uint8_t *bytes, size_t size)
{
    return ~xx_crc32_calc(~seed, bytes, size);
}

static bool vr_f2fs_read(vr_f2fs *fs, uint64_t block, uint8_t *bytes)
{
    if (fs->reads >= fs->read_budget || !vr_poll(fs->walk.pd)) {
        fs->walk.fatal = true;
        return false;
    }
    if (block >= fs->blocks) return false;
    ++fs->reads;
    return pm_read(fs->walk.format, (int64_t)(block * VR_F2FS_BLOCK), bytes, VR_F2FS_BLOCK);
}

static bool vr_f2fs_checkpoint_block(vr_f2fs *fs, uint64_t block, uint8_t *bytes)
{
    uint32_t at, crc;
    if (!vr_f2fs_read(fs, block, bytes)) return false;
    at = xx_data_get_u32(bytes + 164U, 4, 0, false);
    if (at < 192U || at > VR_F2FS_BLOCK - 4U) return false;
    crc = vr_f2fs_crc(UINT32_C(0xF2F52010), bytes, at);
    /* With a checksum in front of the bitmaps the rest of the block is covered too. */
    if (at < VR_F2FS_BLOCK - 4U) crc = vr_f2fs_crc(crc, bytes + at + 4U, VR_F2FS_BLOCK - 4U - at);
    return crc == xx_data_get_u32(bytes + at, 4, 0, false);
}

/* Pick the valid checkpoint pack with the higher version; load the NAT bitmap and the NAT journal. */
static bool vr_f2fs_checkpoint(vr_f2fs *fs, const uint8_t *super, uint32_t payload)
{
    uint32_t cp_blkaddr = xx_data_get_u32(super + 76U, 4, 0, false), flags, total, sit_bytes, bitmap_at;
    uint64_t best_version = 0, best = 0, summary;
    uint8_t *head = fs->data, *tail = fs->inode;
    const uint8_t *journal;
    bool found = false;
    for (unsigned i = 0; i < 2U; ++i) {
        uint64_t start = (uint64_t)cp_blkaddr + ((uint64_t)i << fs->log_bps), version;
        if (!vr_f2fs_checkpoint_block(fs, start, head)) continue;
        total = xx_data_get_u32(head + 136U, 4, 0, false);
        version = xx_data_get_u64(head, 8, 0, false);
        if (total < 2U || total > (UINT32_C(1) << fs->log_bps) || !vr_f2fs_checkpoint_block(fs, start + total - 1U, tail) ||
            xx_data_get_u64(tail, 8, 0, false) != version) continue;
        if (!found || version > best_version) {
            found = true;
            best_version = version;
            best = start;
        }
    }
    if (!found || !vr_f2fs_checkpoint_block(fs, best, head)) return false;
    flags = xx_data_get_u32(head + 132U, 4, 0, false);
    total = xx_data_get_u32(head + 136U, 4, 0, false);
    sit_bytes = xx_data_get_u32(head + 156U, 4, 0, false);
    fs->nat_bitmap_bytes = xx_data_get_u32(head + 160U, 4, 0, false);
    /* NAT version bitmap: after the 192-byte header. Classic packs put the SIT
     * bitmap first; with payload blocks the SIT bitmap lives there; the large
     * bitmap layout puts the checksum first and may run into the payload. */
    if (flags & 0x400U) bitmap_at = 196U;
    else if (payload) bitmap_at = 192U;
    else {
        if (sit_bytes > VR_F2FS_BLOCK) return false;
        bitmap_at = 192U + sit_bytes;
    }
    if (fs->nat_bitmap_bytes > 64U * 1024U * 1024U || (uint64_t)bitmap_at + fs->nat_bitmap_bytes > ((uint64_t)payload + 1U) * VR_F2FS_BLOCK ||
        payload >= total || !vw_charge(&fs->walk, fs->nat_bitmap_bytes))
        return false;
    if (fs->nat_bitmap_bytes) {
        fs->nat_bitmap = (uint8_t *)xx_mem_alloc(fs->nat_bitmap_bytes);
        if (!fs->nat_bitmap || !pm_read(fs->walk.format, (int64_t)(best * VR_F2FS_BLOCK + bitmap_at), fs->nat_bitmap, fs->nat_bitmap_bytes)) return false;
    }
    /* NAT journal: at the start of a compact summary block, or in the journal
     * area of the hot-data summary block (counted from the end of the pack:
     * three data and, with the unmount or fastboot flag, three node summaries). */
    if (flags & 4U) {
        summary = best + xx_data_get_u32(head + 140U, 4, 0, false);
        if (summary >= best + total || !vr_f2fs_read(fs, summary, tail)) return false;
        journal = tail;
    } else {
        unsigned back = (flags & 0x21U) ? 7U : 4U; /* node summaries follow after an unmount or a fastboot checkpoint */
        if (total < back + 1U || !vr_f2fs_read(fs, best + total - back, tail)) return false;
        journal = tail + 3584U;
    }
    fs->journal_count = xx_data_get_u16(journal, 2, 0, false);
    if (fs->journal_count > VR_F2FS_JOURNAL) return false;
    for (unsigned i = 0; i < fs->journal_count; ++i) {
        fs->journal_nid[i] = xx_data_get_u32(journal + 2U + i * 13U, 4, 0, false);
        fs->journal_addr[i] = xx_data_get_u32(journal + 2U + i * 13U + 9U, 4, 0, false);
    }
    return true;
}

/* Block address of a node: the journal first, then the NAT copy the version bitmap selects. */
static bool vr_f2fs_lookup(vr_f2fs *fs, uint32_t nid, uint32_t *address)
{
    uint32_t index = nid / VR_F2FS_NAT_PER_BLOCK;
    uint64_t block;
    for (unsigned i = 0; i < fs->journal_count; ++i)
        if (fs->journal_nid[i] == nid) {
            *address = fs->journal_addr[i];
            return true;
        }
    if (index >= fs->nat_blocks) return false;
    block = (uint64_t)fs->nat_blkaddr + (((uint64_t)(index >> fs->log_bps) << fs->log_bps) << 1u) + (index & ((UINT32_C(1) << fs->log_bps) - 1U));
    if (index / 8U < fs->nat_bitmap_bytes && (fs->nat_bitmap[index / 8U] & (0x80U >> (index & 7U)))) block += UINT64_C(1) << fs->log_bps;
    if (block != fs->nat_cached) {
        fs->nat_cached = UINT64_MAX;
        if (block >= fs->main_blkaddr || !vr_f2fs_read(fs, block, fs->nat_block)) return false;
        fs->nat_cached = block;
    }
    *address = xx_data_get_u32(fs->nat_block + (size_t)(nid % VR_F2FS_NAT_PER_BLOCK) * 9U + 5U, 4, 0, false);
    return true;
}

static bool vr_f2fs_valid(const vr_f2fs *fs, uint32_t address)
{
    return address >= fs->main_blkaddr && address < fs->blocks;
}

/* Read a node block and check that its footer names this node. */
static bool vr_f2fs_node(vr_f2fs *fs, uint32_t nid, uint8_t *bytes, uint32_t *where)
{
    uint32_t address;
    if (!nid || !vr_f2fs_lookup(fs, nid, &address) || !vr_f2fs_valid(fs, address) || !vr_f2fs_read(fs, address, bytes) ||
        xx_data_get_u32(bytes + VR_F2FS_FOOTER, 4, 0, false) != nid)
        return false;
    if (where) *where = address;
    return true;
}

static bool vr_f2fs_inode_read(vr_f2fs *fs, uint32_t ino, uint8_t *bytes, vr_f2fs_inode *inode)
{
    uint32_t address;
    unsigned extra = 0, xattr = 0;
    if (!vr_f2fs_node(fs, ino, bytes, &address) || xx_data_get_u32(bytes + VR_F2FS_FOOTER + 4U, 4, 0, false) != ino) return false;
    inode->address = address;
    inode->mode = xx_data_get_u16(bytes, 2, 0, false);
    inode->advise = bytes[2];
    inode->inline_flags = bytes[3];
    inode->size = xx_data_get_u64(bytes + 16U, 8, 0, false);
    inode->flags = xx_data_get_u32(bytes + 80U, 4, 0, false);
    if (inode->inline_flags & 0x20U) { /* extra attributes: their size is the first 16-bit field */
        extra = xx_data_get_u16(bytes + VR_F2FS_ADDR_AT, 2, 0, false);
        if ((extra & 3U) || extra < 4U || extra > 512U) return false;
    }
    /* Inline xattr space is taken from the end of the address slots; an
     * inline directory reserves it as well. */
    if (extra && (fs->feature & 0x40U)) xattr = xx_data_get_u16(bytes + VR_F2FS_ADDR_AT + 2U, 2, 0, false);
    else if (inode->inline_flags & 0x05U) xattr = 50U;
    if (extra / 4U + xattr + 2U > VR_F2FS_INODE_ADDRS) return false;
    inode->addrs = VR_F2FS_INODE_ADDRS - extra / 4U - xattr;
    inode->addr_at = VR_F2FS_ADDR_AT + extra;
    return true;
}

/* Walk the first `blocks` block addresses of a file in order. Holes come as
 * address 0 with a count; everything else one block at a time. */
static bool vr_f2fs_range(vr_f2fs *fs, uint32_t nid, unsigned level, uint64_t *index, uint64_t blocks, vr_f2fs_block_fn fn, void *context)
{
    uint8_t *node = fs->level[level];
    uint64_t span = level == 0U ? 1U : level == 1U ? VR_F2FS_NODE_ADDRS : (uint64_t)VR_F2FS_NODE_ADDRS * VR_F2FS_NODE_ADDRS;
    if (!vr_f2fs_node(fs, nid, node, NULL)) return false;
    for (unsigned i = 0; i < VR_F2FS_NODE_ADDRS && *index < blocks; ++i) {
        uint32_t value = xx_data_get_u32(node + i * 4U, 4, 0, false);
        if (level == 0U) {
            if (!fn(fs, context, value, 1U)) return false;
            ++*index;
        } else if (!value) {
            if (!fn(fs, context, 0, span < blocks - *index ? span : blocks - *index)) return false;
            *index += span;
        } else if (!vr_f2fs_range(fs, value, level - 1U, index, blocks, fn, context)) return false;
    }
    return true;
}

static bool vr_f2fs_blocks(vr_f2fs *fs, const uint8_t *bytes, const vr_f2fs_inode *inode, uint64_t blocks, vr_f2fs_block_fn fn, void *context)
{
    uint64_t index = 0;
    for (unsigned i = 0; i < inode->addrs && index < blocks; ++i, ++index)
        if (!fn(fs, context, xx_data_get_u32(bytes + inode->addr_at + i * 4U, 4, 0, false), 1U)) return false;
    for (unsigned i = 0; i < 5U && index < blocks; ++i) {
        uint32_t nid = xx_data_get_u32(bytes + VR_F2FS_NID_AT + i * 4U, 4, 0, false);
        unsigned level = i < 2U ? 0U : i < 4U ? 1U : 2U;
        uint64_t span = VR_F2FS_NODE_ADDRS;
        if (level > 0U) span *= VR_F2FS_NODE_ADDRS;
        if (level > 1U) span *= VR_F2FS_NODE_ADDRS;
        if (!nid) {
            if (!fn(fs, context, 0, span < blocks - index ? span : blocks - index)) return false;
            index += span;
        } else if (!vr_f2fs_range(fs, nid, level, &index, blocks, fn, context)) return false;
    }
    return true;
}

typedef struct vr_f2fs_file {
    mm_map *map;
    uint64_t size;
} vr_f2fs_file;

static bool vr_f2fs_file_block(vr_f2fs *fs, void *context, uint32_t address, uint64_t count)
{
    vr_f2fs_file *file = (vr_f2fs_file *)context;
    uint64_t left = file->size - file->map->size, bytes = count > left / VR_F2FS_BLOCK ? left : count * VR_F2FS_BLOCK;
    if (!address || address == UINT32_MAX) return vw_map_add(&fs->walk, file->map, -1, bytes); /* hole or preallocated */
    return vr_f2fs_valid(fs, address) && vw_map_add(&fs->walk, file->map, (int64_t)((uint64_t)address * VR_F2FS_BLOCK), bytes);
}

/* Regular file or symlink of w->path. False without `fatal`: its block map is damaged. */
static bool vr_f2fs_file_emit(vr_f2fs *fs, const uint8_t *bytes, const vr_f2fs_inode *inode)
{
    vr_f2fs_file file;
    if ((inode->advise & 0x04U) || (inode->flags & 0x04U)) { /* encrypted, compressed */
        ++fs->walk.omitted_unsupported;
        return true;
    }
    if (inode->size > fs->blocks * VR_F2FS_BLOCK) return vw_emit_oversize(&fs->walk, inode->size);
    file.size = inode->size;
    file.map = mm_create();
    if (!file.map) {
        fs->walk.fatal = true;
        return false;
    }
    if (inode->inline_flags & 0x02U) {
        /* Inline data follows one reserved address slot. Without the
         * data-exist flag nothing was written yet: zeros. */
        if (inode->size > (uint64_t)(inode->addrs - 1U) * 4U ||
            !vw_map_add(&fs->walk, file.map, (inode->inline_flags & 0x08U) ? (int64_t)(inode->address * VR_F2FS_BLOCK + inode->addr_at + 4U) : -1, inode->size))
            goto invalid;
    } else if (!vr_f2fs_blocks(fs, bytes, inode, (inode->size + VR_F2FS_BLOCK - 1U) / VR_F2FS_BLOCK, vr_f2fs_file_block, &file)) goto invalid;
    if (file.map->size < file.size && !vw_map_add(&fs->walk, file.map, -1, file.size - file.map->size)) goto invalid;
    return vw_emit(&fs->walk, file.map);
invalid:
    mm_free(file.map);
    return false;
}

/* One dentry area: slot bitmap (LSB first), 11-byte entries (hash, inode,
 * name length, type) and 8-byte name slots; a name takes ceil(length / 8) slots. */
static bool vr_f2fs_dentries(vr_f2fs *fs, const uint8_t *bitmap, const uint8_t *entries, const uint8_t *names, unsigned count)
{
    for (unsigned i = 0; i < count;) {
        unsigned length, slots;
        if (!(bitmap[i / 8U] & (1U << (i & 7U)))) {
            ++i;
            continue;
        }
        length = xx_data_get_u16(entries + i * 11U + 8U, 2, 0, false);
        slots = (length + 7U) / 8U;
        if (!length || length > 255U || slots > count - i) { /* damaged slot: skip it */
            ++fs->walk.omitted_names;
            ++i;
            continue;
        }
        if (!vw_entry_add(&fs->walk, xx_data_get_u32(entries + i * 11U + 4U, 4, 0, false), names + i * 8U, length)) return false;
        i += slots;
    }
    return true;
}

static bool vr_f2fs_dir_block(vr_f2fs *fs, void *context, uint32_t address, uint64_t count)
{
    (void)context;
    (void)count;
    if (!address || address == UINT32_MAX) return true;
    if (!vr_f2fs_valid(fs, address) || !vr_f2fs_read(fs, address, fs->data)) return false;
    /* 214 slots: 27 bitmap bytes, 3 reserved, entries, names. */
    return vr_f2fs_dentries(fs, fs->data, fs->data + 30U, fs->data + 30U + 214U * 11U, 214U);
}

/* List one queued directory. False = fatal (see xx_volume_walk.inc). */
static bool vr_f2fs_directory(vr_f2fs *fs, const vw_dir *dir)
{
    vr_f2fs_inode inode;
    size_t cursor = 0, size;
    uint64_t child;
    const uint8_t *name;
    char *parent = dir->path;
    bool damaged = false;
    fs->walk.entries_size = 0;
    if (!vr_f2fs_inode_read(fs, (uint32_t)dir->ino, fs->inode, &inode) || (inode.mode & 0xf000U) != 0x4000U || inode.size > (uint64_t)INT64_MAX) damaged = true;
    else if (inode.advise & 0x04U) { /* encrypted names */
        ++fs->walk.omitted_unsupported;
        return true;
    } else if (inode.inline_flags & 0x04U) {
        /* Inline directory in the inline data area: the slot count follows from its size. */
        unsigned area = (inode.addrs - 1U) * 4U, count = area * 8U / (19U * 8U + 1U);
        const uint8_t *base = fs->inode + inode.addr_at + 4U;
        if (!count || !vr_f2fs_dentries(fs, base, base + (area - count * 19U), base + (area - count * 8U), count)) damaged = true;
    } else if (!vr_f2fs_blocks(fs, fs->inode, &inode, (inode.size + VR_F2FS_BLOCK - 1U) / VR_F2FS_BLOCK, vr_f2fs_dir_block, NULL)) damaged = true;
    if (fs->walk.fatal) return false;
    /* A damaged directory keeps the entries read so far and is marked; the root must be whole. */
    if (damaged) {
        if (dir->member == SIZE_MAX) return false;
        vw_mark_damaged(&fs->walk, dir->member);
    }
    while (vw_entry_next(&fs->walk, &cursor, &child, &name, &size)) {
        unsigned type;
        if (!vr_poll(fs->walk.pd)) return false;
        if (!vw_path(&fs->walk, parent, name, size)) continue;
        if (!vr_f2fs_inode_read(fs, (uint32_t)child, fs->inode, &inode)) {
            if (fs->walk.fatal || !vw_emit_damaged(&fs->walk, false, 0)) return false;
            continue;
        }
        type = inode.mode & 0xf000U;
        if (type == 0x4000U) {
            if (!vw_emit_dir(&fs->walk, child)) return false;
        } else if (type == 0x8000U || type == 0xa000U) {
            if (!vr_f2fs_file_emit(fs, fs->inode, &inode) &&
                (fs->walk.fatal || !vw_emit_damaged(&fs->walk, false, inode.size <= fs->blocks * VR_F2FS_BLOCK ? inode.size : 0)))
                return false;
        } else ++fs->walk.omitted_special;
    }
    return true;
}

static bool vr_f2fs_files(Abstractformat *f, pm_stream *s, xx_pd_struct *pd, const uint8_t *super)
{
    xx_volume *volume = (xx_volume *)f;
    vr_f2fs *fs = (vr_f2fs *)xx_mem_alloc(sizeof(*fs));
    uint8_t *buffers = (uint8_t *)xx_mem_alloc(6U * VR_F2FS_BLOCK);
    uint8_t tail[1160];
    char notes[1024];
    uint32_t nat_segments, payload, root;
    bool result = false;
    if (fs) xx_mem_zero(fs, sizeof(*fs)); /* before any exit: the cleanup reads its pointers */
    if (!fs || !buffers) goto done;
    vw_init(&fs->walk, f, s, pd);
    fs->nat_block = buffers;
    fs->inode = buffers + VR_F2FS_BLOCK;
    fs->data = buffers + 2U * VR_F2FS_BLOCK;
    for (unsigned i = 0; i < 3U; ++i) fs->level[i] = buffers + (3U + i) * VR_F2FS_BLOCK;
    fs->nat_cached = UINT64_MAX;
    fs->blocks = volume->blocks;
    /* More node and directory blocks than the volume can hold means a loop
     * or shared subtrees: stop there. */
    fs->read_budget = fs->blocks * 8U + 65536U;
    fs->log_bps = xx_data_get_u32(super + 20U, 4, 0, false);
    nat_segments = xx_data_get_u32(super + 60U, 4, 0, false);
    fs->nat_blkaddr = xx_data_get_u32(super + 84U, 4, 0, false);
    fs->main_blkaddr = xx_data_get_u32(super + 92U, 4, 0, false);
    root = xx_data_get_u32(super + 96U, 4, 0, false);
    /* cp_payload and the feature word sit beyond the 512 bytes the identity check read. */
    if (!pm_read(f, 1024 + 1024, tail, sizeof(tail))) goto done;
    payload = xx_data_get_u32(tail + (1664U - 1024U), 4, 0, false);
    fs->feature = xx_data_get_u32(tail + (2180U - 1024U), 4, 0, false);
    if (fs->log_bps < 1U || fs->log_bps > 16U || !vw_charge(&fs->walk, sizeof(*fs) + 6U * VR_F2FS_BLOCK) || fs->main_blkaddr >= fs->blocks ||
        fs->nat_blkaddr >= fs->main_blkaddr || (nat_segments & 1U) ||
        ((uint64_t)nat_segments << fs->log_bps) > (uint64_t)fs->main_blkaddr - fs->nat_blkaddr || payload > (UINT32_C(1) << fs->log_bps))
        goto done;
    fs->nat_blocks = (nat_segments / 2U) << fs->log_bps;
    if (!vr_f2fs_checkpoint(fs, super, payload) || !vw_push_dir(&fs->walk, root, true)) goto done;
    while (fs->walk.dir_next < fs->walk.dir_count) {
        vw_dir dir = fs->walk.dirs[fs->walk.dir_next++];
        if (!vr_f2fs_directory(fs, &dir)) {
            if (fs->walk.truncated && vr_poll(pd)) break; /* member or memory limit: return what was listed */
            goto done;
        }
    }
    volume->capability = "F2FS files, symlink bytes and directories: inline, direct and indirect nodes, sparse files, hard links";
    vw_notes(&fs->walk, notes, sizeof(notes), "Read from the newest valid checkpoint without mounting; nodes written after it are not rolled forward.\nSymlink targets are exported as ordinary file bytes.\n");
    result = vr_info(f, s, notes);
done:
    if (fs) {
        vw_free(&fs->walk);
        xx_mem_free(fs->nat_bitmap);
    }
    xx_mem_free(fs);
    xx_mem_free(buffers);
    if (!result && pd && !pd->last_error && vr_poll(pd)) xx_pd_set_error(pd, 1, "Unsupported or damaged F2FS checkpoint, node or directory layout");
    return result;
}
