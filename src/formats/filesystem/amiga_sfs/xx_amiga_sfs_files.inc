/* SPDX-License-Identifier: MIT. Original SFS/00 reader for object-container
 * directories and files stored in one extent. Field layouts: GRUB sfs.c. */
typedef struct vr_sfs {
    Abstractformat *format;
    pm_stream *stream;
    xx_pd_struct *pd;
    uint32_t block_size;
    uint64_t block_count, budget, retained, max_member;
    uint32_t ancestors[64];
    uint8_t leaf[4096];
    char path[4096];
} vr_sfs;

static bool vr_sfs_header(vr_sfs *fs, uint32_t number, const char tag[4], uint8_t *block)
{
    uint32_t sum = 0;
    if (number >= fs->block_count || !vr_poll(fs->pd) || !pm_read(fs->format, (int64_t)number * fs->block_size, block, fs->block_size) ||
        xx_rt_memcmp(block, tag, 4) || xx_data_get_u32(block + 8U, 4, 0, true) != number) return false;
    for (size_t i = 0; i < fs->block_size; i += 4U)
        sum += xx_data_get_u32(block + i, 4, 0, true);
    return sum == 0;
}

static bool vr_sfs_extent(vr_sfs *fs, uint32_t first, uint32_t size)
{
    const uint8_t *tree = fs->leaf;
    uint16_t entries = xx_data_get_u16(tree + 12U, 2, 0, true);
    uint8_t stride = tree[15U];
    uint32_t previous = 0;
    bool found = false;
    for (unsigned i = 0; i < entries; ++i) {
        const uint8_t *entry = tree + 16U + (size_t)i * stride;
        uint32_t start = xx_data_get_u32(entry, 4, 0, true);
        uint16_t blocks = xx_data_get_u16(entry + 12U, 2, 0, true);
        if (start <= previous || start >= fs->block_count || !blocks || blocks > fs->block_count - start) return false;
        if (start == first) {
            if (xx_data_get_u32(entry + 4U, 4, 0, true) || size > (uint64_t)blocks * fs->block_size) return false;
            found = true;
        }
        previous = start;
    }
    return found;
}

static bool vr_sfs_emit(vr_sfs *fs, bool directory, uint32_t block, uint32_t size)
{
    size_t name_bytes = xx_rt_strlen(fs->path) + 1U;
    uint64_t charge = 2U * sizeof(pm_member) + name_bytes;
    char *name;
    if (fs->stream->count >= 100000U || charge > fs->budget - fs->retained || size > fs->max_member) return false;
    if (!directory && size && !vr_sfs_extent(fs, block, size)) return false;
    name = xx_str_dup(fs->path);
    if (!name) return false;
    if (!pm_add(fs->format, fs->stream, directory ? "directory" : "file", size ? (int64_t)block * fs->block_size : 0, size)) {
        xx_str_free(name);
        return false;
    }
    fs->stream->items[fs->stream->count - 1U].display_name = name;
    fs->stream->items[fs->stream->count - 1U].directory = directory;
    fs->retained += charge;
    return true;
}

static bool vr_sfs_walk(vr_sfs *fs, uint32_t block, size_t path_length, unsigned depth);

static bool vr_sfs_objects(vr_sfs *fs, const uint8_t *container, size_t path_length, unsigned depth)
{
    for (size_t at = 24U; fs->block_size - at >= 27U; ) {
        const uint8_t *object = container + at;
        const uint8_t *name = object + 25U;
        const uint8_t *name_end, *comment_end;
        size_t length, path_start;
        uint8_t type = object[24U];
        uint32_t first, size_or_directory;
        name_end = (const uint8_t *)xx_rt_memchr(name, 0, fs->block_size - at - 25U);
        if (!name_end) return false;
        comment_end = (const uint8_t *)xx_rt_memchr(name_end + 1U, 0, (size_t)(container + fs->block_size - name_end - 1U));
        if (!comment_end) return false;
        at = ((size_t)(comment_end - container) + 2U) & ~(size_t)1U;
        length = (size_t)(name_end - name);
        if (!length || (type & 0x20U)) continue;
        if (type & 0x40U) return false; /* Symbolic links are outside this reader's scope. */
        path_start = path_length + (path_length ? 1U : 0U);
        if (length >= sizeof(fs->path) - path_start) return false;
        for (size_t i = 0; i < length; ++i)
            if (name[i] < 32U || name[i] >= 127U || name[i] == '/') return false;
        if (path_length) fs->path[path_length] = '/';
        xx_rt_memcpy(fs->path + path_start, name, length);
        fs->path[path_start + length] = 0;
        if (!vr_grub_safe_path(fs->path)) return false;
        first = xx_data_get_u32(object + 12U, 4, 0, true);
        size_or_directory = xx_data_get_u32(object + 16U, 4, 0, true);
        if (type & 0x80U) {
            if (!vr_sfs_emit(fs, true, 0, 0) || !vr_sfs_walk(fs, size_or_directory, path_start + length, depth + 1U)) return false;
        } else if (!vr_sfs_emit(fs, false, first, size_or_directory)) return false;
        fs->path[path_length] = 0;
    }
    return true;
}

