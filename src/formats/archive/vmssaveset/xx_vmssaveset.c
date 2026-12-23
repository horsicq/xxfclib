/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * OpenVMS BACKUP save set.
 *
 * THERE IS NO CODEC.  A save set is block and record chaining, nothing
 * more, and it is a different container from the two OpenVMS readers this
 * library already has: vmspcsi is the DCX-compressed PCSI kit and vmsdb is
 * the BER-ish PCSI product database.  Neither shares a byte of layout with
 * this one.
 *
 * Block header (0x100 bytes, little endian) -- also the whole detection test
 *   +0x00  u16  size       == 0x0100
 *   +0x02  u16  opsys      in {0x400, 0x800, 0x1000}
 *   +0x04  u16  subsys     == 1           (BACKUP)
 *   +0x06  u16  applic     1, or 2 for a filler block that is skipped
 *   +0x10  u64  == 0       +0x18  u64  == 0
 *   +0x20  u32  == 0x00010101
 *   +0x28  i32  blocksize  > 0x100
 *   +0xec  u64  == 0       +0xf4  u64  == 0     +0xfc  u16  == 0
 *
 * Record header (0x10 bytes): u16 rsize, u16 rtype, u32 flags, u32 address,
 * u32 spare (validated as zero).  Records never span a block.
 *
 * rtype 3 opens a file and carries u16 0x0101 then (u16 len, u16 tag, len
 * bytes) attributes: tag 0x2a is the name, 0x33 a flag word whose 0x2000 bit
 * marks a directory, and 0x34 the 0x20-byte FAT whose word-swapped efblk and
 * ffbyte give the size as (efblk - 1) * 512 + ffbyte.  The body is the
 * payloads of the FOLLOWING rtype-4 records concatenated, with interleaved
 * rtype-0 records skipped and the last record truncated to fit.
 *
 * Block order.  BACKUP rewrites a block after a tape write error, and a save
 * set copied off such a tape keeps both copies: the block number (+0x08)
 * then steps back (1,2,1,2,3,2,3,4,...) and the later copy supersedes every
 * earlier block from that number on.  The walk follows a block map built
 * first: XOR redundancy blocks (applic 2) are left out, and a block whose
 * number is not above the last kept one drops the kept blocks it supersedes.
 * Without the map the files written across a rewrite come out short (their
 * rtype-4 records are split over discarded and kept copies) and the parse
 * fails.  A save set whose block numbers are zero is walked in file order.
 *
 * SIMH tape images (.tap: u32 length, record, padding to even length (some
 * writers omit it), u32 length; u32 0 = tape mark) of ANSI-labelled tapes
 * whose data files are all BACKUP save sets are read through the same block
 * map: one tape record is one block.  With two or more save sets on the tape
 * each member name gets the save-set name from its HDR1 label as a folder.
 * A tape with any other data file is left to the simh_tap reader.
 *
 * A save set cut short (the last member's body runs past the end of the
 * data) keeps its complete members; the cut member is omitted.
 *
 * Ported from XArchive Algos/xvmssavesetdecoder.cpp and
 * packages/xvmssavesetarchive.cpp; the reference reader implements the same format as
 * archive/581 (class ghb, VMT 0x0066e658).
 */
#include "../../xx_archive_reader_templates.h"
#include "../../xx_archive_names.h"
#include "../../xx_archive_name_policy.h"
#include "../../xx_format_io_helpers.h"
#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/formats/archive/vmssaveset/xx_vmssaveset.h"
#include "../../common/xx_format_options.h"

#include "xxfclib/algo/store/xx_store.h"
#include "xxfclib/io/xx_io.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/global/xx_global.h"
#include "xxfclib/strings/xx_string.h"

#include <limits.h>
#include <stdio.h>
#include <string.h>
#include "xxfclib/data/xx_data.h"

#ifdef VMSSAVESET
#define XX_VMSSAVESET_FILE_TYPE XX_FILE_TYPE_VMSSAVESET
#else
#define XX_VMSSAVESET_FILE_TYPE XX_FILE_TYPE_UNKNOWN
#endif

#define VMSSAVESET_MAX_MEMBERS 100000U

/* One enumerated member.  The aux slots carry whatever the format needs to
 * rebuild the member later without re-parsing the container. */
typedef struct vmssaveset_member_s {
    char *name;
    int64_t header_offset;
    int64_t header_size;
    int64_t data_offset;
    int64_t packed_size;
    uint64_t unpacked_size;
    uint64_t timestamp;
    uint64_t aux0;
    uint64_t aux1;
    uint64_t aux2;
    uint32_t method;
    uint32_t crc32;
    uint32_t attributes;
    uint32_t flags;
    bool has_crc;
    bool encrypted;
    bool folder;
    size_t next_block; /* block-map index after the block holding data_offset */
} vmssaveset_member;

typedef struct vmssaveset_stream_s {
    vmssaveset_member *items;
    size_t count;
    size_t index;
    int64_t archive_size;
    uint64_t aux0;
    uint64_t aux1;
    uint64_t aux2;
    /* Block map: physical offsets (relative to the base) of the blocks to
     * walk, in order, and the save-set segment of each. */
    int64_t *blocks;
    uint32_t *block_segment;
    size_t block_count;
    char (*segment_names)[24];
    size_t segment_count;
    bool truncated;
} vmssaveset_stream;

static bool vmssaveset_read_at(xx_io_device *device, int64_t offset, void *buffer, size_t size)
{
    return (buffer || size == 0U) && xx_format_read_exact_abs(device, offset, buffer, size, SIZE_MAX);
}

static bool vmssaveset_write_all(xx_io_device *device, const void *data, size_t size, xx_pd_struct *pd)
{
    size_t done = 0U;
    if (!data && size != 0U) return false;
    if (!device) return true; /* verify-only pass: nothing is materialized */
    while (done < size) {
        ssize_t amount;
        if (pd && xx_pd_is_stopped(pd)) return false;
        amount = xx_io_write(device, (const uint8_t *)data + done, size - done);
        if (amount <= 0 || (size_t)amount > size - done) return false;
        done += (size_t)amount;
    }
    return true;
}

