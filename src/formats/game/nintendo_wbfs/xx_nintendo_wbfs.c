/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * Layout reference: https://raw.githubusercontent.com/dolphin-emu/dolphin/master/Source/Core/DiscIO/WbfsBlob.cpp
 * WBFS (Wii Backup File System) partitions and image files, read like XArchive's XWBFSArchive: host sector shift
 * 9..16, WBFS block shift 18..31, every used slot of the disc table. Each disc is one member "<GAMEID>.iso", the
 * logical Wii disc: stored WBFS blocks at their disc offsets, blocks that are not stored as zeros. A member keeps
 * only its block map and serves any range of the image from it on demand; the image is never allocated or staged.
 * Split .wbf files, the game filesystem and decryption are not handled.
 *
 * Layout (big-endian):
 *   host sector 0   "WBFS", u32 number of host sectors, u8 host sector shift, u8 WBFS block shift, 2 bytes
 *                   padding, then one byte per disc slot (nonzero = used) up to the end of the host sector.
 *   disc info       slot i at host_sector_size + i * disc_info_size: the 0x100-byte Wii disc header copy (game
 *                   ID at 0, Wii magic 0x5D1C9EA3 at 0x18), then one u16 per disc block (0 = not stored, else
 *                   the physical WBFS block holding it), padded to a host sector.
 *   physical block  n at n * block_size; block 0 holds the header, the disc infos and the free-block map.
 * Geometry:
 *   map_entries = 286864 >> (block_shift - 15), disc_info_size = align(0x100 + 2 * map_entries, host sector);
 *   physical blocks: every whole block inside the declared size. Trimmed .wbfs files end after their last used
 *   block, so the size is any multiple of the block size.
 *   layout_blocks = ((host_sectors / 0x8000) * host_sector_size) >> (block_shift - 15), the count libwbfs rounds
 *   down (to 16 MiB at sector shift 9). It only places the free-block map, at host sector
 *   (block_size - layout_blocks / 8) >> host_sector_shift; the disc infos end before that map. It is not a limit
 *   for stored blocks: as one it refuses the last partial 16 MiB, and every volume below 16 MiB (Qt does that).
 * Validated: magic, shifts, declared size inside the file, two whole blocks, every used slot below the slot limit
 * and at most 4096 discs, the Wii magic, disc block 0 stored, every stored physical block inside the declared size
 * and owned by one disc block of one disc only. The reserved bytes 10..11 are not checked, and a volume without
 * discs is valid and has no members, both as in Qt. Game ID characters outside 0-9A-Za-z become '_' in the name.
 * Disc length: 143432 Wii sectors, or 286864 (dual layer) when a block of the upper half of the map is stored;
 * disc blocks past the map, and the tail a block-rounded map does not cover, read as zeros.
 * Memory: the disc infos share one WBFS block with the header and there are at most 4096 discs, so one parse (block
 * maps, member table, names, scratch buffers) stays below 6.5 MiB for every geometry; the worst case is about 6 MiB,
 * 4084 discs with 4 KiB host sectors and 16 MiB blocks.
 */
#include "../../xx_archive_reader_templates.h"
#include "xxfclib/formats/game/nintendo_wbfs/xx_nintendo_wbfs.h"
#include "../../xx_payload_members.h"
#include "xxfclib/data/xx_data.h"

#define WBFS_FIXED_HEADER 12U
#define WBFS_DISC_HEADER 0x100U
#define WBFS_WII_SECTOR_SHIFT 15U
#define WBFS_WII_SECTOR_SIZE 0x8000ULL
#define WBFS_WII_SECTORS_PER_DISC (143432ULL * 2U)
#define WBFS_WII_DISC_MAGIC 0x5d1c9ea3U
#define WBFS_MAX_DISCS 4096U
#define WBFS_MAX_BLOCKS 0xffffU

typedef struct wbfs_geometry {
    uint64_t total;          /* declared size: host sectors * host sector size */
    uint64_t hd_size;        /* host sector size */
    uint64_t block_size;     /* WBFS block size */
    uint64_t wbfs_blocks;    /* whole WBFS blocks inside the declared size; limit of stored blocks */
    uint64_t map_entries;    /* disc blocks per disc map */
    uint64_t disc_info_size; /* one disc info, padded to a host sector */
    uint64_t table_slots;    /* slot bytes in host sector 0 */
    uint64_t max_slots;      /* slots whose disc info ends before the free-block map */
    unsigned hd_shift, block_shift;
} wbfs_geometry;

