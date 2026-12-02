/* SPDX-License-Identifier: MIT. Original bounded, read-only XFS traversal.
 * Field layouts: Linux fs/xfs/libxfs/xfs_format.h and xfs_da_format.h. */
typedef struct vr_xfs {
    Abstractformat *format;
    pm_stream *stream;
    xx_pd_struct *pd;
    const uint8_t *uuid;
    uint64_t blocks, budget, retained, max_member;
    uint64_t ancestors[64];
    uint32_t block_size, ag_blocks, ag_count;
    unsigned ag_shift, inode_shift, inode_size;
    bool crc, file_type;
    char path[4096];
} vr_xfs;

static bool vr_xfs_crc(const uint8_t *bytes, size_t size, size_t checksum_offset)
{
    static const uint8_t zero[4] = {0};
    uint32_t crc = xx_crc32c_calc(0, bytes, checksum_offset);
    crc = xx_crc32c_calc(crc, zero, sizeof(zero));
    crc = xx_crc32c_calc(crc, bytes + checksum_offset + 4U, size - checksum_offset - 4U);
    return crc == xx_data_get_u32(bytes + checksum_offset, 4, 0, false);
}

static bool vr_xfs_block_range(const vr_xfs *fs, uint64_t encoded, uint64_t count, uint64_t *physical)
{
    uint64_t ag = encoded >> fs->ag_shift;
    uint64_t relative = encoded & ((UINT64_C(1) << fs->ag_shift) - 1U);
    if (ag >= fs->ag_count || relative >= fs->ag_blocks || count > fs->ag_blocks - relative) return false;
    *physical = ag * fs->ag_blocks + relative;
    return *physical < fs->blocks && count <= fs->blocks - *physical;
}

static mm_map *vr_xfs_extent_map(vr_xfs *fs, const uint8_t *fork, size_t fork_size, uint64_t count, uint64_t size)
{
    const uint64_t logical_mask = (UINT64_C(1) << 54u) - 1U;
    const uint64_t block_mask = (UINT64_C(1) << 21u) - 1U;
    uint64_t next_block = 0;
    mm_map *map;
    if (count > fork_size / 16U || size > INT64_MAX) return NULL;
    map = mm_create();
    if (!map) return NULL;
    for (size_t i = 0; i < count; ++i) {
        uint64_t high = xx_data_get_u64(fork + i * 16U, 8, 0, true);
        uint64_t low = xx_data_get_u64(fork + i * 16U + 8U, 8, 0, true);
        uint64_t logical = (high >> 9u) & logical_mask;
        uint64_t address = ((high & 0x1ffU) << 43u) | (low >> 21u);
        uint64_t blocks = low & block_mask;
        uint64_t physical, offset, length;
        if (!vr_poll(fs->pd) || !blocks || logical < next_block || !vr_xfs_block_range(fs, address, blocks, &physical)) goto invalid;
        next_block = logical + blocks;
        /* Preallocated extents can extend beyond EOF. Validate them even
         * when they do not contribute any logical file bytes. */
        if (logical > size / fs->block_size) continue;
        offset = logical * fs->block_size;
        if (offset >= size) continue;
        length = blocks * fs->block_size;
        if (length > size - offset) length = size - offset;
        if (map->size < offset && !mm_add(fs->format, map, -1, offset - map->size)) goto invalid;
        if (!mm_add(fs->format, map, (high >> 63u) ? -1 : (int64_t)(physical * fs->block_size), length)) goto invalid;
    }
    if (map->size < size && !mm_add(fs->format, map, -1, size - map->size)) goto invalid;
    return map;
invalid:
    mm_free(map);
    return NULL;
}

