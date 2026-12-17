/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */
#ifndef XFU_NATIVE_NRO_ROMFS_H
#define XFU_NATIVE_NRO_ROMFS_H

/* Layout reference: switchbrew/switch-tools src/romfs.c. The tables store
 * 32-bit offsets within each metadata table and 64-bit file extents. */
#define EXTRA_ROMFS_NONE UINT32_MAX
#define EXTRA_ROMFS_DATA 0x200U

typedef struct extra_romfs_node {
    const extra_source *source;
    const char *path, *leaf;
    uint32_t offset, parent, sibling, child, file;
    uint32_t last_child, last_file;
    uint64_t data;
} extra_romfs_node;

typedef struct extra_romfs {
    extra_romfs_node *nodes;
    size_t count;
    uint8_t header[0x50], *tables;
    uint64_t metadata_at, size;
    size_t table_size;
} extra_romfs;

static const char *extra_romfs_relative(const char *name, const extra_source *root)
{
    size_t length = strlen(root->name);
    return !strncmp(name, root->name, length) && name[length] == '/' && name[length + 1U] ? name + length + 1U : NULL;
}

static int extra_romfs_compare(const void *a, const void *b)
{
    const extra_romfs_node *left = (const extra_romfs_node *)a, *right = (const extra_romfs_node *)b;
    return strcmp(left->path, right->path);
}

static uint32_t extra_romfs_parent(const extra_romfs_node *nodes, uint32_t count, const char *path, size_t length)
{
    uint32_t low = 0;
    while (low < count) {
        uint32_t middle = low + (count - low) / 2U;
        int order = strncmp(nodes[middle].path, path, length);
        if (!order) order = nodes[middle].path[length] ? 1 : 0;
        if (!order) return middle;
        if (order < 0) low = middle + 1U;
        else count = middle;
    }
    return EXTRA_ROMFS_NONE;
}

static uint32_t extra_romfs_buckets(uint32_t count)
{
    if (count < 3U) return 3U;
    if (count < 19U) return count | 1U;
    while (count % 2U == 0U || count % 3U == 0U || count % 5U == 0U || count % 7U == 0U ||
           count % 11U == 0U || count % 13U == 0U || count % 17U == 0U) ++count;
    return count;
}

static uint32_t extra_romfs_hash(uint32_t parent_offset, const char *name)
{
    uint32_t hash = parent_offset ^ UINT32_C(123456789);
    while (*name) {
        hash = ((hash >> 5U) | (hash << 27U)) ^ (uint8_t)*name;
        ++name;
    }
    return hash;
}

static void extra_romfs_clear(extra_romfs *romfs)
{
    free(romfs->nodes);
    free(romfs->tables);
}