/* Copy a run of source bytes straight through to the destination. */
static XXFC_MAYBE_UNUSED bool vmssaveset_copy_range(xx_io_device *source, int64_t offset, uint64_t size, xx_io_device *destination, xx_pd_struct *pd)
{
    size_t capacity = xx_get_file_buffer_size();
    uint8_t *buffer = NULL;
    bool buffer_result = false;
    uint64_t left = size;
    if (!source || offset < 0) {
        buffer_result = (false);
        goto buffer_done;
    }
    if (!destination) {
        buffer_result = (true);
        goto buffer_done;
    }
    if (xx_io_seek64(source, offset, SEEK_SET) != 0) {
        buffer_result = (false);
        goto buffer_done;
    }
    if (capacity > (SIZE_MAX >> 1U)) capacity = SIZE_MAX >> 1U;
    if (left) {
        if (capacity > left) capacity = (size_t)left;
        buffer = (uint8_t *)xx_mem_alloc(capacity);
        if (!buffer) {
            buffer_result = false;
            goto buffer_done;
        }
    }
    while (left != 0U) {
        size_t want = left < capacity ? (size_t)left : capacity;
        size_t done = 0U;
        if (pd && xx_pd_is_stopped(pd)) {
            buffer_result = (false);
            goto buffer_done;
        }
        while (done < want) {
            ssize_t amount = xx_io_read(source, buffer + done, want - done);
            if (amount <= 0 || (size_t)amount > want - done) {
                buffer_result = (false);
                goto buffer_done;
            }
            done += (size_t)amount;
        }
        if (!vmssaveset_write_all(destination, buffer, want, pd)) {
            buffer_result = (false);
            goto buffer_done;
        }
        left -= want;
    }
    {
        buffer_result = (true);
        goto buffer_done;
    }

buffer_done:
    xx_mem_free(buffer);
    return buffer_result;
}

/* Emit `size` zero bytes: the filler every sparse disk image needs. */
static XXFC_MAYBE_UNUSED bool vmssaveset_write_zeros(xx_io_device *destination, uint64_t size, xx_pd_struct *pd)
{
    size_t capacity = xx_get_file_buffer_size();
    uint8_t *buffer = NULL;
    bool buffer_result = false;
    uint64_t left = size;
    if (!destination) {
        buffer_result = (true);
        goto buffer_done;
    }
    if (capacity > (SIZE_MAX >> 1U)) capacity = SIZE_MAX >> 1U;
    if (left) {
        if (capacity > left) capacity = (size_t)left;
        buffer = (uint8_t *)xx_mem_alloc(capacity);
        if (!buffer) {
            buffer_result = false;
            goto buffer_done;
        }
    }
    if (!left) {
        buffer_result = true;
        goto buffer_done;
    }
    xx_mem_zero(buffer, capacity);
    while (left != 0U) {
        size_t want = left < capacity ? (size_t)left : capacity;
        if (!vmssaveset_write_all(destination, buffer, want, pd)) {
            buffer_result = (false);
            goto buffer_done;
        }
        left -= want;
    }
    {
        buffer_result = (true);
        goto buffer_done;
    }

buffer_done:
    xx_mem_free(buffer);
    return buffer_result;
}

/* Reader-owned names are built here, never taken from the container, so they
 * are safe by construction. */
static char *vmssaveset_make_name(const char *prefix, int64_t index, const char *suffix)
{
    return xx_archive_numbered_name(prefix, index, suffix);
}

/* Names that DO come from the container are normalized here: separators are
 * unified, traversal components are removed and anything a filesystem would
 * choke on becomes '_'. */
static char *vmssaveset_clean_name(const uint8_t *bytes, size_t size)
{
    return xx_archive_normalize_legacy_name(bytes, size, false);
}

static bool vmssaveset_safe_output_name(const char *name)
{
    return xx_archive_name_policy_ok(name, XX_NAME_LEGACY_COMPONENTS);
}

static void vmssaveset_stream_free(void *opaque)
{
    vmssaveset_stream *stream = (vmssaveset_stream *)opaque;
    size_t index;
    if (!stream) return;
    for (index = 0U; index < stream->count; ++index)
        if (stream->items[index].name) xx_mem_free(stream->items[index].name);
    if (stream->items) xx_mem_free(stream->items);
    if (stream->blocks) xx_mem_free(stream->blocks);
    if (stream->block_segment) xx_mem_free(stream->block_segment);
    if (stream->segment_names) xx_mem_free(stream->segment_names);
    xx_mem_free(stream);
}

static bool vmssaveset_add_member(vmssaveset_stream *stream, const vmssaveset_member *member)
{
    vmssaveset_member *grown;
    if (!stream || !member || stream->count >= VMSSAVESET_MAX_MEMBERS || stream->count > SIZE_MAX / sizeof(*grown) - 1U) return false;
    grown = (vmssaveset_member *)xx_mem_realloc(stream->items, (stream->count + 1U) * sizeof(*grown));
    if (!grown) return false;
    stream->items = grown;
    stream->items[stream->count++] = *member;
    return true;
}

#define VMSSAVESET_BLOCK_HEADER_SIZE 0x100
#define VMSSAVESET_RECORD_HEADER_SIZE 0x10
#define VMSSAVESET_MAX_RECORD 0x10000
#define VMSSAVESET_MAX_MEMBER ((uint64_t)512U * 1024U * 1024U)
#define VMSSAVESET_MAX_BODY_RECORDS 40000000
#define VMSSAVESET_MAX_NAME 512U
#define VMSSAVESET_FLAG_VARREC 0x01U
#define VMSSAVESET_FCH_NOBACKUP 0x00000002U
#define VMSSAVESET_FCH_DIRECTORY 0x00002000U

/* A save set is a flat sequence of fixed-size BLOCKS.  Every block opens with
 * a 0x100-byte block header and the rest of it holds a packed sequence of
 * 0x10-byte record headers, each followed by its payload.  Records never span
 * a block: the block header's blocksize bounds them.  Ported from XArchive's
 * Algos/xvmssavesetdecoder.cpp. */
typedef struct vmssaveset_cursor_s {
    xx_io_device *device;
    int64_t base;
    int64_t size;
    int64_t position;
} vmssaveset_cursor;

typedef struct vmssaveset_walker_s {
    vmssaveset_cursor *cursor;
    int64_t remaining;
    int32_t block_size;
    bool at_end;
    /* Optional block map (see the header comment); NULL walks file order. */
    const int64_t *blocks;
    const uint32_t *block_segment;
    size_t block_count;
    size_t next_block;
    uint32_t segment;
} vmssaveset_walker;

static bool vmssaveset_cursor_read(vmssaveset_cursor *cursor, size_t count, uint8_t *out)
{
    if (!cursor || cursor->position < 0 || (int64_t)count > cursor->size - cursor->position) return false;
    if (!vmssaveset_read_at(cursor->device, cursor->base + cursor->position, out, count)) return false;
    cursor->position += (int64_t)count;
    return true;
}

static bool vmssaveset_cursor_skip(vmssaveset_cursor *cursor, int64_t count)
{
    if (!cursor || count < 0 || cursor->position < 0 || count > cursor->size - cursor->position) return false;
    cursor->position += count;
    return true;
}

static bool vmssaveset_cursor_seek(vmssaveset_cursor *cursor, int64_t target)
{
    if (!cursor || target < 0 || target > cursor->size) return false;
    cursor->position = target;
    return true;
}

static bool vmssaveset_opsys_ok(uint16_t opsys)
{
    return opsys == 0x400U || opsys == 0x800U || opsys == 0x1000U;
}