static bool stop(xx_pd_struct *pd)
{
    return pd && xx_pd_is_stopped(pd);
}
static bool wbfs_geometry_read(Abstractformat *f, wbfs_geometry *g)
{
    uint8_t h[WBFS_FIXED_HEADER];
    uint64_t hd_sectors, delta, layout_blocks, free_lba;
    int64_t available = pm_available(f);
    if (available < (int64_t)WBFS_FIXED_HEADER || !pm_read(f, 0, h, sizeof(h)) || xx_rt_memcmp(h, "WBFS", 4U)) return false;
    hd_sectors = xx_data_get_u32(h, sizeof(h), 4U, true);
    g->hd_shift = h[8];
    g->block_shift = h[9];
    if (!hd_sectors || g->hd_shift < 9U || g->hd_shift > 16U || g->block_shift < 18U || g->block_shift > 31U) return false;
    g->hd_size = 1ULL << g->hd_shift;
    g->block_size = 1ULL << g->block_shift;
    g->total = hd_sectors << g->hd_shift; /* below 2^48 */
    if (g->total < g->hd_size || g->total > (uint64_t)available) return false;
    delta = g->block_shift - WBFS_WII_SECTOR_SHIFT; /* 3..16 */
    g->wbfs_blocks = g->total >> g->block_shift; /* above 0xffff is fine: a map entry cannot name those blocks */
    g->map_entries = WBFS_WII_SECTORS_PER_DISC >> delta; /* 4..35858 */
    if (g->wbfs_blocks <= 1U) return false;
    g->disc_info_size = (WBFS_DISC_HEADER + g->map_entries * 2U + g->hd_size - 1U) & ~(g->hd_size - 1U);
    /* libwbfs's rounded, 16-bit block count; used for the position of the free-block map only (see above). */
    layout_blocks = ((hd_sectors / WBFS_WII_SECTOR_SIZE) * g->hd_size) >> delta;
    if (layout_blocks > WBFS_MAX_BLOCKS) layout_blocks = WBFS_MAX_BLOCKS;
    free_lba = (g->block_size - layout_blocks / 8U) >> g->hd_shift; /* block_size >= 2^18, layout_blocks / 8 < 2^13 */
    if (free_lba <= 1U) return false;
    g->table_slots = g->hd_size - WBFS_FIXED_HEADER;
    g->max_slots = (free_lba - 1U) / (g->disc_info_size >> g->hd_shift);
    if (g->max_slots > g->table_slots) g->max_slots = g->table_slots;
    return true;
}
/* One disc: the block map of its disc info (u16 big-endian per disc block), stored behind the structure. */
typedef struct wbfs_disc {
    const uint8_t *map;
    size_t map_bytes;
    unsigned block_shift;
} wbfs_disc;
static wbfs_disc *wbfs_disc_create(const uint8_t *map, size_t map_bytes, unsigned block_shift)
{
    wbfs_disc *disc = (wbfs_disc *)xx_mem_alloc(sizeof(*disc) + map_bytes);
    if (disc) {
        xx_rt_memcpy(disc + 1, map, map_bytes);
        disc->map = (const uint8_t *)(disc + 1);
        disc->map_bytes = map_bytes;
        disc->block_shift = block_shift;
    }
    return disc;
}
/* pm_member.read_range: disc block i is at i << block_shift; a block that is not stored, and everything past the
 * map, is zeros. The parse checked that every stored block lies inside the file. */