static bool vr_xfs_emit(vr_xfs *fs, mm_map *map)
{
    size_t name_bytes = xx_rt_strlen(fs->path) + 1U;
    uint64_t bytes = 2U * sizeof(pm_member) + name_bytes;
    char *name;
    if (map) bytes += sizeof(*map) + map->capacity * sizeof(mm_extent);
    if (fs->stream->count >= 100000U || bytes > fs->budget - fs->retained) {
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

static bool vr_xfs_walk(vr_xfs *fs, uint64_t ino, size_t path_length, unsigned depth);

static bool vr_xfs_shortform(vr_xfs *fs, const uint8_t *data, size_t size, size_t path_length, unsigned depth)
{
    size_t position, ino_size;
    uint64_t parent;
    if (size < 6U || (unsigned)data[1] > (unsigned)data[0] + 1U) return false;
    ino_size = data[1] ? 8U : 4U;
    position = 2U + ino_size;
    if (size < position) return false;
    parent = ino_size == 8U ? xx_data_get_u64(data + 2U, 8, 0, true) : xx_data_get_u32(data + 2U, 4, 0, true);
    if (parent != fs->ancestors[depth ? depth - 1U : 0U]) return false;
    if (path_length && !vr_xfs_emit(fs, NULL)) return false;
    for (unsigned i = 0; i < data[0]; ++i) {
        size_t length, name_start, ino_at;
        uint64_t child;
        if (size - position < 3U) return false;
        length = data[position];
        ino_at = position + 3U + length + fs->file_type;
        name_start = path_length + (path_length ? 1U : 0U);
        if (!length || ino_at > size || size - ino_at < ino_size || length >= sizeof(fs->path) - name_start) return false;
        for (size_t c = 0; c < length; ++c)
            if (!data[position + 3U + c] || data[position + 3U + c] == '/') return false;
        if (path_length) fs->path[path_length] = '/';
        xx_rt_memcpy(fs->path + name_start, data + position + 3U, length);
        fs->path[name_start + length] = 0;
        child = ino_size == 8U ? xx_data_get_u64(data + ino_at, 8, 0, true) : xx_data_get_u32(data + ino_at, 4, 0, true);
        if (!vr_grub_safe_path(fs->path) || !vr_xfs_walk(fs, child, name_start + length, depth + 1U)) return false;
        fs->path[path_length] = 0;
        position = ino_at + ino_size;
    }
    return position == size;
}

static bool vr_xfs_walk(vr_xfs *fs, uint64_t ino, size_t path_length, unsigned depth)
{
    uint8_t inode[2048];
    uint64_t block, offset, size, count;
    uint16_t mode;
    size_t core, fork_size;
    mm_map *map;
    if (!ino || depth >= sizeof(fs->ancestors) / sizeof(fs->ancestors[0]) || !vr_poll(fs->pd) ||
        (uint64_t)(depth + 1U) * sizeof(inode) > fs->budget - fs->retained) return false;
    for (unsigned i = 0; i < depth; ++i)
        if (fs->ancestors[i] == ino) return false;
    if (!vr_xfs_block_range(fs, ino >> fs->inode_shift, 1U, &block)) return false;
    offset = block * fs->block_size + (ino & ((UINT64_C(1) << fs->inode_shift) - 1U)) * fs->inode_size;
    if (!pm_read(fs->format, (int64_t)offset, inode, fs->inode_size) || xx_rt_memcmp(inode, "IN", 2)) return false;
    if (fs->crc) {
        if (inode[4] != 3U || !vr_xfs_crc(inode, fs->inode_size, 100U) || xx_data_get_u64(inode + 152U, 8, 0, true) != ino ||
            xx_rt_memcmp(inode + 160U, fs->uuid, 16)) return false;
        core = 176U;
    } else {
        if (inode[4] != 2U) return false;
        core = 100U;
    }
    mode = xx_data_get_u16(inode + 2U, 2, 0, true) & 0xf000U;
    size = xx_data_get_u64(inode + 56U, 8, 0, true);
    fork_size = inode[82U] ? (size_t)inode[82U] * 8U : fs->inode_size - core;
    if (fork_size > fs->inode_size - core) return false;
    fs->ancestors[depth] = ino;
    if (mode == 0x4000U) {
        if (inode[5] != 1U || size > fork_size) return false;
        return vr_xfs_shortform(fs, inode + core, (size_t)size, path_length, depth);
    }
    if (!path_length || mode != 0x8000U || inode[5] != 2U || size > fs->max_member ||
        (xx_data_get_u16(inode + 90U, 2, 0, true) & 1U)) return false;
    count = fs->crc && (xx_data_get_u64(inode + 120U, 8, 0, true) & 0x10U) ? xx_data_get_u64(inode + 24U, 8, 0, true)
                                                                        : xx_data_get_u32(inode + 76U, 4, 0, true);
    map = vr_xfs_extent_map(fs, inode + core, fork_size, count, size);
    return map && vr_xfs_emit(fs, map);
}

static bool vr_xfs_files(Abstractformat *f, pm_stream *s, xx_pd_struct *pd, const uint8_t *super)
{
    xx_volume *volume = (xx_volume *)f;
    vr_xfs fs = {0};
    const xx_var *limit;
    uint32_t incompatible = xx_data_get_u32(super + 216U, 4, 0, true);
    uint16_t version = xx_data_get_u16(super + 100U, 2, 0, true);
    fs.format = f;
    fs.stream = s;
    fs.pd = pd;
    fs.blocks = volume->blocks;
    fs.block_size = (uint32_t)volume->block_size;
    fs.ag_blocks = xx_data_get_u32(super + 84U, 4, 0, true);
    fs.ag_count = xx_data_get_u32(super + 88U, 4, 0, true);
    fs.inode_shift = super[123U];
    fs.ag_shift = super[124U];
    fs.inode_size = xx_data_get_u16(super + 104U, 2, 0, true);
    fs.crc = volume->version == 5U;
    fs.budget = UINT64_C(256) * 1024U * 1024U;
    fs.retained = sizeof(fs);
    fs.max_member = INT64_MAX;
    limit = xx_format_resolve_extra_parameter(f, volume->parse_options, XX_META_ID_OPT_MEMORY_LIMIT);
    if (limit && xx_var_get_u64(limit) < fs.budget) fs.budget = xx_var_get_u64(limit);
    limit = xx_format_resolve_extra_parameter(f, volume->parse_options, XX_META_ID_OPT_MAX_MEMBER_SIZE);
    if (limit) fs.max_member = xx_var_get_u64(limit);

    if ((volume->version != 4U && !fs.crc) || !(version & 0x2000U) || fs.ag_shift == 0U || fs.ag_shift > 32U ||
        fs.inode_shift > 8U || fs.inode_size < 256U || fs.inode_size > 2048U || !vr_power(fs.inode_size) ||
        (uint64_t)fs.inode_size << fs.inode_shift != fs.block_size || !fs.ag_blocks || fs.ag_blocks > (UINT64_C(1) << fs.ag_shift) ||
        (fs.blocks - 1U) / fs.ag_blocks + 1U != fs.ag_count || xx_data_get_u64(super + 16U, 8, 0, true) || fs.retained >= fs.budget) goto unsupported;
    if (fs.crc) {
        uint8_t sector[4096];
        unsigned sector_size = xx_data_get_u16(super + 102U, 2, 0, true);
        /* FTYPE, sparse inode chunks, metadata UUID, bigtime, and 64-bit
         * extent counters are compatible with this traversal. */
        if ((incompatible & ~0x2fU) || xx_data_get_u32(super + 220U, 4, 0, true) ||
            sector_size < 512U || sector_size > sizeof(sector) || sector_size > fs.block_size || !vr_power(sector_size) ||
            !pm_read(f, 0, sector, sector_size) || !vr_xfs_crc(sector, sector_size, 224U)) goto unsupported;
        fs.file_type = (incompatible & 1U) != 0;
        fs.uuid = super + ((incompatible & 4U) ? 248U : 32U);
    } else {
        fs.file_type = (version & 0x8000U) && (xx_data_get_u32(super + 200U, 4, 0, true) & 0x200U);
    }
    if (!vr_xfs_walk(&fs, xx_data_get_u64(super + 56U, 8, 0, true), 0, 0)) goto unsupported;
    volume->capability = "XFS shortform directories and regular files stored as inode extent lists";
    return vr_info(f, s, "File bytes are read without mounting the filesystem or replaying its journal.\n");
unsupported:
    if (pd && !pd->last_error && vr_poll(pd)) xx_pd_set_error(pd, 1, "Unsupported or damaged XFS directory or allocation layout");
    return false;
}