static bool vmssaveset_block_header_ok(const uint8_t *header)
{
    return xx_data_get_u16(header, 2, 0, false) == 0x100U && vmssaveset_opsys_ok(xx_data_get_u16(header + 2U, 2, 0, false)) &&
           xx_data_get_u16(header + 4U, 2, 0, false) == 1U && xx_data_get_u16(header + 6U, 2, 0, false) == 1U &&
           (int32_t)xx_data_get_u32(header + 0x28U, 4, 0, false) > 0x100 && xx_data_get_u64(header + 0x10U, 8, 0, false) == 0U &&
           xx_data_get_u64(header + 0x18U, 8, 0, false) == 0U && xx_data_get_u32(header + 0x20U, 4, 0, false) == 0x10101U &&
           xx_data_get_u64(header + 0xecU, 8, 0, false) == 0U && xx_data_get_u64(header + 0xf4U, 8, 0, false) == 0U && xx_data_get_u16(header + 0xfcU, 2, 0, false) == 0U;
}

/* Records remain inside their declared physical block. A clean end is
 * distinct from a failed header/read, including after opaque filler blocks. */
static bool vmssaveset_next_record(vmssaveset_walker *walker, int32_t *record_size, int32_t *record_type)
{
    uint8_t header[VMSSAVESET_BLOCK_HEADER_SIZE];
    if (!walker || !walker->cursor || !record_size || !record_type) return false;
    walker->at_end = false;
    if (walker->remaining == 0) {
        for (;;) {
            uint16_t applic;
            int32_t block;
            if (walker->blocks) {
                if (walker->next_block >= walker->block_count) {
                    walker->at_end = true;
                    return false;
                }
                walker->segment = walker->block_segment ? walker->block_segment[walker->next_block] : 0U;
                if (!vmssaveset_cursor_seek(walker->cursor, walker->blocks[walker->next_block++])) return false;
            } else if (walker->cursor->position == walker->cursor->size) {
                walker->at_end = true;
                return false;
            }
            if (!vmssaveset_cursor_read(walker->cursor, VMSSAVESET_BLOCK_HEADER_SIZE, header)) return false;
            applic = xx_data_get_u16(header + 6U, 2, 0, false);
            block = (int32_t)xx_data_get_u32(header + 0x28U, 4, 0, false);
            if (walker->block_size == 0) walker->block_size = block;
            if (xx_data_get_u16(header, 2, 0, false) != 0x100U || !vmssaveset_opsys_ok(xx_data_get_u16(header + 2U, 2, 0, false)) ||
                xx_data_get_u16(header + 4U, 2, 0, false) != 1U)
                return false;
            if (applic != 1U && applic != 2U) return false;
            if (xx_data_get_u64(header + 0x10U, 8, 0, false) != 0U || xx_data_get_u64(header + 0x18U, 8, 0, false) != 0U ||
                xx_data_get_u64(header + 0xecU, 8, 0, false) != 0U || xx_data_get_u64(header + 0xf4U, 8, 0, false) != 0U ||
                xx_data_get_u16(header + 0xfcU, 2, 0, false) != 0U)
                return false;
            if (applic == 2U && block == 0) block = walker->block_size;
            if (block < 0x101) return false;
            walker->remaining = (int64_t)block - VMSSAVESET_BLOCK_HEADER_SIZE;
            if (applic != 2U) break;
            if (!vmssaveset_cursor_skip(walker->cursor, walker->remaining)) return false;
            walker->remaining = 0;
        }
    }
    {
        uint8_t record[VMSSAVESET_RECORD_HEADER_SIZE];
        if (walker->remaining < VMSSAVESET_RECORD_HEADER_SIZE) return false;
        if (!vmssaveset_cursor_read(walker->cursor, VMSSAVESET_RECORD_HEADER_SIZE, record)) return false;
        walker->remaining -= VMSSAVESET_RECORD_HEADER_SIZE;
        if (xx_data_get_u32(record + 0x0cU, 4, 0, false) != 0U) return false;
        *record_size = (int32_t)xx_data_get_u16(record, 2, 0, false);
        *record_type = (int32_t)xx_data_get_u16(record + 2U, 2, 0, false);
        if (*record_size > walker->remaining) return false;
        walker->remaining -= *record_size;
    }
    return true;
}

#define VMSSAVESET_MAX_BLOCKS 4000000U
#define VMSSAVESET_MAX_SEGMENTS 4096U

typedef struct vmssaveset_map_s {
    int64_t *at;
    uint32_t *number;
    uint32_t *segment;
    size_t count, capacity;
} vmssaveset_map;

static void vmssaveset_map_free(vmssaveset_map *map)
{
    if (map->at) xx_mem_free(map->at);
    if (map->number) xx_mem_free(map->number);
    if (map->segment) xx_mem_free(map->segment);
    xx_mem_zero(map, sizeof(*map));
}

/* Append one non-XOR block in file order. */
static bool vmssaveset_map_add(vmssaveset_map *map, int64_t at, uint32_t number, uint32_t segment)
{
    if (map->count == map->capacity) {
        size_t capacity = map->capacity ? map->capacity * 2U : 256U;
        int64_t *a;
        uint32_t *n, *g;
        if (capacity > VMSSAVESET_MAX_BLOCKS) return false;
        a = (int64_t *)xx_mem_realloc(map->at, capacity * sizeof(*a));
        if (!a) return false;
        map->at = a;
        n = (uint32_t *)xx_mem_realloc(map->number, capacity * sizeof(*n));
        if (!n) return false;
        map->number = n;
        g = (uint32_t *)xx_mem_realloc(map->segment, capacity * sizeof(*g));
        if (!g) return false;
        map->segment = g;
        map->capacity = capacity;
    }
    map->at[map->count] = at;
    map->number[map->count] = number;
    map->segment[map->count] = segment;
    ++map->count;
    return true;
}

/* Drop superseded blocks: within one segment, a block whose number is not
 * above the last kept one replaces every kept block numbered at or above it.
 * Blocks without numbers (all zero) keep file order. */
static void vmssaveset_map_dedupe(vmssaveset_map *map)
{
    size_t i, kept = 0, start = 0;
    for (i = 0; i < map->count; ++i)
        if (!map->number[i]) return;
    for (i = 0; i < map->count; ++i) {
        if (i && map->segment[i] != map->segment[i - 1U]) start = kept;
        while (kept > start && map->number[kept - 1U] >= map->number[i]) --kept;
        map->at[kept] = map->at[i];
        map->number[kept] = map->number[i];
        map->segment[kept] = map->segment[i];
        ++kept;
    }
    map->count = kept;
}

/* A disk save set: fixed-size blocks of the first header's block size. A
 * short last block is left out (the walk then reports a cut save set). */