static bool wbfs_disc_read(Abstractformat *f, pm_member *m, uint64_t at, void *data, size_t n, xx_pd_struct *pd)
{
    const wbfs_disc *disc = m ? (const wbfs_disc *)m->context : NULL;
    uint8_t *out = (uint8_t *)data;
    if (!disc || !out || m->size < 0 || at > (uint64_t)m->size || n > (uint64_t)m->size - at) return false;
    while (n) {
        uint64_t index = at >> disc->block_shift, inside = at - (index << disc->block_shift), left = (1ULL << disc->block_shift) - inside;
        uint64_t physical = index < disc->map_bytes / 2U ? xx_data_get_u16(disc->map, disc->map_bytes, (size_t)index * 2U, true) : 0;
        size_t part = left < n ? (size_t)left : n;
        if (stop(pd)) return false;
        if (!physical) xx_mem_set(out, 0, part);
        else if (!pm_read(f, (int64_t)((physical << disc->block_shift) + inside), out, part)) return false;
        out += part;
        at += part;
        n -= part;
    }
    return true;
}
/* Without regard to case: the images must not overwrite each other on a case-insensitive filesystem. */
static bool wbfs_name_taken(const pm_stream *s, const char *name)
{
    size_t i;
    for (i = 0; i < s->count; ++i)
        if (s->items[i].display_name && !xx_str_icmp(s->items[i].display_name, name)) return true;
    return false;
}
static bool pm_parse(Abstractformat *f, pm_stream *s, xx_pd_struct *pd)
{
    wbfs_geometry g;
    uint8_t *slots = NULL, *info = NULL, *owned = NULL;
    uint64_t i, discs = 0, info_bytes;
    bool result = false;
    if (!wbfs_geometry_read(f, &g)) return false;
    info_bytes = WBFS_DISC_HEADER + g.map_entries * 2U; /* the padding after the map is not read */
    slots = (uint8_t *)xx_mem_alloc((size_t)g.table_slots);
    info = (uint8_t *)xx_mem_alloc((size_t)info_bytes);
    owned = (uint8_t *)xx_mem_calloc((WBFS_MAX_BLOCKS + 1U) / 8U, 1U); /* one bit per physical block, all discs */
    if (!slots || !info || !owned || !pm_read(f, WBFS_FIXED_HEADER, slots, (size_t)g.table_slots)) goto done;
    for (i = 0; i < g.table_slots; ++i) {
        uint64_t offset, j, stored = 0, highest = 0, disc_size, suffix = i + 1U;
        char id[7], name[48];
        wbfs_disc *disc;
        pm_member *m;
        if (stop(pd)) goto done;
        if (!slots[i]) continue;
        if (i >= g.max_slots || ++discs > WBFS_MAX_DISCS) goto done;
        offset = g.hd_size + i * g.disc_info_size;
        if (offset > g.total || g.disc_info_size > g.total - offset || !pm_read(f, (int64_t)offset, info, (size_t)info_bytes)) goto done;
        for (j = 0; j < 6U; ++j) {
            uint8_t c = info[j];
            id[j] = (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ? (char)c : '_';
        }
        id[6] = 0;
        if (xx_data_get_u32(info, (size_t)info_bytes, 0x18U, true) != WBFS_WII_DISC_MAGIC || !xx_data_get_u16(info, (size_t)info_bytes, WBFS_DISC_HEADER, true)) goto done;
        for (j = 0; j < g.map_entries; ++j) {
            uint64_t physical = xx_data_get_u16(info, (size_t)info_bytes, (size_t)(WBFS_DISC_HEADER + j * 2U), true);
            if (!physical) continue;
            if (physical >= g.wbfs_blocks || ((owned[physical >> 3] >> (physical & 7U)) & 1U)) goto done;
            owned[physical >> 3] = (uint8_t)(owned[physical >> 3] | (1U << (physical & 7U)));
            ++stored;
            highest = j;
        }
        disc_size = (highest >= g.map_entries / 2U ? WBFS_WII_SECTORS_PER_DISC : WBFS_WII_SECTORS_PER_DISC / 2U) * WBFS_WII_SECTOR_SIZE;
        /* A repeated game ID becomes "<ID>-<n>.iso", n counting up from the slot number + 1 (as in Qt). */
        xx_rt_snprintf(name, sizeof(name), "%s.iso", id);
        while (wbfs_name_taken(s, name)) {
            if (stop(pd)) goto done;
            xx_rt_snprintf(name, sizeof(name), "%s-%llu.iso", id, (unsigned long long)suffix++);
        }
        disc = wbfs_disc_create(info + WBFS_DISC_HEADER, (size_t)(g.map_entries * 2U), g.block_shift);
        if (!disc) goto done;
        /* Reported like Qt: the member starts at its disc info; packed size = the stored blocks. */
        if (!pm_add(f, s, name, (int64_t)offset, 0)) {
            xx_mem_free(disc);
            goto done;
        }
        m = &s->items[s->count - 1U];
        m->context = disc;
        m->free_context = xx_mem_free;
        m->read_range = wbfs_disc_read;
        m->size = (int64_t)disc_size;
        m->packed_size = (int64_t)(stored << g.block_shift);
        m->display_name = xx_str_dup(name);
        if (!m->display_name) goto done;
    }
    s->size = (int64_t)g.total;
    result = true;
done:
    xx_mem_free(slots);
    xx_mem_free(info);
    xx_mem_free(owned);
    return result;
}

void xx_nintendo_wbfs_init(xx_nintendo_wbfs *r, xx_io_device *d, int64_t b)
XX_PAYLOAD_INIT_BODY(r, d, b, XX_FILE_TYPE_NINTENDO_WBFS, "wbfs")
xx_nintendo_wbfs *xx_nintendo_wbfs_create(xx_io_device *d, int64_t b)
XX_ARCHIVE_CREATE_BODY(xx_nintendo_wbfs, r, xx_nintendo_wbfs_init, d, b)
void xx_nintendo_wbfs_destroy(xx_nintendo_wbfs *r)
{
    if (r) xx_format_cleanup_extra_parameters(&r->format);
}
void xx_nintendo_wbfs_free(xx_nintendo_wbfs *r)
{
    if (r) {
        xx_nintendo_wbfs_destroy(r);
        xx_mem_free(r);
    }
}
bool xx_nintendo_wbfs_check_is_valid(Abstractformat *f, xx_pd_struct *pd)
{
    return pm_valid(f, pd);
}
bool xx_nintendo_wbfs_handle_base_info(Abstractformat *f, xx_pd_struct *pd)
{
    return pm_handle(f, pd);
}
