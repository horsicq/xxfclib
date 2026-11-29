/* Copyright (c) 2026 hors<horsicq@gmail.com>. SPDX-License-Identifier: MIT */
#ifndef XX_BOUNDED_ARCHIVE_READER_H
#define XX_BOUNDED_ARCHIVE_READER_H

#include "xxfclib/formats/xx_format.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/rt/xx_rt.h"

#include <stdio.h>

#define XX_BOUNDED_ARCHIVE_READ_CHUNK 65536U

/* Read an absolute span, polling between chunks and restoring the cursor even
 * when the device returns short reads, fails, or the operation is cancelled. */
static inline bool xx_bounded_archive_read_at(Abstractformat *format, int64_t offset, void *buffer, size_t size, xx_pd_struct *pd)
{
    int64_t saved;
    size_t done = 0;
    bool ok;

    if (!format || !format->device || offset < 0 || (!buffer && size)) return false;
    saved = xx_io_tell(format->device);
    if (saved < 0) return false;

    ok = !(pd && xx_pd_is_stopped(pd)) && xx_io_seek64(format->device, offset, SEEK_SET) == 0;
    while (ok && done < size) {
        size_t chunk = size - done;
        ssize_t received;
        if (pd && xx_pd_is_stopped(pd)) {
            ok = false;
            break;
        }
        if (chunk > XX_BOUNDED_ARCHIVE_READ_CHUNK) chunk = XX_BOUNDED_ARCHIVE_READ_CHUNK;
        received = xx_io_read(format->device, (uint8_t *)buffer + done, chunk);
        if (received <= 0 || (size_t)received > chunk) {
            ok = false;
            break;
        }
        done += (size_t)received;
    }
    if (xx_io_seek64(format->device, saved, SEEK_SET) != 0) return false;
    return ok && !(pd && xx_pd_is_stopped(pd));
}

/* Verify a retained input snapshot before or after decoding from it. */
static inline bool xx_bounded_archive_matches_input(Abstractformat *format, const uint8_t *input, size_t size, xx_pd_struct *pd)
{
    int64_t total = xx_io_total_size(format->device);
    uint8_t *chunk;
    size_t offset = 0;

    if (total < format->base_address || (uint64_t)(total - format->base_address) != size) return false;
    chunk = (uint8_t *)xx_mem_alloc(XX_BOUNDED_ARCHIVE_READ_CHUNK);
    if (!chunk) return false;
    while (offset < size) {
        size_t length = size - offset;
        if (length > XX_BOUNDED_ARCHIVE_READ_CHUNK) length = XX_BOUNDED_ARCHIVE_READ_CHUNK;
        if (!xx_bounded_archive_read_at(format, format->base_address + (int64_t)offset, chunk, length, pd) ||
            xx_rt_memcmp(chunk, input + offset, length) != 0) {
            break;
        }
        offset += length;
    }
    xx_mem_free(chunk);
    return offset == size;
}

/* Every occurrence of a limit constrains the operation, including duplicates. */
static inline uint64_t xx_bounded_archive_limit(const Abstractformat *format, const xx_list_s *options, uint32_t id)
{
    const xx_var *configured = xx_format_find_extra_parameter(format, id);
    uint64_t limit = configured ? xx_var_get_u64(configured) : UINT64_MAX;
    if (!options) return limit;

    for (size_t i = 0; i < options->count; ++i) {
        const xx_meta *option = (const xx_meta *)xx_list_at(options, i);
        if (option && option->meta_id == id) {
            uint64_t value = xx_var_get_u64(&option->var);
            if (value < limit) limit = value;
        }
    }
    return limit;
}

#define XX_BOUNDED_ARCHIVE_OPTION_BYTES 8192U
#define XX_BOUNDED_ARCHIVE_MAX_OPTIONS 64U

/* Both owned strings and borrowed views have explicit lengths. Charge the
 * terminator in the aggregate quota and reject unsupported reference types. */
