/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Native read-only ZFS lister/extractor for the volume reader (no helper).
 * Written from the published on-disk format (ZFS On-Disk Specification and the
 * documented later additions); no foreign code.
 *
 * Supported:
 *   - a pool made of ONE top-level leaf vdev (a disk or a file image): the four
 *     vdev labels, the uberblock ring (the checksummed uberblock with the
 *     highest txg wins), pool versions 1..28 and feature-flag pools (5000);
 *   - block pointers: up to three copies (the next DVA is tried when one does
 *     not read or verify), holes, embedded data (embedded_data feature),
 *     ashift 9..13, logical blocks up to 16 MiB (large_blocks);
 *   - compression: off, lzjb, zle, gzip-1..9, lz4, zstd, empty;
 *   - checksums verified: fletcher2, fletcher4, sha256 (others are not
 *     verified, see vr_zfs_bp_read);
 *   - the MOS, the DSL directory tree (the root dataset and its child
 *     filesystems, each child below a directory with its name), object sets,
 *     dnodes of 512 bytes and large dnodes (large_dnode), indirection of any
 *     depth, micro and fat ZAP objects;
 *   - ZPL files with a znode bonus (old pools) or system attributes (SA, bonus
 *     and spill block): regular files (sparse parts read as zeros), empty
 *     files, directories, symbolic links, hard links (every name is listed).
 * Not supported: mirror/raidz/draid/multi-vdev pools, gang blocks, encrypted
 * datasets, snapshots and clones as separate trees, zvols, device nodes, fifos,
 * sockets, extended attributes, big-endian pools are decoded but were never
 * tested, replaying the intent log (ZIL).
 *
 * Every size, offset and index read from the image is range-checked; trees are
 * walked iteratively with level limits; directories are visited once. */
#include "xxfclib/algo/lz4/xx_lz4.h"
#include "xxfclib/algo/zstd/xx_zstd.h"

#define VR_ZFS_LABEL_SIZE UINT64_C(262144)
#define VR_ZFS_DATA_START UINT64_C(0x400000) /* two front labels and the boot block */
#define VR_ZFS_MAX_BLOCK (UINT32_C(16) << 20u)
#define VR_ZFS_MAX_LEVELS 12U
#define VR_ZFS_DNODE_HEAD 448U /* fixed part and three block pointers */
#define VR_ZFS_RAW_SIZE 16384U /* the largest dnode */
#define VR_ZFS_MAX_NAME 1024U
#define VR_ZFS_MAX_PATH 4096U
/* Blocks of one fat ZAP. A 16 KiB leaf holds up to 212 entries (638 chunks,
 * three per entry at least), a larger leaf more; the volume reader lists at
 * most 1,000,000 members, so 65536 leaves leave room for a directory of that
 * size whose leaves are less than a tenth full. */
#define VR_ZFS_MAX_ZAP_BLOCKS (UINT64_C(1) << 16u)
#define VR_ZFS_MAX_DATASETS 4096U

typedef struct vr_zfs_io {
    Abstractformat *format;
    xx_pd_struct *pd;
    uint64_t size; /* image bytes */
    uint8_t *tmp;  /* physical block scratch */
    size_t tmp_size;
    /* Every buffer and retained member is charged to `used`; it never
     * exceeds `budget` (the memory limit option, 256 MiB at most). */
    uint64_t budget, used;
    /* Physical block reads so far, and how many the work done so far allows
     * (0 = not limited: a file is read front to back, each block once). */
    uint64_t reads, read_limit;
    bool be;
} vr_zfs_io;

/* A dnode opened for reading, with one cached block per tree level. */
typedef struct vr_zfs_dn {
    uint8_t type, bonus_type, levels, pointers, indirect_shift, flags;
    uint32_t block_size, bonus_size;
    uint64_t max_block;
    uint8_t bp[3][128];
    uint8_t *indirect[VR_ZFS_MAX_LEVELS];
    uint64_t indirect_id[VR_ZFS_MAX_LEVELS];
    uint8_t indirect_state[VR_ZFS_MAX_LEVELS]; /* 0 empty, 1 data, 2 hole */
    uint64_t charged; /* bytes of the buffers below */
    uint8_t *data;
    uint64_t data_id, data_span; /* data_span: see vr_zfs_dn_block, for a hole */
    bool data_valid, data_hole;
} vr_zfs_dn;

typedef struct vr_zfs_layout {
    uint32_t number;
    uint16_t count;
    uint16_t ids[61];
} vr_zfs_layout;

typedef struct vr_zfs_dir {
    uint64_t object;
    char *path;
} vr_zfs_dir;

typedef struct vr_zfs_set {
    uint64_t *keys;
    size_t count, capacity;
} vr_zfs_set;

/* What a regular file member keeps: enough of its dnode to read it later. */
typedef struct vr_zfs_file {
    uint64_t size;
    bool be;
    uint8_t dnode[VR_ZFS_DNODE_HEAD];
} vr_zfs_file;

typedef struct vr_zfs {
    vr_zfs_io io;
    pm_stream *stream;
    uint64_t max_member;
    uint64_t zap_blocks, zap_limit; /* fat ZAP blocks read, and the limit for this image */
    vr_zfs_dn mos, os;
    uint8_t *raw;   /* dnode scratch, VR_ZFS_RAW_SIZE */
    uint8_t *spill; /* spill block scratch, 128 KiB, on demand */
    /* system attributes of the dataset being read */
    uint16_t sa_length[256];
    bool sa_known[256];
    unsigned sa_mode, sa_size, sa_link;
    vr_zfs_layout *layouts;
    size_t layout_count, layout_capacity;
    /* directories of the dataset being read */
    vr_zfs_dir *dirs;
    size_t dir_count, dir_capacity;
    vr_zfs_set seen;
    /* DSL directories still to read */
    vr_zfs_dir *datasets;
    size_t dataset_count, dataset_capacity;
    unsigned datasets_read;
    uint64_t lookup_value;
    const char *lookup_name;
    bool lookup_found;
    size_t path_length;
    char path[VR_ZFS_MAX_PATH + 8U];
    char name[VR_ZFS_MAX_NAME + 8U];
    uint8_t value[512];
} vr_zfs;

static uint64_t vr_zfs_u64(const vr_zfs_io *io, const uint8_t *p)
{
    return xx_data_get_u64(p, 8, 0, io->be);
}

static uint8_t *vr_zfs_buffer(vr_zfs_io *io, size_t size)
{
    uint8_t *buffer;
    if (size > io->budget || io->used > io->budget - size) return NULL;
    buffer = (uint8_t *)xx_mem_alloc(size ? size : 1U);
    if (buffer) io->used += size;
    return buffer;
}

static void vr_zfs_release(vr_zfs_io *io, void *buffer, size_t size)
{
    if (buffer) {
        xx_mem_free(buffer);
        io->used -= size;
    }
}

static bool vr_zfs_charge(vr_zfs_io *io, uint64_t bytes)
{
    if (bytes > io->budget || io->used > io->budget - bytes) return false;
    io->used += bytes;
    return true;
}

static uint64_t vr_zfs_shr(uint64_t value, unsigned shift)
{
    return shift >= 64U ? 0U : value >> shift;
}

/* ------------------------------------------------------------ checksums -- */

static void vr_zfs_fletcher4(const uint8_t *data, size_t size, bool be, uint64_t sum[4])
{
    uint64_t a = 0, b = 0, c = 0, d = 0;
    for (size_t i = 0; i + 4U <= size; i += 4U) {
        a += xx_data_get_u32(data + i, 4, 0, be);
        b += a;
        c += b;
        d += c;
    }
    sum[0] = a;
    sum[1] = b;
    sum[2] = c;
    sum[3] = d;
}

static void vr_zfs_fletcher2(const uint8_t *data, size_t size, bool be, uint64_t sum[4])
{
    uint64_t a0 = 0, a1 = 0, b0 = 0, b1 = 0;
    for (size_t i = 0; i + 16U <= size; i += 16U) {
        a0 += xx_data_get_u64(data + i, 8, 0, be);
        a1 += xx_data_get_u64(data + i + 8U, 8, 0, be);
        b0 += a0;
        b1 += a1;
    }
    sum[0] = a0;
    sum[1] = a1;
    sum[2] = b0;
    sum[3] = b1;
}

static bool vr_zfs_sha256(const uint8_t *data, size_t size, uint64_t sum[4])
{
    uint8_t digest[32];
    if (!xx_sha256_memory(data, size, digest)) return false;
    for (unsigned i = 0; i < 4U; ++i) sum[i] = xx_data_get_u64(digest + i * 8U, 8, 0, true);
    return true;
}

