/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * UnityFS member ranges span a virtual stream of independent storage blocks.
 */
#include "../../xx_archive_reader_templates.h"
#include "../../xx_archive_output_name.h"
#include "xxfclib/formats/game/unityfs/xx_unityfs.h"
#include "../bethesda_bsa/xx_game_table.h"
#include "xxfclib/algo/lz4/xx_lz4.h"
#include "xxfclib/algo/lzma/xx_lzma.h"
#include "xxfclib/data/xx_data.h"

#define UNITY_INFO_LIMIT (16U * 1024U * 1024U)
#define UNITY_BLOCK_LIMIT (64U * 1024U * 1024U)
#define UNITY_RECORD_LIMIT 65536U

typedef struct unity_block {
    uint64_t disk, logical;
    uint32_t packed, size;
    unsigned method;
} unity_block;

typedef struct unity_layout {
    unity_block *blocks;
    uint8_t *cached_data;
    size_t refs, count, cached_index;
} unity_layout;

typedef struct unity_member {
    unity_layout *layout;
    uint64_t logical;
} unity_member;

static void unity_layout_release(unity_layout *layout)
{
    if (!layout || --layout->refs) return;
    xx_mem_free(layout->blocks);
    xx_mem_free(layout->cached_data);
    xx_mem_free(layout);
}

static void unity_member_free(void *pointer)
{
    unity_member *member = (unity_member *)pointer;
    unity_layout_release(member->layout);
    xx_mem_free(member);
}

static bool unity_method_valid(unsigned method, uint32_t packed, uint32_t size, uint32_t limit)
{
    if (method == 0U) return packed == size;
    if (!size || !packed || size > limit || packed > limit) return false;
    return (method == 1U && packed > 5U) || method == 2U || method == 3U;
}

static bool unity_decode(Abstractformat *f, uint64_t disk, uint32_t packed, unsigned method,
                         uint8_t *plain, uint32_t size, xx_pd_struct *pd)
{
    uint8_t *input, props[5];
    size_t written = 0;
    bool ok;
    if (gm_stopped(pd)) return false;
    if (!method) return pm_read(f, (int64_t)disk, plain, size);
    if (method == 1U) {
        uint32_t dict;
        if (!pm_read(f, (int64_t)disk, props, sizeof(props))) return false;
        /* No block can reference further back than its decoded size. */
        dict = xx_data_get_u32(props + 1U, 4, 0, false);
        if (dict > size) xx_data_set_le32(props + 1U, size < 4096U ? 4096U : size);
        return xx_lzma_unpack_device_to_memory(f->device, f->base_address + (int64_t)disk + 5,
                                             packed - 5U, props, sizeof(props), size,
                                             plain, size, &written, pd) && written == size;
    }
    input = (uint8_t *)xx_mem_alloc(packed);
    if (!input) return false;
    ok = pm_read(f, (int64_t)disk, input, packed) &&
         xx_lz4_decompress_block(input, packed, plain, size, &written) && written == size && !gm_stopped(pd);
    xx_mem_free(input);
    return ok;
}

/* First block whose logical end is strictly after the requested position. */
static size_t unity_block_at(const unity_layout *layout, uint64_t logical)
{
    size_t lo = 0, hi = layout->count;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2U;
        const unity_block *block = &layout->blocks[mid];
        if (block->logical + block->size <= logical) lo = mid + 1U;
        else hi = mid;
    }
    return lo;
}

static bool unity_read_range(Abstractformat *f, pm_member *m, uint64_t offset, void *out, size_t size, xx_pd_struct *pd)
{
    unity_member *member = (unity_member *)m->context;
    unity_layout *layout = member->layout;
    uint8_t *target = (uint8_t *)out;
    uint64_t logical;
    size_t index;
    if (offset > (uint64_t)m->size || size > (uint64_t)m->size - offset) return false;
    logical = member->logical + offset;
    index = unity_block_at(layout, logical);
    while (size) {
        const unity_block *block;
        size_t within, count;
        if (index >= layout->count || gm_stopped(pd)) return false;
        block = &layout->blocks[index];
        within = (size_t)(logical - block->logical);
        count = block->size - within;
        if (count > size) count = size;
        if (!block->method) {
            if (count && !pm_read(f, (int64_t)(block->disk + within), target, count)) return false;
        } else {
            if (layout->cached_index != index) {
                xx_mem_free(layout->cached_data);
                layout->cached_data = (uint8_t *)xx_mem_alloc(block->size);
                layout->cached_index = SIZE_MAX;
                if (!layout->cached_data || !unity_decode(f, block->disk, block->packed, block->method,
                                                          layout->cached_data, block->size, pd)) return false;
                layout->cached_index = index;
            }
            xx_mem_copy(target, layout->cached_data + within, count);
        }
        ++index;
        logical += count;
        target += count;
        size -= count;
    }
    return true;
}