static bool vmssaveset_map_disk(vmssaveset_cursor *cursor, int32_t block_size, vmssaveset_map *map, bool *cut)
{
    int64_t at;
    xx_mem_zero(map, sizeof(*map));
    *cut = false;
    if (block_size <= VMSSAVESET_BLOCK_HEADER_SIZE) return false;
    for (at = 0; at < cursor->size; at += block_size) {
        uint8_t h[12];
        if (block_size > cursor->size - at) {
            *cut = true;
            break;
        }
        if (!vmssaveset_read_at(cursor->device, cursor->base + at, h, sizeof(h))) return false;
        if (xx_data_get_u16(h + 6U, 2, 0, false) == 2U) continue;
        if (!vmssaveset_map_add(map, at, xx_data_get_u32(h + 8U, 4, 0, false), 0U)) return false;
    }
    vmssaveset_map_dedupe(map);
    return map->count != 0;
}

/* A SIMH tape image of an ANSI-labelled tape whose data files are all BACKUP
 * save sets.  Each segment (save set) is named from the HDR1 before it. */
static bool vmssaveset_map_tape(vmssaveset_cursor *cursor, vmssaveset_map *map, char (**names)[24], size_t *name_count)
{
    int64_t at = 0;
    unsigned marks = 0;
    bool in_data = false, data_is_label = false, any = false;
    char pending[24];
    size_t file_records = 0;
    xx_mem_zero(map, sizeof(*map));
    *names = NULL;
    *name_count = 0;
    pending[0] = 0;
    while (at <= cursor->size - 4) {
        uint8_t h[VMSSAVESET_BLOCK_HEADER_SIZE];
        uint32_t n, length, trailer;
        int64_t pad;
        if (!vmssaveset_read_at(cursor->device, cursor->base + at, h, 4)) return false;
        n = xx_data_get_u32(h, 4, 0, false);
        if (n == 0U) {
            /* A tape mark ends a file. */
            at += 4;
            ++marks;
            in_data = false;
            file_records = 0;
            continue;
        }
        if (n == UINT32_C(0xFFFFFFFF)) break;
        length = n & UINT32_C(0x00FFFFFF);
        if ((n & UINT32_C(0x80000000)) || !length || (int64_t)length > cursor->size - at - 8) {
            if (marks >= 2U) break; /* junk after the logical end of tape */
            return false;
        }
        pad = (int64_t)(length & 1U);
        if (pad && (int64_t)length + 9 > cursor->size - at) pad = 0;
        if (!vmssaveset_read_at(cursor->device, cursor->base + at + 4 + length + pad, h, 4)) return false;
        trailer = xx_data_get_u32(h, 4, 0, false);
        if (trailer != n && pad) {
            if (!vmssaveset_read_at(cursor->device, cursor->base + at + 4 + length, h, 4)) return false;
            trailer = xx_data_get_u32(h, 4, 0, false);
            pad = 0;
        }
        if (trailer != n) {
            if (marks >= 2U) break;
            return false;
        }
        marks = 0;
        {
            size_t take = length < sizeof(h) ? length : sizeof(h);
            if (!vmssaveset_read_at(cursor->device, cursor->base + at + 4, h, take)) return false;
            if (!in_data) {
                in_data = true;
                data_is_label = length == 80U && (!xx_mem_compare(h, "VOL", 3) || !xx_mem_compare(h, "HDR", 3) || !xx_mem_compare(h, "EOF", 3) ||
                                                  !xx_mem_compare(h, "EOV", 3) || !xx_mem_compare(h, "UHL", 3) || !xx_mem_compare(h, "UTL", 3));
                if (!data_is_label) {
                    char (*grown)[24];
                    /* A data file: it must open with a BACKUP block header. */
                    if (length < VMSSAVESET_BLOCK_HEADER_SIZE || !vmssaveset_block_header_ok(h) || *name_count >= VMSSAVESET_MAX_SEGMENTS) return false;
                    grown = (char (*)[24])xx_mem_realloc(*names, (*name_count + 1U) * sizeof(**names));
                    if (!grown) return false;
                    *names = grown;
                    memcpy((*names)[*name_count], pending, sizeof(pending));
                    if (!(*names)[*name_count][0]) xx_rt_snprintf((*names)[*name_count], sizeof(**names), "saveset_%u", (unsigned)*name_count + 1U);
                    ++*name_count;
                    pending[0] = 0;
                    any = true;
                }
            }
            if (data_is_label) {
                /* Only an 80-byte label record names the next save set; a
                 * mangled record inside a label group is tolerated. */
                if (length == 80U && !xx_mem_compare(h, "HDR1", 4)) {
                    size_t k, end = 0;
                    for (k = 0; k < 17U; ++k) {
                        uint8_t c = h[4 + k];
                        bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-' || c == '$';
                        pending[k] = ok ? (char)c : '_';
                        if (c != ' ') end = k + 1U;
                    }
                    pending[end] = 0;
                    if (end == 0) pending[0] = 0;
                }
            } else {
                uint16_t applic = xx_data_get_u16(h + 6U, 2, 0, false);
                /* Every block of a save set, one per record, sized as its
                 * header says (XOR blocks carry no records). */
                if (length < VMSSAVESET_BLOCK_HEADER_SIZE || xx_data_get_u16(h, 2, 0, false) != 0x100U) return false;
                if (applic != 2U) {
                    if (xx_data_get_u32(h + 0x28U, 4, 0, false) != length) return false;
                    if (!vmssaveset_map_add(map, at + 4, xx_data_get_u32(h + 8U, 4, 0, false), (uint32_t)(*name_count - 1U))) return false;
                }
            }
        }
        ++file_records;
        at += 8 + (int64_t)length + pad;
    }
    (void)file_records;
    vmssaveset_map_dedupe(map);
    return any && map->count != 0;
}

/* A SIMH tape image starts with an 80-byte VOL1 record. */
static bool vmssaveset_is_tape(vmssaveset_cursor *cursor)
{
    uint8_t h[88];
    return cursor->size >= 88 && vmssaveset_read_at(cursor->device, cursor->base, h, sizeof(h)) && xx_data_get_u32(h, 4, 0, false) == 80U &&
           !xx_mem_compare(h + 4, "VOL1", 4) && xx_data_get_u32(h + 84, 4, 0, false) == 80U;
}

/* The rtype-3 file-attributes record. Attribute lengths exclude the two magic
 * bytes; the remaining zero bytes align the complete record to a longword. */