/* ---------------------------------------------------------- compression -- */

/* LZJB: a copy map byte precedes every eight items; a set bit is a match of
 * 3..66 bytes (6 bits) at a distance of up to 1023 (10 bits), else a literal. */
static bool vr_zfs_lzjb(const uint8_t *src, size_t src_size, uint8_t *dst, size_t dst_size)
{
    size_t in = 0, out = 0;
    unsigned map = 0, mask = 0x80U;
    while (out < dst_size) {
        mask <<= 1u;
        if (mask == 0x100U) {
            if (in >= src_size) return false;
            mask = 1U;
            map = src[in++];
        }
        if (map & mask) {
            size_t length, distance;
            if (src_size - in < 2U) return false;
            length = (size_t)(src[in] >> 2u) + 3U;
            distance = (((size_t)src[in] << 8u) | src[in + 1U]) & 0x3ffU;
            in += 2U;
            if (!distance || distance > out) return false;
            while (length-- && out < dst_size) {
                dst[out] = dst[out - distance];
                ++out;
            }
        } else {
            if (in >= src_size) return false;
            dst[out++] = src[in++];
        }
    }
    return true;
}

/* ZLE: a control byte c; c < 64 copies c + 1 literals, else c - 63 zeros. */
static bool vr_zfs_zle(const uint8_t *src, size_t src_size, uint8_t *dst, size_t dst_size)
{
    size_t in = 0, out = 0;
    while (in < src_size && out < dst_size) {
        size_t length = (size_t)src[in++] + 1U;
        if (length <= 64U) {
            if (length > src_size - in || length > dst_size - out) return false;
            xx_rt_memcpy(dst + out, src + in, length);
            in += length;
        } else {
            length -= 64U;
            if (length > dst_size - out) return false;
            xx_mem_zero(dst + out, length);
        }
        out += length;
    }
    return out == dst_size;
}

static bool vr_zfs_decompress(vr_zfs_io *io, unsigned method, const uint8_t *src, size_t src_size, uint8_t *dst, size_t dst_size)
{
    size_t written = 0;
    switch (method) {
    case 2: /* off */
        if (src_size < dst_size) return false;
        xx_rt_memcpy(dst, src, dst_size);
        return true;
    case 3:
        return vr_zfs_lzjb(src, src_size, dst, dst_size);
    case 4: /* empty */
        xx_mem_zero(dst, dst_size);
        return true;
    case 5: case 6: case 7: case 8: case 9: case 10: case 11: case 12: case 13:
        /* gzip-N is a zlib stream; the physical block is padded after it. */
        return xx_zlib_stream_decode_memory_checked(src, src_size, dst, dst_size, &written, NULL, XX_ZLIB_STREAM_TRAILER_REQUIRED) && written == dst_size;
    case 14:
        return vr_zfs_zle(src, src_size, dst, dst_size);
    case 15: { /* a big-endian length, then one raw LZ4 block */
        size_t length;
        if (src_size < 4U) return false;
        length = xx_data_get_u32(src, 4, 0, true);
        if (length > src_size - 4U) return false;
        return xx_lz4_decompress_block(src + 4U, length, dst, dst_size, &written) && written == dst_size;
    }
    case 16: { /* a big-endian length, a version/level word, then a zstd frame without its magic */
        static const uint8_t magic[4] = {0x28U, 0xb5U, 0x2fU, 0xfdU};
        size_t length;
        uint8_t *frame;
        bool ok;
        if (src_size < 8U) return false;
        length = xx_data_get_u32(src, 4, 0, true);
        if (!length || length > src_size - 8U) return false;
        frame = vr_zfs_buffer(io, length + 4U);
        if (!frame) return false;
        xx_rt_memcpy(frame, magic, 4U);
        xx_rt_memcpy(frame + 4U, src + 8U, length);
        ok = xx_zstd_decompress_memory_bounded(frame, length + 4U, dst, dst_size, &written) && written == dst_size;
        vr_zfs_release(io, frame, length + 4U);
        return ok;
    }
    default:
        return false;
    }
}

/* -------------------------------------------------------- block pointer -- */

/* blk_prop: lsize 0..15, psize 16..31 (512-byte units minus one), compression
 * 32..38, embedded 39, checksum 40..47, type 48..55, level 56..60, encrypted
 * 61, dedup 62, byte order 63. A DVA is {vdev:32 | grid | asize:24} and
 * {gang:1 | offset:63} in 512-byte units after the 4 MiB label area.
 * Reads the logical bytes of one block into dst (dst_size >= its logical
 * size, the rest is zeroed). A hole gives zeros and sets *hole. */
static bool vr_zfs_bp_read(vr_zfs_io *io, const uint8_t *bp, uint8_t *dst, size_t dst_size, bool *hole)
{
    uint64_t prop = vr_zfs_u64(io, bp + 48U);
    unsigned method = (unsigned)(prop >> 32u) & 0x7fU;
    unsigned checksum = (unsigned)(prop >> 40u) & 0xffU;
    uint64_t lsize, psize;
    *hole = false;
    if (!vr_poll(io->pd)) return false;
    if (prop & (UINT64_C(1) << 39u)) {
        /* Embedded data: the payload lives in the pointer itself, in every
         * word except blk_prop and the logical birth txg. */
        uint8_t payload[112];
        lsize = (prop & 0x1ffffffU) + 1U;
        psize = ((prop >> 25u) & 0x7fU) + 1U;
        if (checksum != 0U /* embedded type: data */ || psize > sizeof(payload) || lsize > dst_size) return false;
        xx_rt_memcpy(payload, bp, 48U);
        xx_rt_memcpy(payload + 48U, bp + 56U, 24U);
        xx_rt_memcpy(payload + 72U, bp + 88U, 40U);
        if (io->be) { /* the payload is packed into little-endian words */
            for (unsigned i = 0; i < sizeof(payload); i += 8U)
                for (unsigned j = 0; j < 4U; ++j) {
                    uint8_t t = payload[i + j];
                    payload[i + j] = payload[i + 7U - j];
                    payload[i + 7U - j] = t;
                }
        }
        if (!vr_zfs_decompress(io, method, payload, (size_t)psize, dst, (size_t)lsize)) return false;
        if (lsize < dst_size) xx_mem_zero(dst + lsize, dst_size - (size_t)lsize);
        return true;
    }
    if (!vr_zfs_u64(io, bp) && !vr_zfs_u64(io, bp + 8U)) {
        *hole = true;
        xx_mem_zero(dst, dst_size);
        return true;
    }
    lsize = ((prop & 0xffffU) + 1U) << 9u;
    psize = (((prop >> 16u) & 0xffffU) + 1U) << 9u;
    if ((prop & (UINT64_C(1) << 61u)) /* encrypted */ || lsize > dst_size || lsize > VR_ZFS_MAX_BLOCK || psize > VR_ZFS_MAX_BLOCK) return false;
    if (io->tmp_size < psize) {
        uint8_t *next;
        if (!vr_zfs_charge(io, psize - io->tmp_size)) return false;
        next = (uint8_t *)xx_mem_realloc(io->tmp, (size_t)psize);
        if (!next) {
            io->used -= psize - io->tmp_size;
            return false;
        }
        io->tmp = next;
        io->tmp_size = (size_t)psize;
    }
    for (unsigned copy = 0; copy < 3U; ++copy) {
        uint64_t word0 = vr_zfs_u64(io, bp + copy * 16U), word1 = vr_zfs_u64(io, bp + copy * 16U + 8U);
        uint64_t sector = word1 & ~(UINT64_C(1) << 63u), offset;
        uint64_t stored[4], sum[4];
        bool data_be = !(prop >> 63u);
        if (!word0 && !word1) continue;
        /* Gang blocks and other vdevs are not supported. */
        if ((word1 >> 63u) || (word0 >> 32u) || sector > (io->size >> 9u)) continue;
        offset = (sector << 9u) + VR_ZFS_DATA_START;
        /* A listing may not read more blocks than its entries account for. */
        if (io->read_limit && ++io->reads > io->read_limit) return false;
        if (offset > io->size || psize > io->size - offset || !pm_read(io->format, (int64_t)offset, io->tmp, (size_t)psize)) continue;
        for (unsigned i = 0; i < 4U; ++i) stored[i] = vr_zfs_u64(io, bp + 96U + i * 8U);
        /* fletcher2 (6), fletcher4 (7) and sha256 (8) are verified. Off (2),
         * sha512/256, skein, edonr and blake3 are accepted unverified. */
        if (checksum == 7U) vr_zfs_fletcher4(io->tmp, (size_t)psize, data_be, sum);
        else if (checksum == 6U) vr_zfs_fletcher2(io->tmp, (size_t)psize, data_be, sum);
        else if (checksum == 8U) {
            if (!vr_zfs_sha256(io->tmp, (size_t)psize, sum)) continue;
        } else if (checksum == 2U || (checksum >= 11U && checksum <= 14U)) xx_rt_memcpy(sum, stored, sizeof(sum));
        else continue; /* label, gang header and intent log checksums do not belong to a data block */
        if (sum[0] != stored[0] || sum[1] != stored[1] || sum[2] != stored[2] || sum[3] != stored[3]) continue;
        if (!vr_zfs_decompress(io, method, io->tmp, (size_t)psize, dst, (size_t)lsize)) continue;
        if (lsize < dst_size) xx_mem_zero(dst + lsize, dst_size - (size_t)lsize);
        return true;
    }
    return false;
}

