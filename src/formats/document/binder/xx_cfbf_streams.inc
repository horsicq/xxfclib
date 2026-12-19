/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * Stream access to a parsed compound file (xx_cfbf_streams.h), compiled as
 * part of xx_binder.c: the handle is the parser's own binder_stream, so the
 * FAT, the mini FAT and every chain were validated before a caller sees it.
 */
#include "xxfclib/formats/document/cfbf/xx_cfbf_streams.h"

/* Runs of one chain: a completely fragmented stream needs one per sector. */
#define CFBF_VIEW_MAX_RUNS 1048576U

xx_cfbf_streams *xx_cfbf_streams_open(xx_io_device *device, int64_t base_address, xx_pd_struct *pd)
{
    xx_cfbf reader;
    binder_stream *stream = NULL;
    if (!device || base_address < 0) return NULL;
    xx_cfbf_init(&reader, device, base_address);
    if (!binder_parse(&reader.format, &stream, pd)) stream = NULL;
    xx_cfbf_destroy(&reader);
    return (xx_cfbf_streams *)stream;
}

void xx_cfbf_streams_close(xx_cfbf_streams *streams)
{
    binder_stream_free(streams);
}

int64_t xx_cfbf_streams_archive_size(const xx_cfbf_streams *streams)
{
    return streams ? ((const binder_stream *)streams)->archive_size : -1;
}

const uint8_t *xx_cfbf_streams_root_clsid(const xx_cfbf_streams *streams)
{
    const binder_stream *stream = (const binder_stream *)streams;
    return stream && stream->directory && stream->entry_count ? stream->directory + 0x50U : NULL;
}

size_t xx_cfbf_streams_count(const xx_cfbf_streams *streams)
{
    return streams ? ((const binder_stream *)streams)->count : 0U;
}

const char *xx_cfbf_streams_path(const xx_cfbf_streams *streams, size_t index)
{
    const binder_stream *stream = (const binder_stream *)streams;
    return stream && index < stream->count ? stream->items[index].name : NULL;
}

uint64_t xx_cfbf_streams_size(const xx_cfbf_streams *streams, size_t index)
{
    const binder_stream *stream = (const binder_stream *)streams;
    return stream && index < stream->count ? stream->items[index].size : 0U;
}

size_t xx_cfbf_streams_raw_name(const xx_cfbf_streams *streams, size_t index, uint16_t name[32], bool *root_level)
{
    const binder_stream *stream = (const binder_stream *)streams;
    const binder_member *member;
    const uint8_t *entry;
    size_t bytes, units, i;
    if (!stream || !name || index >= stream->count) return 0U;
    member = &stream->items[index];
    if (member->virtual_document || !stream->directory || (size_t)member->directory_index >= stream->entry_count) return 0U;
    entry = stream->directory + (size_t)member->directory_index * BINDER_DIR_ENTRY_SIZE;
    bytes = xx_data_get_u16(entry + 0x40U, 2, 0, false);
    /* binder_valid_name accepted the entry: 2..64 bytes, even, terminated. */
    if (bytes < 2U || bytes > BINDER_DIR_NAME_SIZE || (bytes & 1U)) return 0U;
    units = bytes / 2U - 1U;
    for (i = 0U; i < units; ++i) name[i] = xx_data_get_u16(entry + i * 2U, 2, 0, false);
    name[units] = 0U;
    if (root_level) {
        /* A path separator only joins storages: the name policy spells a
         * stored '/' as '_'. */
        const char *p = member->name;
        *root_level = true;
        for (; p && *p; ++p)
            if (*p == '/') *root_level = false;
    }
    return units;
}

bool xx_cfbf_streams_read(xx_cfbf_streams *streams, size_t index, uint64_t limit, uint8_t **data, size_t *size, xx_pd_struct *pd)
{
    binder_stream *stream = (binder_stream *)streams;
    int64_t cursor;
    bool result;
    if (data) *data = NULL;
    if (size) *size = 0U;
    if (!stream || !data || !size || index >= stream->count || stream->items[index].size > limit || (pd && xx_pd_is_stopped(pd))) return false;
    cursor = xx_io_tell(stream->device);
    if (cursor < 0) return false;
    stream->progress = pd;
    result = binder_extract(stream, &stream->items[index], data, size);
    stream->progress = NULL;
    if (xx_io_seek64(stream->device, cursor, SEEK_SET) != 0 || (pd && xx_pd_is_stopped(pd))) {
        if (result && *data) xx_mem_free(*data);
        *data = NULL;
        *size = 0U;
        return false;
    }
    return result;
}