static bool vmssaveset_attributes(vmssaveset_cursor *cursor, int32_t record_size, char *name, size_t name_size, uint64_t *file_size, bool *is_directory, bool *var_rec,
                                  uint32_t *characteristics, uint16_t file_id[3])
{
    uint8_t scratch[0x40];
    int64_t left = (int64_t)record_size - 2;
    bool seen_fid = false, seen_characteristics = false;
    if (!cursor || !name || !file_size || !is_directory || !var_rec || !characteristics || !file_id || left < 0) return false;
    name[0] = '\0';
    *file_size = 0U;
    *is_directory = false;
    *var_rec = false;
    *characteristics = 0U;
    file_id[0] = file_id[1] = file_id[2] = 0U;
    if (!vmssaveset_cursor_read(cursor, 2U, scratch)) return false;
    if (scratch[0] != 1U || scratch[1] != 1U) return false;
    while (left > 3) {
        int32_t length, tag;
        if (!vmssaveset_cursor_read(cursor, 4U, scratch)) return false;
        length = (int32_t)xx_data_get_u16(scratch, 2, 0, false);
        tag = (int32_t)xx_data_get_u16(scratch + 2U, 2, 0, false);
        if (left - 4 < length) return false;
        left = left - 4 - length;
        if (tag == 0x2a) {
            uint8_t raw[VMSSAVESET_MAX_NAME];
            size_t take;
            if (length == 0 || (size_t)length > sizeof(raw)) return false;
            if (!vmssaveset_cursor_read(cursor, (size_t)length, raw)) return false;
            take = (size_t)length < name_size - 1U ? (size_t)length : name_size - 1U;
            {
                size_t at;
                for (at = 0U; at < take; ++at) {
                    uint8_t ch = raw[at];
                    bool safe = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '.' || ch == '_' || ch == '-' || ch == ';' ||
                                ch == '[' || ch == ']' || ch == '$';
                    name[at] = safe ? (char)ch : '_';
                }
                name[take] = '\0';
            }
        } else if (tag == 0x2c) {
            if (length != 6 || seen_fid) return false;
            seen_fid = true;
            if (!vmssaveset_cursor_read(cursor, 6U, scratch)) return false;
            file_id[0] = xx_data_get_u16(scratch, 2, 0, false);
            file_id[1] = xx_data_get_u16(scratch + 2U, 2, 0, false);
            file_id[2] = xx_data_get_u16(scratch + 4U, 2, 0, false);
        } else if (tag == 0x33) {
            if (length != 4 || seen_characteristics) return false;
            seen_characteristics = true;
            if (!vmssaveset_cursor_read(cursor, 4U, scratch)) return false;
            *characteristics = xx_data_get_u32(scratch, 4, 0, false);
            *is_directory = (*characteristics & VMSSAVESET_FCH_DIRECTORY) != 0U;
        } else if (tag == 0x34) {
            uint64_t high, low, first_free, end_block;
            if (length != 0x20) return false;
            if (!vmssaveset_cursor_read(cursor, 0x20U, scratch)) return false;
            high = xx_data_get_u16(scratch + 8U, 2, 0, false);
            low = xx_data_get_u16(scratch + 10U, 2, 0, false);
            first_free = xx_data_get_u16(scratch + 12U, 2, 0, false);
            /* efblk is a VAX word-swapped longword. */
            end_block = high * 0x10000U + low;
            if (end_block == 0U) return false;
            *file_size = (end_block - 1U) * 512U + first_free;
            *var_rec = scratch[0] == 2U && scratch[1] == 2U;
        } else if (tag == 0x36 || tag == 0x37) {
            if (length != 8) return false;
            if (!vmssaveset_cursor_read(cursor, 8U, scratch)) return false;
        } else {
            if (!vmssaveset_cursor_skip(cursor, length)) return false;
        }
    }
    if (left != 0) {
        int64_t index;
        if (!vmssaveset_cursor_read(cursor, (size_t)left, scratch)) return false;
        for (index = 0; index < left; ++index)
            if (scratch[index] != 0U) return false;
    }
    return true;
}

static bool vmssaveset_name_is(const char *name, const char *expected)
{
    while (*name && *expected) {
        unsigned char c = (unsigned char)*name++;
        if (c >= 'a' && c <= 'z') c -= 'a' - 'A';
        if (c != (unsigned char)*expected++) return false;
    }
    return *name == '\0' && *expected == '\0';
}

/* Image BACKUP saves these Files-11 control files as headers, not disk
 * contents. The names AND reserved FID/sequence must agree: an ordinary
 * file named BADBLK.SYS does not acquire this exception.
 * VSI Guide to Extended File Specifications, image-save HEADCOPIED example:
 * https://docs.vmssoftware.com/vsi-openvms-guide-to-extended-file-specifications/
 * FIDs: VSI System Management Utilities Reference Manual, ANALYZE/DISK list.
 */
static bool vmssaveset_reserved_header(const char *name, const uint16_t file_id[3])
{
    if (file_id[0] != file_id[1] || file_id[2] == 0U) return false;
    switch (file_id[0]) {
        case 1U: return vmssaveset_name_is(name, "[000000]INDEXF.SYS;1");
        case 2U: return vmssaveset_name_is(name, "[000000]BITMAP.SYS;1");
        case 3U: return vmssaveset_name_is(name, "[000000]BADBLK.SYS;1");
        case 9U: return vmssaveset_name_is(name, "[000000]BADLOG.SYS;1");
        default: return false;
    }
}

/* A NOBACKUP flag can be overridden by /IGNORE=NOBACKUP. Inspect records
 * up to the next file header without advancing the real cursor, so data is
 * still consumed and checked normally, and a partial body never becomes a
 * header-only success. A failed physical read is never an absent body.
 */
static bool vmssaveset_body_present(const vmssaveset_walker *walker, bool *present)
{
    vmssaveset_cursor cursor = *walker->cursor;
    vmssaveset_walker look = *walker;
    int64_t records = 0;
    look.cursor = &cursor;
    *present = false;
    for (;;) {
        int32_t size, type;
        if (++records > VMSSAVESET_MAX_BODY_RECORDS) return false;
        if (!vmssaveset_next_record(&look, &size, &type)) return look.at_end;
        if (type == 4) {
            *present = true;
            return true;
        }
        if (type == 3) return true;
        if (type != 0 && type != 1 && type != 2 && type != 7 && type != 0x0b) return false;
        if (!vmssaveset_cursor_skip(&cursor, size)) return false;
    }
}

/* VMS variable-length records to CRLF text.  The body is {u16 length, that
 * many bytes, one pad byte when the length is odd} repeated, and a length word
 * can straddle two body records, so the conversion runs as a small state
 * machine fed record by record rather than over one assembled buffer.  With a
 * NULL destination it only COUNTS, which is how the reported member size is
 * known before anything is written. */
typedef struct vmssaveset_varrec_s {
    xx_io_device *destination;
    uint64_t produced;
    uint64_t offset; /* logical file bytes consumed */
    uint32_t remaining;
    uint8_t header[2];
    unsigned header_have;
    unsigned phase; /* 0 length word, 1 payload, 2 pad byte, 3 block filler */
    bool pad;
} vmssaveset_varrec;

static const uint8_t vmssaveset_crlf[2] = {0x0dU, 0x0aU};