static inline bool xx_bounded_archive_options_valid(const xx_list_s *options)
{
    size_t remaining = XX_BOUNDED_ARCHIVE_OPTION_BYTES;
    if (!options) return true;
    if (options->count > XX_BOUNDED_ARCHIVE_MAX_OPTIONS) return false;

    for (size_t i = 0; i < options->count; ++i) {
        const xx_meta *option = (const xx_meta *)xx_list_at(options, i);
        if (!option) return false;

        const xx_var *value = &option->var;
        if (value->type == XX_VAR_TYPE_STRING || value->type == XX_VAR_TYPE_STRING_VIEW) {
            size_t length = value->val.str.len;
            if (length >= remaining || (length && !value->val.str.ptr)) return false;
            remaining -= length + 1U;
        } else if (value->type == XX_VAR_TYPE_WSTRING || value->type == XX_VAR_TYPE_WSTRING_VIEW) {
            size_t length = value->val.wstr.len;
            if (length >= remaining / sizeof(wchar_t) || (length && !value->val.wstr.ptr)) return false;
            remaining -= (length + 1U) * sizeof(wchar_t);
        } else if (value->type >= XX_VAR_TYPE_STRING) {
            return false;
        }
    }
    return true;
}

static inline char *xx_bounded_archive_copy_string(const char *text, size_t length)
{
    char *copy;
    if (length >= XX_BOUNDED_ARCHIVE_OPTION_BYTES || (length && !text)) return NULL;
    copy = xx_str_create_len(length);
    if (copy && length) xx_rt_memcpy(copy, text, length);
    return copy;
}

static inline wchar_t *xx_bounded_archive_copy_wstring(const wchar_t *text, size_t length)
{
    wchar_t *copy;
    if (length >= XX_BOUNDED_ARCHIVE_OPTION_BYTES / sizeof(wchar_t) || (length && !text)) return NULL;
    copy = xx_str_wcreate_len(length);
    if (copy && length) xx_rt_memcpy(copy, text, length * sizeof(*copy));
    return copy;
}

/* Iterator state owns string options even when the caller supplied a view. */
static inline bool xx_bounded_archive_copy_options(xx_list_s *destination, const xx_list_s *options)
{
    if (!options) return true;
    if (!xx_bounded_archive_options_valid(options)) return false;

    for (size_t i = 0; i < options->count; ++i) {
        const xx_meta *option = (const xx_meta *)xx_list_at(options, i);
        const xx_var *value = &option->var;
        xx_meta copy;
        xx_meta_init(&copy, option->meta_id);
        if (value->type == XX_VAR_TYPE_STRING || value->type == XX_VAR_TYPE_STRING_VIEW) {
            char *text = xx_bounded_archive_copy_string(value->val.str.ptr, value->val.str.len);
            if (!text) return false;
            xx_var_set_str_take(&copy.var, text, value->val.str.len);
        } else if (value->type == XX_VAR_TYPE_WSTRING || value->type == XX_VAR_TYPE_WSTRING_VIEW) {
            wchar_t *text = xx_bounded_archive_copy_wstring(value->val.wstr.ptr, value->val.wstr.len);
            if (!text) return false;
            xx_var_set_wstr_take(&copy.var, text, value->val.wstr.len);
        } else if (!xx_var_copy(&copy.var, value)) {
            xx_meta_cleanup(&copy);
            return false;
        }
        if (!xx_list_append(destination, &copy)) {
            xx_meta_cleanup(&copy);
            return false;
        }
    }
    return true;
}

/* A caller may append a path view to an existing iterator. Read only its
 * declared length, then pass a terminated string to the path routines. */
static inline char *xx_bounded_archive_owned_path(const xx_var *value)
{
    if (!value) return NULL;
    if (value->type == XX_VAR_TYPE_STRING || value->type == XX_VAR_TYPE_STRING_VIEW) {
        return xx_bounded_archive_copy_string(value->val.str.ptr, value->val.str.len);
    }
    if (value->type == XX_VAR_TYPE_WSTRING || value->type == XX_VAR_TYPE_WSTRING_VIEW) {
        wchar_t *wide = xx_bounded_archive_copy_wstring(value->val.wstr.ptr, value->val.wstr.len);
        char *path;
        if (!wide) return NULL;
        path = xx_str_unicode_to_utf8(wide);
        xx_str_wfree(wide);
        return path;
    }
    return NULL;
}

#endif