static bool extra_romfs_prepare(extra_romfs *romfs, const xfu_request *request, const extra_source *sources, const extra_source *root, xx_pd_struct *pd)
{
    uint32_t count = 1U, dirs = 0, files = 0, dir_size = 0, file_size = 0;
    uint32_t dir_buckets, file_buckets, dir_at, file_hash_at, file_at;
    uint64_t data_size = 0;
    size_t i;

    for (i = 0; i < request->file_count; ++i) {
        if (extra_romfs_relative(sources[i].name, root)) {
            if (count >= 65536U) return false;
            ++count;
        }
    }
    romfs->nodes = (extra_romfs_node *)calloc(count, sizeof(*romfs->nodes));
    if (!romfs->nodes) return false;
    romfs->count = count;
    romfs->nodes[0].source = root;
    romfs->nodes[0].path = "";
    count = 1U;
    for (i = 0; i < request->file_count; ++i) {
        const char *path = extra_romfs_relative(sources[i].name, root);
        if (!path) continue;
        romfs->nodes[count].source = &sources[i];
        romfs->nodes[count++].path = path;
    }
    qsort(romfs->nodes, count, sizeof(*romfs->nodes), extra_romfs_compare);
    for (i = 0; i < count; ++i) {
        extra_romfs_node *node = &romfs->nodes[i];
        const char *separator = strrchr(node->path, '/');
        size_t length;
        if (extra_cancelled(request, pd) || (i && !strcmp(node[-1].path, node->path))) return false;
        node->leaf = separator ? separator + 1U : node->path;
        length = strlen(node->leaf);
        if (length > 255U || strchr(node->leaf, '\\')) return false;
        node->sibling = node->child = node->file = node->last_child = node->last_file = EXTRA_ROMFS_NONE;
        if (node->source->directory) {
            node->offset = dir_size;
            dir_size += 24U + (uint32_t)((length + 3U) & ~(size_t)3U);
            ++dirs;
        } else {
            node->offset = file_size;
            file_size += 32U + (uint32_t)((length + 3U) & ~(size_t)3U);
            ++files;
            data_size = (data_size + 15U) & ~UINT64_C(15);
            if (data_size > (uint64_t)INT64_MAX || node->source->size > (uint64_t)INT64_MAX - data_size) return false;
            node->data = data_size;
            data_size += node->source->size;
        }
        if (i) {
            uint32_t index = extra_romfs_parent(romfs->nodes, (uint32_t)i, node->path, separator ? (size_t)(separator - node->path) : 0U);
            extra_romfs_node *parent;
            uint32_t *head, *last;
            if (index == EXTRA_ROMFS_NONE || !romfs->nodes[index].source->directory) return false;
            parent = &romfs->nodes[index];
            node->parent = parent->offset;
            head = node->source->directory ? &parent->child : &parent->file;
            last = node->source->directory ? &parent->last_child : &parent->last_file;
            if (*last == EXTRA_ROMFS_NONE) *head = node->offset;
            else romfs->nodes[*last].sibling = node->offset;
            *last = (uint32_t)i;
        }
    }
    dir_buckets = extra_romfs_buckets(dirs);
    file_buckets = extra_romfs_buckets(files);
    dir_at = dir_buckets * 4U;
    file_hash_at = dir_at + dir_size;
    file_at = file_hash_at + file_buckets * 4U;
    romfs->table_size = (size_t)file_at + file_size;
    romfs->metadata_at = (EXTRA_ROMFS_DATA + data_size + 3U) & ~UINT64_C(3);
    if (romfs->metadata_at > (uint64_t)INT64_MAX - romfs->table_size) return false;
    romfs->size = romfs->metadata_at + romfs->table_size;
    romfs->tables = (uint8_t *)calloc(1U, romfs->table_size);
    if (!romfs->tables) return false;
    memset(romfs->tables, 0xff, dir_at);
    memset(romfs->tables + file_hash_at, 0xff, file_buckets * 4U);

    xx_data_set_le64(romfs->header, sizeof(romfs->header));
    xx_data_set_le64(romfs->header + 8U, romfs->metadata_at);
    xx_data_set_le64(romfs->header + 16U, dir_at);
    xx_data_set_le64(romfs->header + 24U, romfs->metadata_at + dir_at);
    xx_data_set_le64(romfs->header + 32U, dir_size);
    xx_data_set_le64(romfs->header + 40U, romfs->metadata_at + file_hash_at);
    xx_data_set_le64(romfs->header + 48U, file_buckets * 4U);
    xx_data_set_le64(romfs->header + 56U, romfs->metadata_at + file_at);
    xx_data_set_le64(romfs->header + 64U, file_size);
    xx_data_set_le64(romfs->header + 72U, EXTRA_ROMFS_DATA);

    for (i = 0; i < count; ++i) {
        const extra_romfs_node *node = &romfs->nodes[i];
        bool dir = node->source->directory;
        uint32_t length = (uint32_t)strlen(node->leaf), bucket;
        uint8_t *record = romfs->tables + (dir ? dir_at : file_at) + node->offset;
        uint8_t *buckets = romfs->tables + (dir ? 0U : file_hash_at);
        if (extra_cancelled(request, pd)) return false;
        bucket = extra_romfs_hash(node->parent, node->leaf) % (dir ? dir_buckets : file_buckets);
        xx_data_set_le32(record, node->parent);
        xx_data_set_le32(record + 4U, node->sibling);
        if (dir) {
            xx_data_set_le32(record + 8U, node->child);
            xx_data_set_le32(record + 12U, node->file);
            memcpy(record + 16U, buckets + bucket * 4U, 4U);
            xx_data_set_le32(record + 20U, length);
            memcpy(record + 24U, node->leaf, length);
        } else {
            xx_data_set_le64(record + 8U, node->data);
            xx_data_set_le64(record + 16U, node->source->size);
            memcpy(record + 24U, buckets + bucket * 4U, 4U);
            xx_data_set_le32(record + 28U, length);
            memcpy(record + 32U, node->leaf, length);
        }
        xx_data_set_le32(buckets + bucket * 4U, node->offset);
    }
    return true;
}

static bool extra_romfs_write(const extra_romfs *romfs, const xfu_request *request, xx_io_device *output, xx_pd_struct *pd)
{
    uint64_t written = sizeof(romfs->header);
    size_t i;
    if (!extra_write(output, romfs->header, sizeof(romfs->header))) return false;
    for (i = 0; i < romfs->count; ++i) {
        const extra_romfs_node *node = &romfs->nodes[i];
        uint64_t offset;
        if (node->source->directory) continue;
        offset = EXTRA_ROMFS_DATA + node->data;
        if (extra_cancelled(request, pd) || !extra_iso_zero(output, offset - written) || !extra_copy(node->source, output, request, pd)) return false;
        written = offset + node->source->size;
    }
    return !extra_cancelled(request, pd) && extra_iso_zero(output, romfs->metadata_at - written) && extra_write(output, romfs->tables, romfs->table_size);
}

#endif