static bool unity_add(Abstractformat *f, pm_stream *s, unity_layout *layout, const char *path, uint64_t logical, uint64_t size, uint64_t data)
{
    unity_member *member;
    pm_member *item;
    uint64_t packed = 0, disk = data;
    if (size) {
        uint64_t end = logical + size, disk_end;
        const unity_block *first = &layout->blocks[unity_block_at(layout, logical)];
        const unity_block *last = &layout->blocks[unity_block_at(layout, end - 1U)];
        disk = first->disk;
        disk_end = last->disk + last->packed;
        if (!first->method) disk += logical - first->logical;
        if (!last->method) disk_end -= last->logical + last->size - end;
        packed = disk_end - disk;
    }
    if (!pm_add(f, s, "asset.bin", (int64_t)disk, 0)) return false;
    item = &s->items[s->count - 1U];
    member = (unity_member *)xx_mem_alloc(sizeof(*member));
    if (!member) return false;
    member->layout = layout;
    member->logical = logical;
    ++layout->refs;
    item->context = member;
    item->free_context = unity_member_free;
    item->read_range = unity_read_range;
    item->size = (int64_t)size;
    item->packed_size = (int64_t)packed;
    item->display_name = xx_archive_output_name(path, 65001U, XX_ARCHIVE_NAME_ESCAPE_COLON);
    /* A path which cannot be represented safely uses the numbered leaf. */
    if (item->display_name && !xx_archive_relative_name_ok(item->display_name)) {
        xx_mem_free(item->display_name);
        item->display_name = NULL;
    }
    return true;
}

/* Sort by path segments so a file that would also be a directory always
 * immediately precedes its descendants. Fold ASCII case across platforms. */
static unsigned unity_path_char(unsigned char c)
{
    if (!c) return 0;
    if (c == '/') return 1;
    return (c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c) + 2U;
}

static int unity_path_compare(const void *a, const void *b)
{
    const unsigned char *left = (const unsigned char *)*(const char *const *)a;
    const unsigned char *right = (const unsigned char *)*(const char *const *)b;
    while (*left && unity_path_char(*left) == unity_path_char(*right)) { ++left; ++right; }
    return (int)unity_path_char(*left) - (int)unity_path_char(*right);
}

static bool unity_safe_paths(pm_stream *s)
{
    const char **names;
    size_t i;
    if (s->count < 2U) return true;
    names = (const char **)xx_mem_alloc(s->count * sizeof(*names));
    if (!names) return false;
    for (i = 0; i < s->count; ++i) names[i] = s->items[i].display_name ? s->items[i].display_name : s->items[i].name;
    xx_rt_qsort(names, s->count, sizeof(*names), unity_path_compare);
    for (i = 1U; i < s->count; ++i) {
        const unsigned char *left = (const unsigned char *)names[i - 1U];
        const unsigned char *right = (const unsigned char *)names[i];
        while (*left && unity_path_char(*left) == unity_path_char(*right)) { ++left; ++right; }
        if (!*left && (!*right || *right == '/')) {
            /* The numbered names remain distinct even for ambiguous input. */
            for (i = 0; i < s->count; ++i) {
                xx_mem_free(s->items[i].display_name);
                s->items[i].display_name = NULL;
            }
            break;
        }
    }
    xx_mem_free(names);
    return true;
}