static bool vmssaveset_varrec_push(vmssaveset_varrec *state, const uint8_t *data, size_t size, xx_pd_struct *pd)
{
    size_t at = 0U;
    if (!state) return false;
    while (at < size) {
        if (state->phase == 3U) {
            /* A length word of 0xFFFF ends the records of a 512-byte block
             * (records that do not span blocks); the rest is filler. */
            ++state->offset;
            ++at;
            if ((state->offset & 511U) == 0U) state->phase = 0U;
        } else if (state->phase == 0U) {
            ++state->offset;
            state->header[state->header_have++] = data[at++];
            if (state->header_have < 2U) continue;
            state->header_have = 0U;
            state->remaining = xx_data_get_u16(state->header, 2, 0, false);
            if (state->remaining == 0xFFFFU) {
                state->remaining = 0U;
                if ((state->offset & 511U) != 0U) state->phase = 3U;
                continue;
            }
            state->pad = (state->remaining & 1U) != 0U;
            state->phase = 1U;
            if (state->remaining != 0U) continue;
            if (!vmssaveset_write_all(state->destination, vmssaveset_crlf, 2U, pd)) return false;
            state->produced += 2U;
            state->phase = state->pad ? 2U : 0U;
        } else if (state->phase == 1U) {
            size_t take = size - at;
            if (take > state->remaining) take = state->remaining;
            if (!vmssaveset_write_all(state->destination, data + at, take, pd)) return false;
            state->produced += take;
            state->offset += take;
            at += take;
            state->remaining -= (uint32_t)take;
            if (state->remaining != 0U) continue;
            if (!vmssaveset_write_all(state->destination, vmssaveset_crlf, 2U, pd)) return false;
            state->produced += 2U;
            state->phase = state->pad ? 2U : 0U;
        } else {
            ++state->offset;
            ++at;
            state->phase = 0U;
        }
    }
    return true;
}

/* Gather the rtype-4 payloads that follow until `size` bytes exist;
 * interleaved rtype-0 records are skipped and the last record is truncated to
 * fit.  A NULL destination consumes the body without writing it. */
static bool vmssaveset_collect(vmssaveset_walker *walker, uint64_t size, xx_io_device *destination, vmssaveset_varrec *convert, xx_pd_struct *pd)
{
    uint8_t payload[VMSSAVESET_MAX_RECORD];
    uint64_t left = size;
    int64_t records = 0;
    if (!walker || size > VMSSAVESET_MAX_MEMBER) return false;
    if (convert) {
        xx_mem_zero(convert, sizeof(*convert));
        convert->destination = destination;
    }
    while (left >= 1U) {
        int32_t record_size = 0, record_type = 0;
        uint64_t take;
        if (pd && xx_pd_is_stopped(pd)) return false;
        if (++records > VMSSAVESET_MAX_BODY_RECORDS) return false;
        if (!vmssaveset_next_record(walker, &record_size, &record_type)) return false;
        if (record_type == 0) {
            if (!vmssaveset_cursor_skip(walker->cursor, record_size)) return false;
            continue;
        }
        if (record_type != 4 || record_size < 0 || record_size > VMSSAVESET_MAX_RECORD) return false;
        if (!vmssaveset_cursor_read(walker->cursor, (size_t)record_size, payload)) return false;
        take = left < (uint64_t)record_size ? left : (uint64_t)record_size;
        if (convert) {
            if (!vmssaveset_varrec_push(convert, payload, (size_t)take, pd)) return false;
        } else if (destination && !vmssaveset_write_all(destination, payload, (size_t)take, pd)) {
            return false;
        }
        left -= (uint64_t)record_size < left ? (uint64_t)record_size : left;
    }
    /* A variable-record stream that does not parse out exactly is malformed
     * (a trailing 0xFFFF block filler is a clean end). */
    if (convert && ((convert->phase != 0U && convert->phase != 3U) || convert->header_have != 0U)) return false;
    return true;
}