/* ---------------------------------------------------------------- dnode -- */

static void vr_zfs_dn_close(vr_zfs_io *io, vr_zfs_dn *dn)
{
    for (unsigned i = 0; i < VR_ZFS_MAX_LEVELS; ++i) xx_mem_free(dn->indirect[i]);
    xx_mem_free(dn->data);
    io->used -= dn->charged;
    xx_mem_zero(dn, sizeof(*dn));
}

/* dnode_phys: type 0, indblkshift 1, nlevels 2, nblkptr 3, bonustype 4,
 * flags 7, datablkszsec 8 (u16), bonuslen 10 (u16), extra_slots 12,
 * maxblkid 16, block pointers at 64, then the bonus; a spill pointer takes
 * the last 128 bytes when flag 4 is set. raw_size is the whole dnode. */
static bool vr_zfs_dn_open(const vr_zfs_io *io, const uint8_t *raw, size_t raw_size, vr_zfs_dn *dn)
{
    size_t used;
    xx_mem_zero(dn, sizeof(*dn));
    if (raw_size < 512U) return false;
    dn->type = raw[0];
    dn->indirect_shift = raw[1];
    dn->levels = raw[2];
    dn->pointers = raw[3];
    dn->bonus_type = raw[4];
    dn->flags = raw[7];
    dn->block_size = (uint32_t)xx_data_get_u16(raw + 8U, 2, 0, io->be) << 9u;
    dn->bonus_size = xx_data_get_u16(raw + 10U, 2, 0, io->be);
    dn->max_block = vr_zfs_u64(io, raw + 16U);
    if (!dn->type || !dn->levels || dn->levels > VR_ZFS_MAX_LEVELS || !dn->pointers || dn->pointers > 3U || !dn->block_size ||
        dn->block_size > VR_ZFS_MAX_BLOCK || (dn->levels > 1U && (dn->indirect_shift < 10U || dn->indirect_shift > 17U)))
        return false;
    used = 64U + (size_t)dn->pointers * 128U + ((dn->flags & 4U) ? 128U : 0U);
    if (used > raw_size || dn->bonus_size > raw_size - used) return false;
    xx_rt_memcpy(dn->bp, raw + 64U, (size_t)dn->pointers * 128U);
    return true;
}

/* Loads data block `id` of the dnode into dst (block_size bytes). A block
 * that is not allocated reads as zeros: *hole is set and *span tells how many
 * blocks from `id` on are known to be the same hole (at least 1). */
static bool vr_zfs_dn_block(vr_zfs_io *io, vr_zfs_dn *dn, uint64_t id, uint8_t *dst, bool *hole, uint64_t *span)
{
    unsigned bits = dn->levels > 1U ? (unsigned)dn->indirect_shift - 7U : 0U;
    unsigned level = (unsigned)dn->levels - 1U;
    uint64_t top = vr_zfs_shr(id, level * bits);
    const uint8_t *bp;
    *span = 1U;
    if (id > dn->max_block || top >= dn->pointers) {
        *hole = true;
        *span = UINT64_MAX;
        xx_mem_zero(dst, dn->block_size);
        return true;
    }
    bp = dn->bp[top];
    while (level) {
        uint64_t here = vr_zfs_shr(id, level * bits);
        size_t size = (size_t)1U << dn->indirect_shift;
        if (!dn->indirect_state[level] || dn->indirect_id[level] != here) {
            bool empty;
            dn->indirect_state[level] = 0U;
            if (!dn->indirect[level]) {
                dn->indirect[level] = vr_zfs_buffer(io, size);
                if (dn->indirect[level]) dn->charged += size;
            }
            if (!dn->indirect[level] || !vr_zfs_bp_read(io, bp, dn->indirect[level], size, &empty)) return false;
            dn->indirect_id[level] = here;
            dn->indirect_state[level] = empty ? 2U : 1U;
        }
        if (dn->indirect_state[level] == 2U) {
            /* The whole subtree below this pointer is a hole. */
            uint64_t covered = level * bits >= 64U ? UINT64_MAX : UINT64_C(1) << (level * bits);
            *hole = true;
            *span = covered == UINT64_MAX ? UINT64_MAX : covered - (id & (covered - 1U));
            xx_mem_zero(dst, dn->block_size);
            return true;
        }
        --level;
        bp = dn->indirect[level + 1U] + (size_t)(vr_zfs_shr(id, level * bits) & ((UINT64_C(1) << bits) - 1U)) * 128U;
    }
    return vr_zfs_bp_read(io, bp, dst, dn->block_size, hole);
}

/* The dnode's one-block data cache. */
static const uint8_t *vr_zfs_dn_data(vr_zfs_io *io, vr_zfs_dn *dn, uint64_t id)
{
    if (dn->data_valid && dn->data_id == id) return dn->data;
    dn->data_valid = false;
    if (!dn->data) {
        dn->data = vr_zfs_buffer(io, dn->block_size);
        if (dn->data) dn->charged += dn->block_size;
    }
    if (!dn->data || !vr_zfs_dn_block(io, dn, id, dn->data, &dn->data_hole, &dn->data_span)) return NULL;
    dn->data_id = id;
    dn->data_valid = true;
    return dn->data;
}

static bool vr_zfs_dn_read(vr_zfs_io *io, vr_zfs_dn *dn, uint64_t at, uint8_t *out, size_t size)
{
    while (size) {
        uint64_t id = at / dn->block_size;
        size_t skip = (size_t)(at % dn->block_size), part = dn->block_size - skip;
        const uint8_t *block = vr_zfs_dn_data(io, dn, id);
        if (!block) return false;
        if (part > size) part = size;
        xx_rt_memcpy(out, block + skip, part);
        out += part;
        at += part;
        size -= part;
    }
    return true;
}

/* Reads object `object` of an object set: its dnode sits at object * 512 in
 * the data of the set's meta dnode; a large dnode takes extra 512-byte slots
 * in the same block. raw receives the whole dnode (VR_ZFS_RAW_SIZE). */
static bool vr_zfs_object(vr_zfs *fs, vr_zfs_dn *meta, uint64_t object, uint8_t *raw, size_t *raw_size, vr_zfs_dn *dn)
{
    size_t size;
    uint64_t per_block = meta->block_size / 512U;
    /* object * 512 plus the largest dnode must not wrap. */
    if (!object || !per_block || object > (UINT64_MAX >> 10u) || object / per_block > meta->max_block) return false;
    if (!vr_zfs_dn_read(&fs->io, meta, object * 512U, raw, 512U)) return false;
    size = ((size_t)raw[12] + 1U) * 512U;
    if (size > VR_ZFS_RAW_SIZE || object % per_block + size / 512U > per_block) return false;
    if (size > 512U && !vr_zfs_dn_read(&fs->io, meta, object * 512U + 512U, raw + 512U, size - 512U)) return false;
    *raw_size = size;
    return vr_zfs_dn_open(&fs->io, raw, size, dn);
}

static const uint8_t *vr_zfs_bonus(const vr_zfs_dn *dn, const uint8_t *raw)
{
    return raw + 64U + (size_t)dn->pointers * 128U;
}

/* An object set: the meta dnode at 0, the set type at 704 (2 = ZPL). */
static bool vr_zfs_objset(vr_zfs *fs, const uint8_t *bp, vr_zfs_dn *meta, uint64_t *type)
{
    uint8_t *block = vr_zfs_buffer(&fs->io, 4096U);
    bool hole = false, ok;
    if (!block) return false;
    ok = vr_zfs_bp_read(&fs->io, bp, block, 4096U, &hole) && !hole && vr_zfs_dn_open(&fs->io, block, 512U, meta);
    if (ok) *type = vr_zfs_u64(&fs->io, block + 704U);
    vr_zfs_release(&fs->io, block, 4096U);
    return ok;
}

