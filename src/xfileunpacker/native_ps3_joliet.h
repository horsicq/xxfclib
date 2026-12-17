/* SPDX-License-Identifier: MIT */
#ifndef XFU_NATIVE_PS3_JOLIET_H
#define XFU_NATIVE_PS3_JOLIET_H

typedef struct extra_joliet_layout {
    uint32_t path_table, path_bytes, path_sectors;
} extra_joliet_layout;

static bool extra_joliet_measure(extra_joliet_layout *layout, extra_iso_node *nodes, size_t count, const size_t *order, size_t directories,
                                 const extra_source *sources, uint32_t *sector)
{
    size_t i, j;
    uint64_t bytes = 0;
    for (i = 0; i < directories; ++i)
        bytes += i ? 8U + strlen(nodes[order[i]].name) * 2U : 10U;
    if (bytes > UINT32_MAX) return false;
    layout->path_bytes = (uint32_t)bytes;
    layout->path_table = *sector;
    layout->path_sectors = (uint32_t)((bytes + EXTRA_ISO_BLOCK - 1U) / EXTRA_ISO_BLOCK);
    if (layout->path_sectors > (UINT32_MAX - *sector) / 2U) return false;
    *sector += layout->path_sectors * 2U;
    for (i = 0; i < directories; ++i) {
        extra_iso_node *node = &nodes[order[i]];
        size_t used = extra_iso_record_length(1U, 0U, false) * 2U;
        for (j = 1U; j < count; ++j) {
            const extra_iso_node *child = &nodes[j];
            uint64_t file_size, records;
            size_t length;
            if (child->parent != order[i]) continue;
            file_size = child->directory ? 0U : sources[child->source].joined_size;
            records = file_size > UINT32_MAX ? 2U + (file_size - UINT32_MAX - 1U) / EXTRA_ISO_EXTENT : 1U;
            length = extra_iso_record_length(strlen(child->name) * 2U, 0U, false);
            if (records > UINT32_MAX / EXTRA_ISO_BLOCK) return false;
            while (records--) if (!extra_iso_consume(&used, length)) return false;
        }
        if (used > UINT32_MAX - EXTRA_ISO_BLOCK + 1U) return false;
        node->joliet_size = (uint32_t)((used + EXTRA_ISO_BLOCK - 1U) / EXTRA_ISO_BLOCK * EXTRA_ISO_BLOCK);
        node->joliet_extent = *sector;
        if (node->joliet_size / EXTRA_ISO_BLOCK > UINT32_MAX - *sector) return false;
        *sector += node->joliet_size / EXTRA_ISO_BLOCK;
    }
    return true;
}

static void extra_joliet_text(unsigned char *dest, size_t length, const char *text)
{
    size_t i;
    for (i = 0; i < length; i += 2U) {
        dest[i] = 0;
        dest[i + 1U] = *text ? (unsigned char)*text++ : ' ';
    }
}

static bool extra_joliet_header(unsigned char *svd, const unsigned char *pvd, const extra_joliet_layout *layout, const extra_iso_node *root)
{
    const unsigned char dot = 0;
    memcpy(svd, pvd, EXTRA_ISO_BLOCK);
    svd[0] = 2U;
    extra_joliet_text(svd + 8U, 32U, "");
    extra_joliet_text(svd + 40U, 32U, "PS3VOLUME");
    extra_joliet_text(svd + 190U, 128U, "PS3VOLUME");
    memcpy(svd + 88U, "%/E", 3U);
    extra_iso_both32(svd + 132U, layout->path_bytes);
    extra_put32le(svd + 140U, layout->path_table);
    extra_put32be(svd + 148U, layout->path_table + layout->path_sectors);
    return extra_iso_record(svd + 156U, EXTRA_ISO_BLOCK - 156U, root->joliet_extent, root->joliet_size,
                            &dot, 1U, NULL, true, false, time(NULL)) != 0U;
}

static bool extra_joliet_write(const xfu_request *request, xx_io_device *output, xx_pd_struct *pd, const extra_joliet_layout *layout,
                               const extra_iso_node *nodes, size_t count, const size_t *order, size_t directories, const extra_source *sources)
{
    size_t i, j, endian, path_bytes = (size_t)layout->path_sectors * EXTRA_ISO_BLOCK;
    unsigned char *path = (unsigned char *)calloc(path_bytes, 1U);
    static const unsigned char dot = 0, dotdot = 1;
    if (!path) return false;
    for (endian = 0; endian < 2; ++endian) {
        size_t at = 0;
        for (i = 0; i < directories; ++i) {
            const extra_iso_node *node = &nodes[order[i]];
            unsigned char *entry = path + at;
            size_t id = i ? extra_iso_joliet_id(node->name, entry + 8U) : 1U;
            uint16_t parent = i ? nodes[node->parent].number : 1U;
            entry[0] = (unsigned char)id;
            if (endian) {
                extra_put32be(entry + 2U, node->joliet_extent);
                extra_put16be(entry + 6U, parent);
            } else {
                extra_put32le(entry + 2U, node->joliet_extent);
                extra_put16le(entry + 6U, parent);
            }
            at += 8U + id + (id & 1U);
        }
        if (!extra_write(output, path, path_bytes)) {
            free(path);
            return false;
        }
    }
    free(path);
    for (i = 0; i < directories; ++i) {
        const extra_iso_node *node = &nodes[order[i]], *parent = &nodes[node->parent];
        int64_t stamp = node->source == SIZE_MAX ? (int64_t)time(NULL) : sources[node->source].mtime;
        unsigned char *dir;
        size_t at = 0;
        bool ok;
        if (extra_cancelled(request, pd)) return false;
        dir = (unsigned char *)calloc(node->joliet_size, 1U);
        if (!dir) return false;
        ok = extra_iso_add_record(dir, node->joliet_size, &at, node->joliet_extent, node->joliet_size, &dot, 1U, NULL, true, false, false, stamp) &&
             extra_iso_add_record(dir, node->joliet_size, &at, parent->joliet_extent, parent->joliet_size, &dotdot, 1U, NULL, true, false, false, stamp);
        for (j = 1U; j < count && ok; ++j) {
            const extra_iso_node *child = &nodes[j];
            unsigned char id[128];
            size_t id_length;
            uint64_t size;
            uint32_t extent;
            int64_t mtime;
            if (child->parent != order[i]) continue;
            id_length = extra_iso_joliet_id(child->name, id);
            size = child->directory ? child->joliet_size : sources[child->source].joined_size;
            extent = child->directory ? child->joliet_extent : child->extent;
            mtime = child->source == SIZE_MAX ? stamp : sources[child->source].mtime;
            do {
                bool more = size > UINT32_MAX;
                uint32_t piece = more ? EXTRA_ISO_EXTENT : (uint32_t)size;
                ok = extra_iso_add_record(dir, node->joliet_size, &at, extent, piece, id, id_length, NULL, child->directory, false, more, mtime);
                size -= piece;
                if (more) extent += piece / EXTRA_ISO_BLOCK;
            } while (size && ok);
        }
        if (ok) ok = extra_write(output, dir, node->joliet_size);
        free(dir);
        if (!ok) return false;
    }
    return true;
}
#endif
