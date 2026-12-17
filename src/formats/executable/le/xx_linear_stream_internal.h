/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */
#ifndef XX_LINEAR_STREAM_INTERNAL_H
#define XX_LINEAR_STREAM_INTERNAL_H

#include "xx_linear_internal.h"
#include "xxfclib/formats/xx_format_streams.h"
#include "xxfclib/data/xx_data.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/strings/xx_string.h"
#include <limits.h>
#include <stdio.h>
#include <string.h>

/* All positions here are relative to the reader base, except record offsets.
 * Reads use read_at so independent cursors never move the borrowed device. */
typedef struct linear_input {
    Abstractformat *format;
    xx_linear_executable *linear;
    uint64_t size;
    uint64_t cache_at;
    size_t cache_size;
    unsigned char cache[4096];
} linear_input;

static inline bool linear_error(xx_pd_struct *pd, const char *message)
{
    xx_pd_set_error(pd, xx_pd_is_stopped(pd) ? XXFC_ERR_GENERIC : XXFC_ERR_IO, message);
    return false;
}

static inline bool linear_input_init(linear_input *in, Abstractformat *format, xx_pd_struct *pd)
{
    int64_t total;
    xx_linear_executable *linear = (xx_linear_executable *)format;
    if (!format || !format->device || format->base_address < 0 || xx_pd_is_stopped(pd))
        return linear_error(pd, "Invalid or cancelled LE/LX cursor");
    if (!format->base_info_handled) {
        int64_t saved = xx_io_tell(format->device);
        bool valid;
        if (saved < 0) return linear_error(pd, "Cannot save LE/LX input position");
        valid = xx_linear_handle_impl(format, pd, linear->expected_signature);
        if (xx_io_seek64(format->device, saved, SEEK_SET) != 0) return linear_error(pd, "Cannot restore LE/LX input position");
        if (!valid) return linear_error(pd, "Invalid LE/LX header or object/page table");
    }
    total = xx_io_total_size(format->device);
    if (total < format->base_address) return linear_error(pd, "Invalid LE/LX device size");
    in->format = format;
    in->linear = linear;
    in->size = (uint64_t)(total - format->base_address);
    in->cache_size = 0;
    return true;
}

static inline bool linear_read(linear_input *in, uint64_t at, void *bytes, size_t size, xx_pd_struct *pd)
{
    if (xx_pd_is_stopped(pd)) return linear_error(pd, "LE/LX cursor cancelled");
    if (at > in->size || size > in->size - at) return linear_error(pd, "Truncated LE/LX table");
    if (size <= sizeof(in->cache)) {
        if (!in->cache_size || at < in->cache_at || at - in->cache_at > in->cache_size || size > in->cache_size - (size_t)(at - in->cache_at)) {
            uint64_t remaining = in->size - at;
            in->cache_at = at;
            in->cache_size = remaining > sizeof(in->cache) ? sizeof(in->cache) : (size_t)remaining;
            if (!xx_io_read_at(in->format->device, in->format->base_address + (int64_t)at, in->cache, in->cache_size)) {
                in->cache_size = 0;
                return linear_error(pd, "Cannot read LE/LX table");
            }
        }
        memcpy(bytes, in->cache + (size_t)(at - in->cache_at), size);
        return true;
    }
    return xx_io_read_at(in->format->device, in->format->base_address + (int64_t)at, bytes, size) || linear_error(pd, "Cannot read LE/LX table");
}

static inline bool linear_uint(linear_input *in, uint64_t *at, uint64_t end, unsigned width, uint32_t *value, xx_pd_struct *pd)
{
    unsigned char bytes[4];
    if (*at > end || width > end - *at || !linear_read(in, *at, bytes, width, pd)) return linear_error(pd, "Truncated LE/LX record");
    *value = width == 1 ? bytes[0] : width == 2 ? xx_data_get_le16(bytes) : xx_data_get_le32(bytes);
    *at += width;
    return true;
}

/* Loader/fixup offsets are header relative except the iterated-page data
 * (0x4c), which, like data/debug/VxD resources, is file relative. The next
 * declared table bounds a
 * variable length table, so a missing terminator cannot consume another table. */