/* ------------------------------------------------------------------ ZAP -- */

typedef bool (*vr_zfs_zap_entry)(vr_zfs *fs, const char *name, size_t name_size, uint64_t value, const uint8_t *raw, unsigned int_size, unsigned count);

/* Copies `size` bytes of a leaf array: a chain of 24-byte chunks of type 251
 * holding 21 bytes each and the number of the next chunk. */
static bool vr_zfs_zap_array(const vr_zfs_io *io, const uint8_t *chunks, size_t chunk_count, unsigned chunk, uint8_t *out, size_t size)
{
    size_t done = 0, hops = 0;
    while (done < size) {
        const uint8_t *c;
        size_t part = size - done < 21U ? size - done : 21U;
        if (chunk >= chunk_count || ++hops > chunk_count) return false;
        c = chunks + (size_t)chunk * 24U;
        if (c[0] != 251U) return false;
        xx_rt_memcpy(out + done, c + 1U, part);
        done += part;
        chunk = xx_data_get_u16(c + 22U, 2, 0, io->be);
    }
    return true;
}

/* Calls `entry` for every name of a ZAP object.
 * Micro ZAP (first word 0x8000000000000003): one block; after a 64-byte
 * header come 64-byte entries {value u64, cd u32, pad u16, name[50]}.
 * Fat ZAP (0x8000000000000001, magic 0x2F52AB2AB): block 0 is the header with
 * the pointer table {first block 16, block count 24}; every other block that
 * is not part of an external pointer table is a leaf (type 0x8000000000000000,
 * magic 0x2AB1EAF at 24): a 48-byte header, 2^(shift-5) 16-bit hash heads,
 * then 24-byte chunks. Entry chunk (type 252): value int size 1, name chunk 4,
 * name bytes 6, value chunk 8, value count 10; values are big-endian. The
 * leaves are read in block order: no hash is needed to list them. */
static bool vr_zfs_zap(vr_zfs *fs, vr_zfs_dn *dn, vr_zfs_zap_entry entry)
{
    vr_zfs_io *io = &fs->io;
    const uint8_t *block = vr_zfs_dn_data(io, dn, 0);
    uint64_t kind, table_first, table_count, blocks;
    size_t size = dn->block_size, hash_count, chunk_count;
    unsigned shift = 0;
    if (!block || size < 512U) return false;
    kind = vr_zfs_u64(io, block);
    if (kind == UINT64_C(0x8000000000000003)) {
        for (size_t at = 64U; at + 64U <= size; at += 64U) {
            const uint8_t *e = block + at;
            size_t length = 0;
            if (!e[14]) continue;
            while (length < 50U && e[14U + length]) ++length;
            if (length >= 50U) return false;
            xx_rt_memcpy(fs->name, e + 14U, length);
            fs->name[length] = 0;
            if (!entry(fs, fs->name, length, vr_zfs_u64(io, e), NULL, 8U, 1U)) return false;
            /* The callback read other objects, never this one: the block stays cached. */
        }
        return true;
    }
    if (kind != UINT64_C(0x8000000000000001) || vr_zfs_u64(io, block + 8U) != UINT64_C(0x2F52AB2AB) || !vr_power(size) || size < 1024U) return false;
    while ((size_t)1U << shift < size) ++shift;
    table_first = vr_zfs_u64(io, block + 16U);
    table_count = vr_zfs_u64(io, block + 24U);
    hash_count = (size_t)1U << (shift - 5U);
    chunk_count = (size - 2U * hash_count) / 24U - 2U;
    blocks = dn->max_block;
    if (blocks >= VR_ZFS_MAX_ZAP_BLOCKS) return false;
    for (uint64_t id = 1U; id <= blocks; ++id) {
        const uint8_t *chunks;
        if (!vr_poll(io->pd)) return false;
        if (table_count && id >= table_first && id - table_first < table_count) continue;
        /* All fat ZAP blocks of a pool together cannot outnumber what the
         * image holds; each one read allows the reads of its tree path. */
        if (++fs->zap_blocks > fs->zap_limit) return false;
        io->read_limit += VR_ZFS_MAX_LEVELS + 1U;
        block = vr_zfs_dn_data(io, dn, id);
        if (!block) return false;
        if (dn->data_hole) { /* skip the whole unallocated range */
            if (dn->data_span > blocks - id) break;
            id += dn->data_span - 1U;
            continue;
        }
        if (vr_zfs_u64(io, block) != UINT64_C(0x8000000000000000) || xx_data_get_u32(block + 24U, 4, 0, io->be) != UINT32_C(0x2AB1EAF)) continue;
        chunks = block + 48U + 2U * hash_count;
        for (size_t i = 0; i < chunk_count; ++i) {
            const uint8_t *c = chunks + i * 24U;
            unsigned int_size, name_chunk, name_size, value_chunk, count;
            uint64_t value = 0;
            size_t bytes;
            if (c[0] != 252U) continue;
            int_size = c[1];
            name_chunk = xx_data_get_u16(c + 4U, 2, 0, io->be);
            name_size = xx_data_get_u16(c + 6U, 2, 0, io->be);
            value_chunk = xx_data_get_u16(c + 8U, 2, 0, io->be);
            count = xx_data_get_u16(c + 10U, 2, 0, io->be);
            if (name_size < 2U || name_size > VR_ZFS_MAX_NAME || (int_size != 1U && int_size != 2U && int_size != 4U && int_size != 8U)) return false;
            bytes = (size_t)int_size * count;
            if (bytes > sizeof(fs->value)) bytes = sizeof(fs->value); /* longer values are not used here */
            if (!vr_zfs_zap_array(io, chunks, chunk_count, name_chunk, (uint8_t *)fs->name, name_size) || fs->name[name_size - 1U] ||
                xx_rt_strlen(fs->name) != name_size - 1U || !vr_zfs_zap_array(io, chunks, chunk_count, value_chunk, fs->value, bytes))
                return false;
            if (bytes >= int_size) value = int_size == 8U ? xx_data_get_u64(fs->value, 8, 0, true)
                                         : int_size == 4U ? xx_data_get_u32(fs->value, 4, 0, true)
                                         : int_size == 2U ? xx_data_get_u16(fs->value, 2, 0, true) : fs->value[0];
            if (!entry(fs, fs->name, name_size - 1U, value, fs->value, int_size, (unsigned)(bytes / int_size))) return false;
            /* The callback does not touch this dnode: `block` is still its cached data. */
        }
    }
    return true;
}

static bool vr_zfs_lookup_entry(vr_zfs *fs, const char *name, size_t name_size, uint64_t value, const uint8_t *raw, unsigned int_size, unsigned count)
{
    (void)raw;
    if (int_size == 8U && count == 1U && name_size == xx_rt_strlen(fs->lookup_name) && !xx_rt_memcmp(name, fs->lookup_name, name_size)) {
        fs->lookup_value = value;
        fs->lookup_found = true;
    }
    return true;
}

/* A single 64-bit value by name. */
static bool vr_zfs_lookup(vr_zfs *fs, vr_zfs_dn *meta, uint64_t zap_object, const char *name, uint64_t *value)
{
    vr_zfs_dn zap;
    size_t raw_size;
    bool ok;
    if (!vr_zfs_object(fs, meta, zap_object, fs->raw, &raw_size, &zap)) return false;
    fs->lookup_name = name;
    fs->lookup_found = false;
    ok = vr_zfs_zap(fs, &zap, vr_zfs_lookup_entry) && fs->lookup_found;
    vr_zfs_dn_close(&fs->io, &zap);
    *value = fs->lookup_value;
    return ok;
}

/* ---------------------------------------------------- system attributes -- */

/* The attribute numbering of the ZPL attribute table, used when a dataset
 * has no registry object. */
static void vr_zfs_sa_defaults(vr_zfs *fs)
{
    static const uint16_t lengths[22] = {16, 16, 16, 16, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 32, 88, 8, 0, 32, 0, 0, 8};
    xx_mem_zero(fs->sa_length, sizeof(fs->sa_length));
    xx_mem_zero(fs->sa_known, sizeof(fs->sa_known));
    for (unsigned i = 0; i < 22U; ++i) {
        fs->sa_length[i] = lengths[i];
        fs->sa_known[i] = true;
    }
    fs->sa_mode = 5U;
    fs->sa_size = 6U;
    fs->sa_link = 17U;
    fs->layout_count = 0;
}