/* Appends [offset, offset + bytes) of `device` to the run list, joining it
 * to the previous run when it continues that run. */
static bool cfbf_view_add(xx_io_volume **runs, size_t *count, size_t *capacity, size_t limit, xx_io_device *device, int64_t offset, int64_t bytes)
{
    if (*count && (*runs)[*count - 1U].offset + (*runs)[*count - 1U].size == offset) {
        (*runs)[*count - 1U].size += bytes;
        return true;
    }
    if (*count >= limit) return false;
    if (*count == *capacity) {
        size_t next = *capacity ? *capacity * 2U : 16U;
        xx_io_volume *grown = (xx_io_volume *)xx_mem_realloc(*runs, next * sizeof(**runs));
        if (!grown) return false;
        *runs = grown;
        *capacity = next;
    }
    (*runs)[*count].device = device;
    (*runs)[*count].offset = offset;
    (*runs)[*count].size = bytes;
    ++*count;
    return true;
}

xx_io_device *xx_cfbf_streams_open_view(xx_cfbf_streams *streams, size_t index, size_t *run_budget, xx_pd_struct *pd)
{
    binder_stream *stream = (binder_stream *)streams;
    const binder_member *member;
    xx_io_volume *runs = NULL;
    xx_io_device *memory = NULL, *view = NULL;
    size_t count = 0U, capacity = 0U, steps = 0U, limit = CFBF_VIEW_MAX_RUNS;
    uint64_t left;
    uint32_t sector;
    if (!stream || index >= stream->count || (pd && xx_pd_is_stopped(pd))) return NULL;
    if (run_budget && *run_budget < limit) limit = *run_budget;
    member = &stream->items[index];
    if (member->virtual_document || member->size > (uint64_t)INT64_MAX) return NULL;
    left = member->size;
    sector = member->start_sector;
    if (!left) {
        /* An empty range: the view needs one descriptor. */
        if (!cfbf_view_add(&runs, &count, &capacity, limit, stream->device, 0, 0)) goto done;
    } else if (member->mini) {
        /* Ranges of the mini stream, which the parser holds in memory. */
        memory = xx_io_mem_open_ro(stream->mini_stream, stream->mini_stream_size);
        if (!memory) goto done;
        while (left) {
            uint64_t part = left < stream->mini_sector_size ? left : stream->mini_sector_size;
            uint64_t offset;
            if ((pd && xx_pd_is_stopped(pd)) || sector > BINDER_MAXREGSECT || (size_t)sector >= stream->minifat_count || steps++ >= stream->minifat_count) goto done;
            offset = (uint64_t)sector * stream->mini_sector_size;
            if (offset > stream->mini_stream_size || part > (uint64_t)stream->mini_stream_size - offset ||
                !cfbf_view_add(&runs, &count, &capacity, limit, memory, (int64_t)offset, (int64_t)part))
                goto done;
            left -= part;
            sector = stream->minifat[sector];
        }
    } else {
        while (left) {
            uint64_t part = left < stream->sector_size ? left : stream->sector_size;
            if ((pd && xx_pd_is_stopped(pd)) || sector > BINDER_MAXREGSECT || (size_t)sector >= stream->fat_count || sector >= stream->sector_count ||
                steps++ >= stream->sector_count || !cfbf_view_add(&runs, &count, &capacity, limit, stream->device, binder_sector_offset(stream, sector), (int64_t)part))
                goto done;
            left -= part;
            sector = stream->fat[sector];
        }
    }
    /* The view validates every range against its device (a final sector cut
     * short by the end of the file fails here) and owns only the memory
     * device of a mini stream. */
    view = xx_io_multivolume_open(runs, count, memory != NULL);
    if (view && run_budget) *run_budget -= count; /* count <= limit <= *run_budget */
done:
    if (!view && memory) xx_io_close(memory);
    if (runs) xx_mem_free(runs);
    return view;
}