static inline uint64_t linear_table_end(linear_input *in, uint64_t start)
{
    static const unsigned fields[] = {0x40,0x48,0x4c,0x50,0x58,0x5c,0x60,0x68,0x6c,0x70,0x78,0x7c};
    uint64_t end = in->size;
    size_t i;
    for (i = 0; i < sizeof(fields)/sizeof(fields[0]); ++i) {
        unsigned char bytes[4];
        uint64_t at = (uint64_t)in->linear->linear_offset + fields[i];
        if (linear_read(in, at, bytes, 4, NULL)) {
            uint32_t off = xx_data_get_le32(bytes);
            uint64_t candidate = fields[i] == 0x4c ? off : (uint64_t)in->linear->linear_offset + off;
            if (off && candidate > start && candidate < end) end = candidate;
        }
    }
    if (in->linear->data_pages_offset > start && in->linear->data_pages_offset < end) end = in->linear->data_pages_offset;
    if (in->linear->nonresident_name_table_offset > start && in->linear->nonresident_name_table_offset < end) end = in->linear->nonresident_name_table_offset;
    if (in->linear->debug_info_offset > start && in->linear->debug_info_offset < end) end = in->linear->debug_info_offset;
    if (in->linear->signature == XX_LE_SIGNATURE && in->linear->windows_resource_offset > start && in->linear->windows_resource_offset < end)
        end = in->linear->windows_resource_offset;
    return end;
}

static inline char *linear_string(linear_input *in, uint64_t *at, uint64_t end, xx_pd_struct *pd)
{
    uint32_t length;
    char *result;
    if (!linear_uint(in, at, end, 1, &length, pd)) return NULL;
    if (*at > end || length > end - *at) { linear_error(pd, "Truncated LE/LX name"); return NULL; }
#if SIZE_MAX <= UINT32_MAX
    if (length > SIZE_MAX - 1U) { linear_error(pd, "LE/LX name too long"); return NULL; }
#endif
    result = (char *)xx_mem_alloc((size_t)length + 1U);
    if (!result) { linear_error(pd, "Cannot allocate LE/LX name"); return NULL; }
    if (!linear_read(in, *at, result, length, pd)) { xx_mem_free(result); return NULL; }
    result[length] = 0;
    *at += length;
    return result;
}

static inline bool linear_page(linear_input *in, uint32_t index, uint64_t *at, uint64_t *size)
{
    xx_linear_executable *le = in->linear;
    xx_linear_page *page;
    if (index >= le->module_page_count) return false;
    page = &le->pages[index];
    if ((page->flags & 7U) != 0) return false;
    if (le->signature == XX_LE_SIGNATURE) {
        if (!page->data_offset) return false;
        *at = (uint64_t)le->data_pages_offset + ((uint64_t)page->data_offset - 1U) * le->page_size;
        *size = page->data_offset == le->module_page_count && le->last_page_size_or_shift && le->last_page_size_or_shift <= le->page_size ? le->last_page_size_or_shift : le->page_size;
    } else {
        *at = (uint64_t)le->data_pages_offset + ((uint64_t)page->data_offset << (le->last_page_size_or_shift & 31U));
        *size = page->data_size ? page->data_size : le->page_size;
    }
    return *at <= in->size && *size <= in->size - *at;
}

static inline bool linear_location(linear_input *in, uint32_t object, uint64_t displacement, uint64_t length, int64_t *offset, uint64_t *address, xx_pd_struct *pd)
{
    xx_linear_executable *le = in->linear;
    xx_linear_object *obj;
    uint64_t module = in->format->module_address == UINT64_MAX ? 0 : in->format->module_address;
    uint64_t page, within, at, size, remaining = length, expected = 0;
    *offset = -1;
    *address = UINT64_MAX;
    if (!object || object > le->object_count) return linear_error(pd, "Invalid LE/LX object index");
    obj = &le->objects[object - 1U];
    if (displacement > obj->virtual_size || length > obj->virtual_size - displacement) return linear_error(pd, "LE/LX reference exceeds its object");
    if (module > UINT64_MAX - obj->base_address || module + obj->base_address > UINT64_MAX - displacement)
        return linear_error(pd, "LE/LX address overflow");
    *address = module + obj->base_address + displacement;
    page = displacement / le->page_size;
    within = displacement % le->page_size;
    do {
        uint64_t take;
        if (page >= obj->page_count || !obj->first_page || !linear_page(in, obj->first_page - 1U + (uint32_t)page, &at, &size) || within >= size)
            { *offset = -1; return true; } /* zero fill/iterated pages have no direct file offset */
        take = le->page_size - within;
        if (take > remaining) take = remaining;
        if (take > size - within || (expected && at + within != expected)) { *offset = -1; return true; }
        if (*offset < 0) *offset = in->format->base_address + (int64_t)(at + within);
        expected = at + within + take;
        remaining -= take;
        within = 0;
        ++page;
    } while (remaining);
    return true;
}

#endif