/* Registry: name -> {attribute number 0..15, byte swap 16..23, length 24..39}. */
static bool vr_zfs_sa_registry(vr_zfs *fs, const char *name, size_t name_size, uint64_t value, const uint8_t *raw, unsigned int_size, unsigned count)
{
    unsigned id = (unsigned)(value & 0xffffU);
    (void)raw;
    (void)name_size;
    if (int_size != 8U || count != 1U || id >= 256U) return true;
    fs->sa_length[id] = (uint16_t)((value >> 24u) & 0xffffU);
    fs->sa_known[id] = true;
    if (!xx_rt_strcmp(name, "ZPL_MODE")) fs->sa_mode = id;
    else if (!xx_rt_strcmp(name, "ZPL_SIZE")) fs->sa_size = id;
    else if (!xx_rt_strcmp(name, "ZPL_SYMLINK")) fs->sa_link = id;
    return true;
}

/* Layouts: decimal layout number -> array of 16-bit attribute numbers. */
static bool vr_zfs_sa_layout(vr_zfs *fs, const char *name, size_t name_size, uint64_t value, const uint8_t *raw, unsigned int_size, unsigned count)
{
    vr_zfs_layout *layout;
    uint32_t number = 0;
    (void)value;
    if (int_size != 2U || !raw || !count || count > 61U || !name_size || name_size > 6U) return true;
    for (size_t i = 0; i < name_size; ++i) {
        if (name[i] < '0' || name[i] > '9') return true;
        number = number * 10U + (uint32_t)(name[i] - '0');
    }
    if (fs->layout_count == fs->layout_capacity) {
        size_t capacity = fs->layout_capacity ? fs->layout_capacity * 2U : 8U;
        void *next;
        if (capacity > 1024U) return false;
        next = xx_mem_realloc(fs->layouts, capacity * sizeof(*fs->layouts));
        if (!next) return false;
        fs->layouts = (vr_zfs_layout *)next;
        fs->layout_capacity = capacity;
    }
    layout = &fs->layouts[fs->layout_count++];
    layout->number = number;
    layout->count = (uint16_t)count;
    for (unsigned i = 0; i < count; ++i) layout->ids[i] = xx_data_get_u16(raw + i * 2U, 2, 0, true);
    return true;
}

/* Finds one attribute in an SA buffer (bonus or spill block): header
 * {magic 0x2F505A u32, layout info u16: layout number 0..9, header size / 8
 * in 10..15, then the 16-bit lengths of the variable attributes}; the
 * attributes follow the header in layout order, each rounded up to 8 bytes. */
static bool vr_zfs_sa_find(const vr_zfs *fs, const uint8_t *sa, size_t size, unsigned want, size_t *at, size_t *length)
{
    const vr_zfs_layout *layout = NULL;
    unsigned info, number, variable = 0;
    size_t header, offset;
    if (size < 8U || xx_data_get_u32(sa, 4, 0, fs->io.be) != UINT32_C(0x2F505A)) return false;
    info = xx_data_get_u16(sa + 4U, 2, 0, fs->io.be);
    number = info & 0x3ffU;
    header = (size_t)(info >> 10u) * 8U;
    if (header < 8U || header > size) return false;
    for (size_t i = 0; i < fs->layout_count; ++i)
        if (fs->layouts[i].number == number) {
            layout = &fs->layouts[i];
            break;
        }
    if (!layout) {
        /* No layout table: every standard layout starts with mode and size. */
        if (want != fs->sa_mode && want != fs->sa_size) return false;
        *at = header + (want == fs->sa_size ? 8U : 0U);
        *length = 8U;
        return *at + 8U <= size;
    }
    offset = header;
    for (unsigned i = 0; i < layout->count; ++i) {
        unsigned id = layout->ids[i];
        size_t bytes;
        if (id >= 256U || !fs->sa_known[id]) return false;
        bytes = fs->sa_length[id];
        if (!bytes) {
            if (8U + (size_t)variable * 2U > header) return false;
            bytes = xx_data_get_u16(sa + 6U + (size_t)variable * 2U, 2, 0, fs->io.be);
            ++variable;
        }
        if (offset > size || bytes > size - offset) return false;
        if (id == want) {
            *at = offset;
            *length = bytes;
            return true;
        }
        offset += (bytes + 7U) & ~(size_t)7U;
    }
    return false;
}

/* Mode and size of a file object and, for a symbolic link, its target
 * (owned by the caller). The dnode in `raw` is already open as `dn`.
 * Bonus type 17 is the old znode (mode at 72, size at 80, 264 bytes, a short
 * link target after it, a long one in the first data block); type 44 is SA. */
static bool vr_zfs_attributes(vr_zfs *fs, const uint8_t *raw, size_t raw_size, vr_zfs_dn *dn, uint64_t *mode, uint64_t *size, char **link)
{
    const uint8_t *bonus = vr_zfs_bonus(dn, raw);
    const uint8_t *target = NULL;
    size_t at, length, target_size = 0;
    *link = NULL;
    if (dn->bonus_type == 17U) {
        if (dn->bonus_size < 264U) return false;
        *mode = vr_zfs_u64(&fs->io, bonus + 72U);
        *size = vr_zfs_u64(&fs->io, bonus + 80U);
        if ((*mode & 0xf000U) != 0xa000U) return true;
        if (!*size || *size > VR_ZFS_MAX_PATH) return false;
        target_size = (size_t)*size;
        if (target_size <= dn->bonus_size - 264U) target = bonus + 264U;
        else {
            target = vr_zfs_dn_data(&fs->io, dn, 0);
            if (!target || target_size > dn->block_size) return false;
        }
    } else if (dn->bonus_type == 44U) {
        if (!vr_zfs_sa_find(fs, bonus, dn->bonus_size, fs->sa_mode, &at, &length) || length != 8U) return false;
        *mode = vr_zfs_u64(&fs->io, bonus + at);
        if (!vr_zfs_sa_find(fs, bonus, dn->bonus_size, fs->sa_size, &at, &length) || length != 8U) return false;
        *size = vr_zfs_u64(&fs->io, bonus + at);
        if ((*mode & 0xf000U) != 0xa000U) return true;
        if (vr_zfs_sa_find(fs, bonus, dn->bonus_size, fs->sa_link, &at, &length)) {
            target = bonus + at;
            target_size = length;
        } else if (dn->flags & 4U) {
            /* The target did not fit the bonus: it is in the spill block. */
            bool hole = false;
            if (!fs->spill) fs->spill = vr_zfs_buffer(&fs->io, 131072U);
            if (!fs->spill || !vr_zfs_bp_read(&fs->io, raw + raw_size - 128U, fs->spill, 131072U, &hole) || hole ||
                !vr_zfs_sa_find(fs, fs->spill, 131072U, fs->sa_link, &at, &length))
                return false;
            target = fs->spill + at;
            target_size = length;
        } else return false;
        if (!target_size || target_size > VR_ZFS_MAX_PATH) return false;
    } else return false;
    /* A target is a path: a NUL inside it is damage (the member's size, its
     * bytes and the memory charged for it all are the target's length). */
    if (xx_rt_memchr(target, 0, target_size)) return false;
    *link = (char *)xx_mem_alloc(target_size + 1U);
    if (!*link) return false;
    xx_rt_memcpy(*link, target, target_size);
    (*link)[target_size] = 0;
    return true;
}

/* -------------------------------------------------------------- members -- */

static bool vr_zfs_write(xx_io_device *output, const uint8_t *data, size_t size)
{
    size_t done = 0;
    while (output && done < size) {
        ssize_t amount = xx_io_write(output, data + done, size - done);
        if (amount <= 0 || (size_t)amount > size - done) return false;
        done += (size_t)amount;
    }
    return true;
}

/* Reads a regular file block by block. Without an output (TEST) the bytes
 * are still read, verified and decompressed; holes are skipped as a whole. */