static bool vmssaveset_parse(Abstractformat *format, vmssaveset_stream **result)
{
    uint8_t header[VMSSAVESET_BLOCK_HEADER_SIZE];
    vmssaveset_stream *stream = NULL;
    vmssaveset_cursor cursor;
    vmssaveset_walker walker;
    int64_t total, size;
    bool complete = false;

    if (!format || !format->device || !result || format->base_address < 0) return false;
    total = xx_io_total_size(format->device);
    if (total < format->base_address) return false;
    size = total - format->base_address;
    if (size < VMSSAVESET_BLOCK_HEADER_SIZE || (uint64_t)size > VMSSAVESET_MAX_MEMBER ||
        !vmssaveset_read_at(format->device, format->base_address, header, sizeof(header)))
        return false;

    cursor.device = format->device;
    cursor.base = format->base_address;
    cursor.size = size;
    cursor.position = 0;
    xx_mem_zero(&walker, sizeof(walker));
    walker.cursor = &cursor;
    walker.remaining = 0;
    walker.block_size = 0;

    stream = (vmssaveset_stream *)xx_mem_calloc(1U, sizeof(*stream));
    if (!stream) return false;
    {
        vmssaveset_map map;
        bool ok, cut = false;
        /* Zeroed before any branch: when the input is neither a disk save
         * set nor a tape, no map builder runs and the fail path still frees
         * the map (an uninitialised map freed stack garbage). */
        xx_mem_zero(&map, sizeof(map));
        if (vmssaveset_block_header_ok(header)) {
            stream->aux0 = xx_data_get_u32(header + 0x28U, 4, 0, false);
            ok = vmssaveset_map_disk(&cursor, (int32_t)stream->aux0, &map, &cut);
        } else {
            ok = vmssaveset_is_tape(&cursor) && vmssaveset_map_tape(&cursor, &map, &stream->segment_names, &stream->segment_count);
        }
        if (!ok) {
            vmssaveset_map_free(&map);
            goto fail;
        }
        stream->blocks = map.at;
        stream->block_segment = map.segment;
        stream->block_count = map.count;
        stream->truncated = cut;
        xx_mem_free(map.number);
        walker.blocks = stream->blocks;
        walker.block_segment = stream->block_segment;
        walker.block_count = stream->block_count;
        walker.next_block = 0;
    }

    /* A useful prefix is not a complete save set. Unsupported metadata,
     * missing bodies or malformed trailing records must fail the parse. */
    for (;;) {
        int32_t record_size = 0, record_type = 0;
        int64_t header_offset, record_end;
        char name[VMSSAVESET_MAX_NAME];
        uint64_t file_size;
        uint32_t characteristics;
        uint16_t file_id[3];
        bool is_directory, var_rec;
        vmssaveset_member member;
        if (stream->count >= VMSSAVESET_MAX_MEMBERS) break;
        if (!vmssaveset_next_record(&walker, &record_size, &record_type)) {
            complete = walker.at_end;
            break;
        }
        header_offset = cursor.position - VMSSAVESET_RECORD_HEADER_SIZE;
        record_end = cursor.position + record_size;
        if (record_type != 3) {
            /* BACKUP volume (2) and FID (7) records describe the saved
             * volume, not a file body.  File attributes supply the names
             * and extents used here, so these known ancillary records may
             * be skipped only within their complete physical block. */
            if (record_type == 2 || record_type == 7) {
                if (walker.remaining < 0 || !vmssaveset_cursor_seek(&cursor, record_end)) break;
                continue;
            }
            if (record_type != 0 && record_type != 1 && record_type != 0x0b && record_type != 4) break;
            if (!vmssaveset_cursor_seek(&cursor, record_end)) break;
            continue;
        }
        if (!vmssaveset_attributes(&cursor, record_size, name, sizeof(name), &file_size, &is_directory, &var_rec, &characteristics, file_id)) break;
        if (!vmssaveset_cursor_seek(&cursor, record_end)) break;

        if (!is_directory && file_size != 0U && ((characteristics & VMSSAVESET_FCH_NOBACKUP) != 0U || vmssaveset_reserved_header(name, file_id))) {
            bool body_present;
            if (!vmssaveset_body_present(&walker, &body_present)) break;
            /* SET FILE/NOBACKUP stores attributes without contents. Reserved
             * image control files also have HEADCOPIED records. They are not
             * extractable byte streams: omit them rather than fabricate an
             * empty or zero-filled version of their declared logical size.
             * https://docs.vmssoftware.com/vsi-openvms-dcl-dictionary-n-z/
             */
            if (!body_present) continue;
        }

        xx_mem_zero(&member, sizeof(member));
        member.header_offset = format->base_address + header_offset;
        member.header_size = VMSSAVESET_RECORD_HEADER_SIZE + record_size;
        member.data_offset = format->base_address + cursor.position;
        member.unpacked_size = file_size;
        member.aux0 = (uint64_t)walker.remaining;
        member.aux1 = (uint64_t)(uint32_t)walker.block_size;
        member.aux2 = file_size;
        member.flags = var_rec ? VMSSAVESET_FLAG_VARREC : 0U;
        member.folder = is_directory;
        member.attributes = characteristics;
        member.next_block = walker.next_block;

        /* A directory's body still has to be consumed or the walk
         * desynchronises, but the reference emits no member for it.  For a
         * variable-record file the same pass also COUNTS the converted length,
         * which is what the member then reports. */
        if (var_rec && !is_directory) {
            vmssaveset_varrec convert;
            vmssaveset_walker saved_walker = walker;
            vmssaveset_cursor saved_cursor = cursor;
            if (vmssaveset_collect(&walker, file_size, NULL, &convert, NULL)) {
                member.unpacked_size = convert.produced;
            } else if (walker.at_end) {
                /* The data ends inside this body: a cut save set. */
                if (stream->count) complete = stream->truncated = true;
                break;
            } else {
                /* The FAT says variable records but the body is not (a file
                 * written with block I/O): keep its bytes as they are. */
                walker = saved_walker;
                cursor = saved_cursor;
                walker.cursor = &cursor;
                member.flags &= ~VMSSAVESET_FLAG_VARREC;
                member.unpacked_size = file_size;
                if (!vmssaveset_collect(&walker, file_size, NULL, NULL, NULL)) {
                    if (walker.at_end && stream->count) complete = stream->truncated = true;
                    break;
                }
            }
        } else if (!vmssaveset_collect(&walker, file_size, NULL, NULL, NULL)) {
            if (walker.at_end && stream->count) complete = stream->truncated = true;
            break;
        }
        member.packed_size = format->base_address + cursor.position - member.data_offset;
        if (is_directory) continue;
        if (name[0] == '\0') {
            member.name = vmssaveset_make_name("member_", (int64_t)stream->count, "");
        } else if (stream->segment_count > 1U && walker.segment < stream->segment_count) {
            /* Several save sets on one tape: the save-set name is a folder. */
            char joined[VMSSAVESET_MAX_NAME + 32U];
            xx_rt_snprintf(joined, sizeof(joined), "%s/%s", stream->segment_names[walker.segment], name);
            member.name = vmssaveset_clean_name((const uint8_t *)joined, xx_str_len(joined));
        } else {
            member.name = vmssaveset_clean_name((const uint8_t *)name, xx_str_len(name));
        }
        if (!member.name) break;
        if (!vmssaveset_add_member(stream, &member)) {
            xx_mem_free(member.name);
            break;
        }
    }
    if (!complete || stream->count == 0U) goto fail;
    stream->archive_size = size;
    *result = stream;
    return true;
fail:
    vmssaveset_stream_free(stream);
    return false;
}

static bool vmssaveset_write_member(Abstractformat *format, vmssaveset_stream *stream, const vmssaveset_member *member, xx_io_device *destination, xx_pd_struct *pd)
{
    vmssaveset_cursor cursor;
    vmssaveset_walker walker;
    int64_t total;
    if (!format || !format->device || !member) return false;
    total = xx_io_total_size(format->device);
    if (total < format->base_address) return false;
    cursor.device = format->device;
    cursor.base = format->base_address;
    cursor.size = total - format->base_address;
    cursor.position = member->data_offset - format->base_address;
    if (cursor.position < 0 || cursor.position > cursor.size) return false;
    xx_mem_zero(&walker, sizeof(walker));
    walker.cursor = &cursor;
    walker.remaining = (int64_t)member->aux0;
    walker.block_size = (int32_t)(uint32_t)member->aux1;
    if (stream && stream->blocks) {
        walker.blocks = stream->blocks;
        walker.block_segment = stream->block_segment;
        walker.block_count = stream->block_count;
        walker.next_block = member->next_block;
    }
    /* The body is the payloads of the following rtype-4 records concatenated,
     * with the variable-record-to-CRLF reformat applied when the FAT said the
     * file is one (flags bit 0). */
    if ((member->flags & VMSSAVESET_FLAG_VARREC) != 0U) {
        vmssaveset_varrec convert;
        return vmssaveset_collect(&walker, member->aux2, destination, &convert, pd) && convert.produced == member->unpacked_size;
    }
    return vmssaveset_collect(&walker, member->aux2, destination, NULL, pd);
}

static bool vmssaveset_set_record(xx_archive_record *record, const vmssaveset_member *member)
{
    xx_archive_record_cleanup(record);
    xx_archive_record_init(record);
    record->header_offset = member->header_offset;
    record->header_size = member->header_size;
    record->data_offset = member->data_offset;
    record->compressed_size = member->packed_size;
    return xx_archive_record_set_original_name(record, member->name) &&
           xx_archive_record_set_meta_u64(record, XX_META_ID_COMPRESSED_SIZE, (uint64_t)member->packed_size) &&
           xx_archive_record_set_meta_u64(record, XX_META_ID_UNCOMPRESSED_SIZE, member->unpacked_size) &&
           xx_archive_record_set_meta_u64(record, XX_META_ID_COMPRESSION_METHOD, member->method) &&
           xx_archive_record_set_meta_u64(record, XX_META_ID_CRC32, member->crc32) && xx_archive_record_set_meta_u64(record, XX_META_ID_ATTRIBUTES, member->attributes) &&
           xx_archive_record_set_meta_u64(record, XX_META_ID_TIMESTAMP, member->timestamp) && xx_archive_record_set_meta_u64(record, XX_META_ID_FLAGS, member->flags) &&
           xx_archive_record_set_meta_bool(record, XX_META_ID_IS_ENCRYPTED, member->encrypted) &&
           xx_archive_record_set_meta_bool(record, XX_META_ID_IS_FOLDER, member->folder);
}