static bool pm_parse(Abstractformat *f, pm_stream *s, xx_pd_struct *pd)
{
    uint8_t h[20], *table = NULL;
    uint32_t ver, packed, plain, flags, blocks, nodes, i;
    uint64_t at = 12U, used, size, info, data, disk, limit, sum = 0;
    int64_t total = pm_available(f);
    size_t position = 20U;
    unity_layout *layout = NULL;
    bool ok = false;
    if (!gm_read(f, total, 0, h, 12) || xx_rt_memcmp(h, "UnityFS\0", 8)) return false;
    ver = xx_data_get_u32(h + 8U, 4, 0, true);
    if (ver < 6U || ver > 8U) return false;
    for (i = 0; i < 2U; ++i) {
        if (at > (uint64_t)total) return false;
        limit = (uint64_t)total - at;
        if (limit > 256U) limit = 256U;
        if (!gm_string(f, total, at, limit, &used)) return false;
        at += used;
    }
    if (!gm_read(f, total, at, h, sizeof(h))) return false;
    size = xx_data_get_u64(h, 8, 0, true);
    packed = xx_data_get_u32(h + 8U, 4, 0, true);
    plain = xx_data_get_u32(h + 12U, 4, 0, true);
    flags = xx_data_get_u32(h + 16U, 4, 0, true);
    at += sizeof(h);
    if (size > (uint64_t)total || size < at || plain < 24U || plain > UNITY_INFO_LIMIT || packed > UNITY_INFO_LIMIT ||
        (flags & ~0x2ffU) || !(flags & 0x40U) || !unity_method_valid(flags & 0x3fU, packed, plain, UNITY_INFO_LIMIT)) return false;
    if (ver >= 7U) at = (at + 15U) & ~(uint64_t)15U;
    if (at > size || packed > size - at) return false;
    if (flags & 0x80U) {
        info = size - packed;
        data = at;
        limit = info;
    } else {
        info = at;
        data = at + packed;
        limit = size;
    }
    if (flags & 0x200U) data = (data + 15U) & ~(uint64_t)15U;
    if (data > limit) return false;
    table = (uint8_t *)xx_mem_alloc(plain);
    if (!table || !unity_decode(f, info, packed, flags & 0x3fU, table, plain, pd)) goto done;
    blocks = xx_data_get_u32(table + 16U, 4, 0, true);
    if (!blocks || blocks > UNITY_RECORD_LIMIT || (uint64_t)blocks * 10U + 24U > plain) goto done;
    layout = (unity_layout *)xx_mem_alloc(sizeof(*layout));
    if (!layout) goto done;
    xx_mem_zero(layout, sizeof(*layout));
    layout->refs = 1U;
    layout->count = blocks;
    layout->cached_index = SIZE_MAX;
    layout->blocks = (unity_block *)xx_mem_alloc((size_t)blocks * sizeof(*layout->blocks));
    if (!layout->blocks) goto done;
    disk = data;
    for (i = 0; i < blocks; ++i) {
        unity_block *block = &layout->blocks[i];
        uint16_t block_flags = xx_data_get_u16(table + position + 8U, 2, 0, true);
        block->disk = disk;
        block->logical = sum;
        block->size = xx_data_get_u32(table + position, 4, 0, true);
        block->packed = xx_data_get_u32(table + position + 4U, 4, 0, true);
        block->method = block_flags & 0x3fU;
        position += 10U;
        if (gm_stopped(pd) || (block_flags & ~0x7fU) || block->packed > limit - disk ||
            !unity_method_valid(block->method, block->packed, block->size, UNITY_BLOCK_LIMIT)) goto done;
        disk += block->packed;
        sum += block->size;
    }
    nodes = xx_data_get_u32(table + position, 4, 0, true);
    position += 4U;
    if (nodes > UNITY_RECORD_LIMIT || (uint64_t)nodes * 22U > plain - position) goto done;
    s->size = (int64_t)size;
    for (i = 0; i < nodes; ++i) {
        const uint8_t *path, *end;
        uint64_t logical, length;
        if (gm_stopped(pd) || plain - position < 22U) goto done;
        logical = xx_data_get_u64(table + position, 8, 0, true);
        length = xx_data_get_u64(table + position + 8U, 8, 0, true);
        position += 20U;
        path = table + position;
        end = (const uint8_t *)xx_rt_memchr(path, 0, plain - position < 4096U ? plain - position : 4096U);
        if (!end || end == path || logical > sum || length > sum - logical ||
            !unity_add(f, s, layout, (const char *)path, logical, length, data)) goto done;
        position += (size_t)(end - path) + 1U;
    }
    ok = position == plain && unity_safe_paths(s);
done:
    unity_layout_release(layout);
    xx_mem_free(table);
    return ok;
}

void xx_unityfs_init(xx_unityfs *r, xx_io_device *d, int64_t b)
XX_PAYLOAD_INIT_BODY(r, d, b, XX_FILE_TYPE_UNITYFS, "bin")
xx_unityfs *xx_unityfs_create(xx_io_device *d, int64_t b)
XX_ARCHIVE_CREATE_BODY(xx_unityfs, r, xx_unityfs_init, d, b)
void xx_unityfs_destroy(xx_unityfs *r)
{
    if (r) xx_format_cleanup_extra_parameters(&r->format);
}
void xx_unityfs_free(xx_unityfs *r)
{
    if (r) {
        xx_unityfs_destroy(r);
        xx_mem_free(r);
    }
}
bool xx_unityfs_check_is_valid(Abstractformat *f, xx_pd_struct *pd)
{
    return pm_valid(f, pd);
}
bool xx_unityfs_handle_base_info(Abstractformat *f, xx_pd_struct *pd)
{
    return pm_handle(f, pd);
}