static bool vr_zfs_file_read(Abstractformat *f, pm_member *member, xx_io_device *output, xx_pd_struct *pd)
{
    const vr_zfs_file *file = (const vr_zfs_file *)member->context;
    vr_zfs_io io;
    vr_zfs_dn dn;
    uint8_t raw[512];
    uint8_t *block = NULL;
    uint64_t left, id = 0;
    bool ok = false;
    const xx_var *limit;
    int64_t available = pm_available(f);
    if (!file || available < 0) return false;
    xx_mem_zero(&io, sizeof(io));
    io.format = f;
    io.pd = pd;
    io.size = (uint64_t)available;
    io.be = file->be;
    io.budget = UINT64_C(256) * 1024U * 1024U;
    limit = xx_format_resolve_extra_parameter(f, ((xx_volume *)f)->parse_options, XX_META_ID_OPT_MEMORY_LIMIT);
    if (limit && xx_var_get_u64(limit) < io.budget) io.budget = xx_var_get_u64(limit);
    xx_mem_zero(raw, sizeof(raw));
    xx_rt_memcpy(raw, file->dnode, VR_ZFS_DNODE_HEAD);
    raw[7] &= 0xfbU; /* the spill pointer is not part of the copy */
    xx_mem_zero(raw + 10U, 2U);
    if (!vr_zfs_dn_open(&io, raw, sizeof(raw), &dn)) return false;
    left = file->size;
    block = vr_zfs_buffer(&io, dn.block_size);
    if (!block) goto done;
    while (left) {
        bool hole = false;
        uint64_t span = 1U;
        size_t part = left < dn.block_size ? (size_t)left : dn.block_size;
        if (!vr_poll(pd) || !vr_zfs_dn_block(&io, &dn, id, block, &hole, &span)) goto done;
        if (hole && !output) {
            uint64_t bytes = span > left / dn.block_size ? left : span * dn.block_size;
            left -= bytes;
            id += span; /* not used again when the hole reaches the end */
            continue;
        }
        if (!vr_zfs_write(output, block, part)) goto done;
        left -= part;
        ++id;
    }
    ok = vr_poll(pd);
done:
    xx_mem_free(block);
    xx_mem_free(io.tmp);
    vr_zfs_dn_close(&io, &dn);
    return ok;
}

/* Adds the member named fs->path: a directory, a regular file (raw = its
 * dnode) or a symbolic link (link = its target, taken over). */
static bool vr_zfs_emit(vr_zfs *fs, const uint8_t *raw, uint64_t size, char *link)
{
    size_t name_bytes = xx_rt_strlen(fs->path) + 1U;
    uint64_t bytes = 2U * sizeof(pm_member) + name_bytes + (raw ? sizeof(vr_zfs_file) : 0U) + (link ? xx_rt_strlen(link) + 1U : 0U);
    pm_member *member;
    vr_zfs_file *file = NULL;
    char *name;
    if (bytes > fs->io.budget - fs->io.used || size > (uint64_t)INT64_MAX || (raw && size > fs->max_member)) goto fail;
    if (raw) {
        file = (vr_zfs_file *)xx_mem_alloc(sizeof(*file));
        if (!file) goto fail;
        file->size = size;
        file->be = fs->io.be;
        xx_rt_memcpy(file->dnode, raw, VR_ZFS_DNODE_HEAD);
    }
    name = xx_str_dup(fs->path);
    if (!name || !pm_add(fs->io.format, fs->stream, link ? "symlink" : raw ? "file" : "directory", 0, 0)) {
        xx_str_free(name);
        goto fail;
    }
    member = &fs->stream->items[fs->stream->count - 1U];
    member->display_name = name;
    member->offset = -1;
    member->packed_size = 0;
    if (link) {
        /* A link is listed as a member whose bytes are its target; the volume
         * reader also reports them as the record's link target. */
        member->memory = (uint8_t *)link;
        member->size = (int64_t)xx_rt_strlen(link);
        member->packed_size = member->size;
    } else if (raw) {
        /* dn_used at 24: the space the file takes, in bytes (flag 1) or in
         * 512-byte units. Shown as the packed size; not used for reading. */
        uint64_t used = vr_zfs_u64(&fs->io, raw + 24U);
        if (!(raw[7] & 1U)) used = used > (UINT64_MAX >> 9u) ? UINT64_MAX : used << 9u;
        member->packed_size = used > (uint64_t)INT64_MAX ? 0 : (int64_t)used;
        member->size = (int64_t)size;
        member->context = file;
        member->free_context = xx_mem_free;
        member->read_all = vr_zfs_file_read;
    } else member->directory = true;
    fs->io.used += bytes;
    return true;
fail:
    xx_mem_free(file);
    xx_mem_free(link);
    return false;
}

/* ---------------------------------------------------------- directories -- */

static bool vr_zfs_set_add(vr_zfs_io *io, vr_zfs_set *set, uint64_t key, bool *added)
{
    size_t at;
    *added = false;
    if (!key) return false;
    if (set->count * 2U >= set->capacity) {
        size_t capacity = set->capacity ? set->capacity * 2U : 256U;
        uint64_t *keys;
        if (!vr_zfs_charge(io, (uint64_t)(capacity - set->capacity) * sizeof(*keys))) return false;
        keys = (uint64_t *)xx_mem_calloc(capacity, sizeof(*keys));
        if (!keys) return false;
        for (size_t i = 0; i < set->capacity; ++i) {
            uint64_t old = set->keys[i];
            if (!old) continue;
            at = (size_t)((old * UINT64_C(0x9E3779B97F4A7C15)) >> 20u) & (capacity - 1U);
            while (keys[at]) at = (at + 1U) & (capacity - 1U);
            keys[at] = old;
        }
        xx_mem_free(set->keys);
        set->keys = keys;
        set->capacity = capacity;
    }
    at = (size_t)((key * UINT64_C(0x9E3779B97F4A7C15)) >> 20u) & (set->capacity - 1U);
    while (set->keys[at]) {
        if (set->keys[at] == key) return true;
        at = (at + 1U) & (set->capacity - 1U);
    }
    set->keys[at] = key;
    ++set->count;
    *added = true;
    return true;
}

static bool vr_zfs_push(vr_zfs_io *io, vr_zfs_dir **list, size_t *count, size_t *capacity, uint64_t object, const char *path)
{
    /* The entry and its path stay charged until the listing ends. */
    if (!vr_zfs_charge(io, 2U * sizeof(**list) + xx_rt_strlen(path) + 1U)) return false;
    if (*count == *capacity) {
        size_t next_capacity = *capacity ? *capacity * 2U : 16U;
        void *next = xx_mem_realloc(*list, next_capacity * sizeof(**list));
        if (!next) return false;
        *list = (vr_zfs_dir *)next;
        *capacity = next_capacity;
    }
    (*list)[*count].object = object;
    (*list)[*count].path = xx_str_dup(path);
    if (!(*list)[*count].path) return false;
    ++*count;
    return true;
}

/* Appends one name to the directory path in fs->path (fs->path_length bytes).
 * A name that is not a single path component is damage. '\' would be read as
 * a separator when the member is written on Windows: '_' is listed for it. */
static bool vr_zfs_child_path(vr_zfs *fs, const char *name, size_t name_size)
{
    size_t start = fs->path_length + (fs->path_length ? 1U : 0U);
    if (!name_size || (name_size == 1U && name[0] == '.') || (name_size == 2U && name[0] == '.' && name[1] == '.') ||
        name_size > VR_ZFS_MAX_PATH || start + name_size > VR_ZFS_MAX_PATH)
        return false;
    if (fs->path_length) fs->path[fs->path_length] = '/';
    for (size_t i = 0; i < name_size; ++i) {
        if (!name[i] || name[i] == '/') return false;
        fs->path[start + i] = name[i] == '\\' ? '_' : name[i];
    }
    fs->path[start + name_size] = 0;
    return true;
}

/* A directory entry: the object number in the low 48 bits, the type in the
 * top 4. The type is taken from the object itself (its mode). */
static bool vr_zfs_dir_entry(vr_zfs *fs, const char *name, size_t name_size, uint64_t value, const uint8_t *raw, unsigned int_size, unsigned count)
{
    uint64_t object = value & UINT64_C(0xffffffffffff), mode = 0, size = 0;
    vr_zfs_dn dn;
    size_t raw_size = 0;
    char *link = NULL;
    bool ok = false, added = false;
    (void)raw;
    if (int_size != 8U || count != 1U || !vr_poll(fs->io.pd) || !vr_zfs_child_path(fs, name, name_size)) return false;
    /* One entry: the tree path to its dnode, a spill block or the tree path
     * to a long link target, and later the first block of its directory. */
    fs->io.read_limit += 2U * VR_ZFS_MAX_LEVELS + 8U;
    if (!vr_zfs_object(fs, &fs->os, object, fs->raw, &raw_size, &dn)) return false;
    if (!vr_zfs_attributes(fs, fs->raw, raw_size, &dn, &mode, &size, &link)) goto done;
    switch (mode & 0xf000U) {
    case 0x4000U:
        /* A directory has one name: a second one is a cycle or damage. */
        if (dn.type != 20U || !vr_zfs_set_add(&fs->io, &fs->seen, object, &added) || !added) break;
        ok = vr_zfs_emit(fs, NULL, 0, NULL) && vr_zfs_push(&fs->io, &fs->dirs, &fs->dir_count, &fs->dir_capacity, object, fs->path);
        break;
    case 0x8000U:
        ok = dn.type == 19U && vr_zfs_emit(fs, fs->raw, size, NULL);
        break;
    case 0xa000U:
        ok = link && vr_zfs_emit(fs, NULL, 0, link);
        link = NULL;
        break;
    default: /* devices, fifos and sockets have no bytes to extract */
        ok = true;
        break;
    }
done:
    xx_mem_free(link);
    vr_zfs_dn_close(&fs->io, &dn);
    fs->path[fs->path_length] = 0;
    return ok;
}