void xx_vmssaveset_init(xx_vmssaveset *archive, xx_io_device *device, int64_t base_address)
XX_ARCHIVE_INIT_BODY(archive, device, base_address, XX_ENDIAN_LITTLE, XX_VMSSAVESET_FILE_TYPE,
    "application/x-vms-saveset", "bck", xx_vmssaveset, archive->archive_end = -1;)

xx_vmssaveset *xx_vmssaveset_create(xx_io_device *device, int64_t base_address)
XX_ARCHIVE_CREATE_BODY(xx_vmssaveset, archive, xx_vmssaveset_init, device, base_address)

void xx_vmssaveset_destroy(xx_vmssaveset *archive)
{
    if (archive) xx_format_cleanup_extra_parameters(&archive->format);
}

void xx_vmssaveset_free(xx_vmssaveset *archive)
XX_ARCHIVE_FREE_BODY(archive, xx_vmssaveset_destroy)

bool xx_vmssaveset_check_is_valid(Abstractformat *format, xx_pd_struct *pd)
{
    vmssaveset_stream *stream;
    (void)pd;
    if (!vmssaveset_parse(format, &stream)) return false;
    vmssaveset_stream_free(stream);
    return true;
}

bool xx_vmssaveset_handle_base_info(Abstractformat *format, xx_pd_struct *pd)
{
    vmssaveset_stream *stream;
    xx_vmssaveset *archive;
    (void)pd;
    if (!format || !vmssaveset_parse(format, &stream)) {
        if (format) {
            format->format_size = -1;
            format->number_of_archive_records = 0U;
            format->is_valid = false;
            format->base_info_handled = false;
        }
        return false;
    }
    archive = (xx_vmssaveset *)format;
    archive->number_of_records = stream->count;
    archive->archive_end = format->base_address + stream->archive_size;
    format->number_of_archive_records = stream->count;
    format->format_size = stream->archive_size;
    format->file_type = XX_VMSSAVESET_FILE_TYPE;
    format->format_type = XX_TYPE_ARCHIVE;
    format->is_archive = true;
    format->overlay_offset = -1;
    format->overlay_size = 0;
    format->is_valid = true;
    format->base_info_handled = true;
    vmssaveset_stream_free(stream);
    return true;
}

int64_t xx_vmssaveset_get_format_size(Abstractformat *format, xx_pd_struct *pd)
{
    return format && (format->base_info_handled || xx_vmssaveset_handle_base_info(format, pd)) ? format->format_size : -1;
}

uint64_t xx_vmssaveset_get_number_of_archive_records(Abstractformat *format, xx_pd_struct *pd)
{
    return format && (format->base_info_handled || xx_vmssaveset_handle_base_info(format, pd)) ? ((xx_vmssaveset *)format)->number_of_records : 0U;
}

xx_archive_record_state *xx_vmssaveset_create_archive_records_reading(Abstractformat *format, const xx_list_s *options, xx_pd_struct *pd)
{
    vmssaveset_stream *stream;
    xx_archive_record_state *state;
    (void)pd;
    if (!vmssaveset_parse(format, &stream)) return NULL;
    state = (xx_archive_record_state *)xx_mem_alloc(sizeof(*state));
    if (!state) {
        vmssaveset_stream_free(stream);
        return NULL;
    }
    xx_archive_record_state_init(state, format);
    state->internal_state = stream;
    state->free_internal = vmssaveset_stream_free;
    state->total_records = stream->count;
    if (!xx_format_append_options(&state->options, options) || !vmssaveset_set_record(&state->current_record, &stream->items[0])) {
        xx_archive_record_state_free(state);
        return NULL;
    }
    state->has_record = true;
    return state;
}

const xx_archive_record *xx_vmssaveset_get_current_archive_record(Abstractformat *format, xx_archive_record_state *state)
{
    return format && state && state->format == format && state->has_record ? &state->current_record : NULL;
}

bool xx_vmssaveset_archive_record_move_to_next(Abstractformat *format, xx_archive_record_state *state, xx_pd_struct *pd)
{
    vmssaveset_stream *stream;
    (void)pd;
    if (!format || !state || state->format != format || !(stream = (vmssaveset_stream *)state->internal_state) || ++stream->index >= stream->count) {
        if (state) state->has_record = false;
        return false;
    }
    ++state->current_index;
    state->has_record = vmssaveset_set_record(&state->current_record, &stream->items[stream->index]);
    return state->has_record;
}

bool xx_vmssaveset_unpack_current_archive_record(Abstractformat *format, xx_archive_record_state *state, xx_pd_struct *pd)
{
    vmssaveset_stream *stream;
    vmssaveset_member *member;
    const xx_var *path_option;
    const char *base = NULL;
    char *owned_base = NULL;
    char *path = NULL;
    xx_io_device *destination = NULL;
    bool result = false;
    bool created = false;
    if (!format || !state || state->format != format || !state->has_record || !(stream = (vmssaveset_stream *)state->internal_state) || stream->index >= stream->count ||
        (pd && xx_pd_is_stopped(pd)))
        return false;
    member = &stream->items[stream->index];
    if (!vmssaveset_safe_output_name(member->name)) return false;
    path_option = xx_format_find_option(&state->options, XX_META_ID_OPT_UNPACK_PATH);
    if (!path_option) return vmssaveset_write_member(format, stream, member, NULL, pd);
    if (path_option->type == XX_VAR_TYPE_STRING || path_option->type == XX_VAR_TYPE_STRING_VIEW) base = xx_var_get_str(path_option);
    else if (path_option->type == XX_VAR_TYPE_WSTRING || path_option->type == XX_VAR_TYPE_WSTRING_VIEW) {
        owned_base = xx_str_unicode_to_utf8(xx_var_get_wstr(path_option));
        base = owned_base;
    }
    if (!base) goto done;
    path = (base[0] && base[xx_str_len(base) - 1U] != '/' && base[xx_str_len(base) - 1U] != '\\') ? xx_str_concat3(base, "/", member->name)
                                                                                                  : xx_str_concat(base, member->name);
    if (!path) goto done;
    if (member->folder) {
        result = xx_store_create_dirs_a(path, true);
        goto done;
    }
    if (!xx_store_create_dirs_a(path, false)) goto done;
    destination = xx_io_file_open(path, "wb");
    created = destination != NULL;
    if (!destination) goto done;
    result = vmssaveset_write_member(format, stream, member, destination, pd);
    if (xx_io_close(destination) != 0) result = false;
    destination = NULL;
done:
    if (!result && path && !member->folder && created) xx_rt_remove(path);
    if (path) xx_str_free(path);
    if (owned_base) xx_str_free(owned_base);
    return result;
}

void xx_vmssaveset_free_archive_records_reading(Abstractformat *format, xx_archive_record_state *state)
{
    (void)format;
    xx_archive_record_state_free(state);
}