static bool vr_sfs_walk(vr_sfs *fs, uint32_t block, size_t path_length, unsigned depth)
{
    uint8_t container[4096];
    uint32_t previous = 0;
    if (depth >= sizeof(fs->ancestors) / sizeof(fs->ancestors[0]) ||
        (uint64_t)(depth + 1U) * sizeof(container) > fs->budget - fs->retained) return false;
    for (uint64_t walked = 0; block; ++walked) {
        uint32_t next;
        if (walked >= fs->block_count || walked >= 100000U) return false;
        for (unsigned i = 0; i < depth; ++i)
            if (fs->ancestors[i] == block) return false;
        fs->ancestors[depth] = block;
        if (!vr_sfs_header(fs, block, "OBJC", container) || xx_data_get_u32(container + 20U, 4, 0, true) != previous ||
            !vr_sfs_objects(fs, container, path_length, depth)) return false;
        next = xx_data_get_u32(container + 16U, 4, 0, true);
        if (next == block) return false;
        previous = block;
        block = next;
    }
    return true;
}

static bool vr_amiga_sfs_files(Abstractformat *f, pm_stream *s, xx_pd_struct *pd, const uint8_t *super)
{
    xx_volume *volume = (xx_volume *)f;
    vr_sfs fs = {0};
    uint8_t block[4096];
    uint32_t root = xx_data_get_u32(super + 104U, 4, 0, true);
    uint32_t tree = xx_data_get_u32(super + 108U, 4, 0, true);
    uint32_t contents;
    const uint8_t *label_end;
    const xx_var *limit;
    fs.format = f;
    fs.stream = s;
    fs.pd = pd;
    fs.block_size = xx_data_get_u32(super + 52U, 4, 0, true);
    fs.budget = UINT64_C(256) * 1024U * 1024U;
    fs.retained = sizeof(fs) + sizeof(block);
    fs.max_member = INT64_MAX;
    limit = xx_format_resolve_extra_parameter(f, volume->parse_options, XX_META_ID_OPT_MEMORY_LIMIT);
    if (limit && xx_var_get_u64(limit) < fs.budget) fs.budget = xx_var_get_u64(limit);
    limit = xx_format_resolve_extra_parameter(f, volume->parse_options, XX_META_ID_OPT_MAX_MEMBER_SIZE);
    if (limit) fs.max_member = xx_var_get_u64(limit);
    if (fs.block_size < 512U || fs.block_size > sizeof(block) || !vr_power(fs.block_size) || fs.retained >= fs.budget || !root || !tree) goto unsupported;
    fs.block_count = (uint64_t)pm_available(f) / fs.block_size;
    if (!vr_sfs_header(&fs, 0, "SFS\0", block) || !vr_sfs_header(&fs, root, "OBJC", block) || !(block[48U] & 0x80U)) goto unsupported;
    label_end = (const uint8_t *)xx_rt_memchr(block + 49U, 0, fs.block_size - 49U);
    if (!label_end) goto unsupported;
    vr_label(volume, block + 49U, (size_t)(label_end - block - 49U));
    contents = xx_data_get_u32(block + 40U, 4, 0, true);
    if (!vr_sfs_header(&fs, tree, "BNDC", fs.leaf) || fs.leaf[14U] != 1U || fs.leaf[15U] < 14U ||
        xx_data_get_u16(fs.leaf + 12U, 2, 0, true) > (fs.block_size - 16U) / fs.leaf[15U] || !vr_sfs_walk(&fs, contents, 0, 0)) goto unsupported;
    volume->block_size = fs.block_size;
    volume->blocks = fs.block_count;
    volume->capability = "Amiga SFS/00 object containers and single-extent files";
    return vr_info(f, s, "Object and extent-node checksums and listed file bytes are checked.\n");
unsupported:
    if (pd && !pd->last_error && vr_poll(pd)) xx_pd_set_error(pd, 1, "Unsupported or damaged Amiga SFS directory or allocation layout");
    return false;
}