/* A child DSL directory: name -> object of its dsl_dir. "$MOS", "$FREE",
 * "$ORIGIN" and "%..." temporary names are internal. */
static bool vr_zfs_child_entry(vr_zfs *fs, const char *name, size_t name_size, uint64_t value, const uint8_t *raw, unsigned int_size, unsigned count)
{
    bool ok;
    (void)raw;
    if (int_size != 8U || count != 1U) return false;
    if (name_size && (name[0] == '$' || name[0] == '%')) return true;
    if (fs->dataset_count >= VR_ZFS_MAX_DATASETS || !vr_zfs_child_path(fs, name, name_size)) return false;
    for (size_t i = 0; i < fs->dataset_count; ++i)
        if (fs->datasets[i].object == value) return false;
    ok = vr_zfs_push(&fs->io, &fs->datasets, &fs->dataset_count, &fs->dataset_capacity, value, fs->path);
    fs->path[fs->path_length] = 0;
    return ok;
}

static void vr_zfs_set_path(vr_zfs *fs, const char *path)
{
    fs->path_length = xx_rt_strlen(path);
    xx_rt_memcpy(fs->path, path, fs->path_length + 1U);
}

/* Lists one filesystem: the master node (object 1) names the root directory
 * ("ROOT") and the attribute registry ("SA_ATTRS" -> "REGISTRY", "LAYOUTS"). */
static bool vr_zfs_tree(vr_zfs *fs, const char *prefix)
{
    uint64_t root = 0, attributes = 0, registry = 0, layouts = 0;
    vr_zfs_dn dn;
    size_t raw_size;
    bool added, ok = false;
    vr_zfs_sa_defaults(fs);
    fs->dir_count = 0;
    fs->seen.count = 0;
    if (fs->seen.keys) xx_mem_zero(fs->seen.keys, fs->seen.capacity * sizeof(*fs->seen.keys));
    if (!vr_zfs_lookup(fs, &fs->os, 1U, "ROOT", &root)) return false;
    if (vr_zfs_lookup(fs, &fs->os, 1U, "SA_ATTRS", &attributes) && attributes) {
        if (vr_zfs_lookup(fs, &fs->os, attributes, "REGISTRY", &registry) && registry) {
            if (!vr_zfs_object(fs, &fs->os, registry, fs->raw, &raw_size, &dn)) return false;
            ok = vr_zfs_zap(fs, &dn, vr_zfs_sa_registry);
            vr_zfs_dn_close(&fs->io, &dn);
            if (!ok) return false;
        }
        if (vr_zfs_lookup(fs, &fs->os, attributes, "LAYOUTS", &layouts) && layouts) {
            if (!vr_zfs_object(fs, &fs->os, layouts, fs->raw, &raw_size, &dn)) return false;
            ok = vr_zfs_zap(fs, &dn, vr_zfs_sa_layout);
            vr_zfs_dn_close(&fs->io, &dn);
            if (!ok) return false;
        }
    }
    if (!vr_poll(fs->io.pd) || !vr_zfs_set_add(&fs->io, &fs->seen, root, &added) ||
        !vr_zfs_push(&fs->io, &fs->dirs, &fs->dir_count, &fs->dir_capacity, root, prefix))
        return false;
    ok = true;
    for (size_t i = 0; ok && i < fs->dir_count; ++i) {
        vr_zfs_set_path(fs, fs->dirs[i].path);
        xx_str_free(fs->dirs[i].path);
        fs->dirs[i].path = NULL;
        ok = vr_zfs_object(fs, &fs->os, fs->dirs[i].object, fs->raw, &raw_size, &dn);
        if (!ok) break;
        ok = dn.type == 20U && vr_zfs_zap(fs, &dn, vr_zfs_dir_entry);
        vr_zfs_dn_close(&fs->io, &dn);
    }
    for (size_t i = 0; i < fs->dir_count; ++i) xx_str_free(fs->dirs[i].path);
    fs->dir_count = 0;
    return ok;
}

/* One DSL directory (bonus: head dataset object at 8, child directory ZAP at
 * 32) and its head dataset (bonus: block pointer of the object set at 128). */
static bool vr_zfs_dataset(vr_zfs *fs, uint64_t object, const char *path)
{
    vr_zfs_dn dn;
    size_t raw_size;
    uint64_t head, children, type = 0;
    uint8_t bp[128];
    bool ok;
    fs->io.read_limit += 256U; /* a dataset: its DSL objects, object set, master node and attribute tables */
    if (!vr_zfs_object(fs, &fs->mos, object, fs->raw, &raw_size, &dn)) return false;
    ok = dn.bonus_size >= 40U;
    head = ok ? vr_zfs_u64(&fs->io, vr_zfs_bonus(&dn, fs->raw) + 8U) : 0U;
    children = ok ? vr_zfs_u64(&fs->io, vr_zfs_bonus(&dn, fs->raw) + 32U) : 0U;
    vr_zfs_dn_close(&fs->io, &dn);
    if (!ok) return false;
    if (head) {
        if (!vr_zfs_object(fs, &fs->mos, head, fs->raw, &raw_size, &dn)) return false;
        ok = dn.bonus_size >= 256U;
        if (ok) xx_rt_memcpy(bp, vr_zfs_bonus(&dn, fs->raw) + 128U, sizeof(bp));
        vr_zfs_dn_close(&fs->io, &dn);
        if (!ok || !vr_zfs_objset(fs, bp, &fs->os, &type)) return false;
        ok = true;
        if (type == 2U) { /* a ZPL filesystem; volumes (3) are not listed */
            if (*path) {
                /* The mount point of a child filesystem; its directory may
                 * already be listed from the parent. */
                bool listed = false;
                for (size_t i = 0; i < fs->stream->count && !listed; ++i)
                    listed = fs->stream->items[i].directory && fs->stream->items[i].display_name && !xx_rt_strcmp(fs->stream->items[i].display_name, path);
                vr_zfs_set_path(fs, path);
                if (!listed) ok = vr_zfs_emit(fs, NULL, 0, NULL);
            }
            ok = ok && vr_zfs_tree(fs, path);
            ++fs->datasets_read;
        }
        vr_zfs_dn_close(&fs->io, &fs->os);
        if (!ok) return false;
    }
    if (children) {
        if (!vr_zfs_object(fs, &fs->mos, children, fs->raw, &raw_size, &dn)) return false;
        vr_zfs_set_path(fs, path);
        ok = vr_zfs_zap(fs, &dn, vr_zfs_child_entry);
        vr_zfs_dn_close(&fs->io, &dn);
    }
    return ok;
}

/* ---------------------------------------------------------------- label -- */

/* The pool name from a label's configuration: an XDR name/value list at 16 KiB
 * {encoding, endian, 0, 0} {version, flags}, then pairs {encoded size,
 * decoded size, name length, name (padded to 4), type, count, value}; a
 * string (type 9) is {length, bytes}. Only the top level is read. */
static void vr_zfs_pool_name(vr_zfs *fs, uint64_t label, xx_volume *volume)
{
    uint8_t list[2048];
    size_t at = 12U;
    if (label > fs->io.size || fs->io.size - label < 16384U + sizeof(list) || !pm_read(fs->io.format, (int64_t)(label + 16384U), list, sizeof(list)) || list[0] != 1U) return;
    for (unsigned guard = 0; guard < 64U && at + 12U <= sizeof(list); ++guard) {
        uint32_t encoded = xx_data_get_u32(list + at, 4, 0, true);
        uint32_t name_size = xx_data_get_u32(list + at + 8U, 4, 0, true);
        size_t value;
        if (encoded < 20U || encoded > sizeof(list) - at || name_size > encoded - 20U) return;
        value = at + 12U + ((name_size + 3U) & ~(size_t)3U);
        if (value + 12U > at + encoded) return;
        if (name_size == 4U && !xx_rt_memcmp(list + at + 12U, "name", 4U) && xx_data_get_u32(list + value, 4, 0, true) == 9U) {
            uint32_t length = xx_data_get_u32(list + value + 8U, 4, 0, true);
            if (length <= at + encoded - value - 12U) vr_label(volume, list + value + 12U, length);
            return;
        }
        at += encoded;
    }
}

/* The best uberblock of one label. The ring is the second half of the label;
 * a slot is 1 KiB or the vdev's sector size if that is larger. An uberblock
 * is {magic 0x00bab10c, version, txg, guid sum, timestamp, root block pointer
 * at 40}; the slot ends with {magic 0x0210da7ab10c7a11, SHA-256} computed
 * with the checksum field holding the slot's offset on the device. */
static void vr_zfs_scan_label(vr_zfs *fs, uint64_t label, uint8_t *ring, uint8_t *best, uint64_t *best_txg, uint64_t *best_time, bool *found)
{
    if (label > fs->io.size || fs->io.size - label < VR_ZFS_LABEL_SIZE || !pm_read(fs->io.format, (int64_t)(label + 131072U), ring, 131072U)) return;
    for (size_t at = 0; at < 131072U; at += 1024U) {
        uint8_t *slot = ring + at;
        uint64_t magic = xx_data_get_u64(slot, 8, 0, false), txg, time;
        bool be = false, valid = false;
        if (magic != UINT64_C(0x00bab10c)) {
            if (xx_data_get_u64(slot, 8, 0, true) != UINT64_C(0x00bab10c)) continue;
            be = true;
        }
        if (!vr_poll(fs->io.pd)) return;
        txg = xx_data_get_u64(slot + 16U, 8, 0, be);
        time = xx_data_get_u64(slot + 32U, 8, 0, be);
        if (*found && (txg < *best_txg || (txg == *best_txg && time <= *best_time))) continue;
        for (size_t size = 1024U; size <= 8192U && !valid; size *= 2U) {
            uint8_t saved[32], digest[32], *tail;
            if ((at & (size - 1U)) || size > 131072U - at) break;
            tail = slot + size - 40U;
            if (xx_data_get_u64(tail, 8, 0, be) != UINT64_C(0x0210da7ab10c7a11)) continue;
            xx_rt_memcpy(saved, tail + 8U, 32U);
            xx_mem_zero(tail + 8U, 32U);
            for (unsigned i = 0; i < 8U; ++i) tail[8U + (be ? 7U - i : i)] = (uint8_t)((label + 131072U + at) >> (8U * i));
            valid = xx_sha256_memory(slot, size, digest);
            xx_rt_memcpy(tail + 8U, saved, 32U);
            for (unsigned i = 0; valid && i < 4U; ++i)
                valid = xx_data_get_u64(digest + i * 8U, 8, 0, true) == xx_data_get_u64(saved + i * 8U, 8, 0, be);
        }
        if (!valid) continue;
        xx_rt_memcpy(best, slot, 168U);
        *best_txg = txg;
        *best_time = time;
        *found = true;
        fs->io.be = be;
    }
}

static void vr_zfs_close(vr_zfs *fs)
{
    for (size_t i = 0; i < fs->dir_count; ++i) xx_str_free(fs->dirs[i].path);
    for (size_t i = 0; i < fs->dataset_count; ++i) xx_str_free(fs->datasets[i].path);
    xx_mem_free(fs->dirs);
    xx_mem_free(fs->datasets);
    xx_mem_free(fs->seen.keys);
    xx_mem_free(fs->layouts);
    vr_zfs_dn_close(&fs->io, &fs->mos);
    vr_zfs_dn_close(&fs->io, &fs->os);
    xx_mem_free(fs->raw);
    xx_mem_free(fs->spill);
    xx_mem_free(fs->io.tmp);
    xx_mem_free(fs);
}

/* The link target of a member this reader listed as a symbolic link, or NULL. */
static const char *vr_zfs_link_target(const pm_member *member)
{
    size_t length = xx_rt_strlen(member->name);
    return member->memory && !member->read_all && !member->read_range && length > 8U && !xx_rt_strcmp(member->name + length - 8U, "-symlink") ? (const char *)member->memory : NULL;
}

static bool vr_zfs_files(Abstractformat *f, pm_stream *s, xx_pd_struct *pd)
{
    xx_volume *volume = (xx_volume *)f;
    vr_zfs *fs;
    const xx_var *limit;
    uint8_t *ring = NULL;
    uint8_t uber[168];
    uint64_t labels[4], aligned, txg = 0, time = 0, version, type = 0, root = 0;
    int64_t available = pm_available(f);
    char extra[256];
    bool found = false, ok = false;
    if (available < 0) return false;
    fs = (vr_zfs *)xx_mem_calloc(1U, sizeof(*fs));
    if (!fs) return false;
    fs->io.format = f;
    fs->io.pd = pd;
    fs->io.size = (uint64_t)available;
    fs->stream = s;
    fs->io.budget = UINT64_C(256) * 1024U * 1024U;
    fs->max_member = INT64_MAX;
    limit = xx_format_resolve_extra_parameter(f, volume->parse_options, XX_META_ID_OPT_MEMORY_LIMIT);
    if (limit && xx_var_get_u64(limit) < fs->io.budget) fs->io.budget = xx_var_get_u64(limit);
    limit = xx_format_resolve_extra_parameter(f, volume->parse_options, XX_META_ID_OPT_MAX_MEMBER_SIZE);
    if (limit) fs->max_member = xx_var_get_u64(limit);
    /* Work limits: block reads are allowed as entries are listed (see
     * vr_zfs_dir_entry); fat ZAP blocks are limited by the image size, four
     * per 512-byte sector (a block that is read takes a sector at least). */
    fs->io.read_limit = 65536U;
    fs->zap_limit = 4096U + 4U * (fs->io.size / 512U);
    if (!vr_zfs_charge(&fs->io, sizeof(*fs))) goto unsupported;
    fs->raw = vr_zfs_buffer(&fs->io, VR_ZFS_RAW_SIZE);
    ring = vr_zfs_buffer(&fs->io, 131072U);
    if (!fs->raw || !ring) goto unsupported;

    /* Labels 0 and 1 open the device, 2 and 3 close it (aligned to 256 KiB). */
    aligned = fs->io.size & ~(VR_ZFS_LABEL_SIZE - 1U);
    labels[0] = 0;
    labels[1] = VR_ZFS_LABEL_SIZE;
    labels[2] = aligned >= 2U * VR_ZFS_LABEL_SIZE ? aligned - 2U * VR_ZFS_LABEL_SIZE : UINT64_MAX;
    labels[3] = aligned >= VR_ZFS_LABEL_SIZE ? aligned - VR_ZFS_LABEL_SIZE : UINT64_MAX;
    for (unsigned i = 0; i < 4U; ++i) vr_zfs_scan_label(fs, labels[i], ring, uber, &txg, &time, &found);
    vr_zfs_release(&fs->io, ring, 131072U);
    ring = NULL;
    if (!found || !vr_poll(pd)) goto unsupported;
    version = vr_zfs_u64(&fs->io, uber + 8U);
    if (!version || (version > 28U && version != 5000U)) goto unsupported;
    volume->version = (uint32_t)version;
    volume->big_endian = fs->io.be;
    volume->block_size = 512U;
    volume->blocks = fs->io.size / 512U;
    for (unsigned i = 0; i < 4U && !volume->label[0]; ++i) vr_zfs_pool_name(fs, labels[i], volume);

    /* The MOS: object 1 is the object directory; "root_dataset" names the
     * DSL directory of the pool's root filesystem. */
    if (!vr_zfs_objset(fs, uber + 40U, &fs->mos, &type) || !vr_zfs_lookup(fs, &fs->mos, 1U, "root_dataset", &root)) goto unsupported;
    if (!vr_zfs_push(&fs->io, &fs->datasets, &fs->dataset_count, &fs->dataset_capacity, root, "")) goto unsupported;
    for (size_t i = 0; i < fs->dataset_count; ++i) {
        char *path = fs->datasets[i].path;
        bool listed;
        fs->datasets[i].path = NULL;
        listed = vr_poll(pd) && vr_zfs_dataset(fs, fs->datasets[i].object, path);
        xx_str_free(path);
        if (!listed) goto unsupported;
    }
    volume->capability = "ZFS files, directories and symbolic links of a single-device pool";
    xx_rt_snprintf(extra, sizeof(extra),
                   "Transaction group: %llu\nFilesystems read: %u\nIntegrity scope: block checksums are verified when a file is read; the intent log is not replayed.\n",
                   (unsigned long long)txg, fs->datasets_read);
    ok = vr_info(f, s, extra);
unsupported:
    xx_mem_free(ring);
    vr_zfs_close(fs);
    if (!ok && pd && !pd->last_error && vr_poll(pd)) xx_pd_set_error(pd, 1, "Unsupported or damaged ZFS pool layout");
    return ok;
}
