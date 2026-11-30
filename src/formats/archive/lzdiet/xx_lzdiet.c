#include "../../xx_archive_reader_common.h"
#include "../../xx_archive_reader_templates.h"
#include "../../xx_format_io_helpers.h"
/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * lZdIeT stores no original name. The archive API exposes its one decoded
 * member as "payload" and always decodes the full header/table/chunk set.
 */

#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/formats/archive/lzdiet/xx_lzdiet.h"
#include "../../common/xx_format_options.h"

#include "xxfclib/algo/store/xx_store.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/strings/xx_string.h"

#include <stdio.h>

#define XX_LZDIET_PAYLOAD_NAME "payload"
#define XX_LZDIET_MAX_INPUT ((uint64_t)1024U * 1024U * 1024U)

typedef struct xx_lzdiet_context_s {
    uint64_t uncompressed_size;
    int64_t stream_size;
    uint16_t chunk_count;
    int64_t total_size;
} xx_lzdiet_context;

static void xx_lzdiet_vtable_destroy(Abstractformat *self);

static bool xx_lzdiet_read_exact_at(xx_io_device *device, int64_t offset, void *data, size_t size)
{
    return (data || size == 0U) && xx_format_read_exact_abs(device, offset, data, size, SIZE_MAX);
}

static bool xx_lzdiet_write_all(xx_io_device *device, const void *data, size_t size, xx_pd_struct *pd)
{ return xx_format_write_all(device, data, size, pd); }

static bool xx_lzdiet_decode_stream(Abstractformat *self, xx_io_device *destination, xx_lzdiet_context *context, xx_pd_struct *pd)
{
    int64_t total_size;
    int64_t input_size;
    uint8_t *input = NULL;
    uint8_t *output = NULL;
    xx_lzdiet_info info;
    size_t consumed_size = 0U;
    bool result = false;

    if (!self || !self->device || !context || self->base_address < 0 || (pd && xx_pd_is_stopped(pd))) {
        return false;
    }
    total_size = xx_io_total_size(self->device);
    if (total_size < self->base_address || (uint64_t)(total_size - self->base_address) > XX_LZDIET_MAX_INPUT) {
        return false;
    }
    input_size = total_size - self->base_address;
    if (input_size <= 0 || (uint64_t)input_size > (uint64_t)SIZE_MAX) {
        return false;
    }
    input = (uint8_t *)xx_mem_alloc((size_t)input_size);
    if (!input || !xx_lzdiet_read_exact_at(self->device, self->base_address, input, (size_t)input_size) || !xx_lzdiet_parse_memory(input, (size_t)input_size, &info)) {
        goto cleanup;
    }
    output = (uint8_t *)xx_mem_alloc((size_t)info.uncompressed_size);
    if (!output || !xx_lzdiet_decompress_memory(input, (size_t)input_size, output, (size_t)info.uncompressed_size, &consumed_size, &info) ||
        consumed_size != info.archive_size || (pd && xx_pd_is_stopped(pd)) ||
        (destination && !xx_lzdiet_write_all(destination, output, (size_t)info.uncompressed_size, pd))) {
        goto cleanup;
    }
    context->uncompressed_size = info.uncompressed_size;
    context->stream_size = (int64_t)info.archive_size;
    context->chunk_count = info.chunk_count;
    context->total_size = input_size;
    result = true;
cleanup:
    xx_mem_free(output);
    xx_mem_free(input);
    return result;
}

static bool xx_lzdiet_populate_record(Abstractformat *self, xx_archive_record *record)
{
    const xx_lzdiet *archive;
    if (!self || !record || !self->base_info_handled || !self->is_valid || self->format_size <= 0) {
        return false;
    }
    archive = (const xx_lzdiet *)self;
    xx_archive_record_cleanup(record);
    xx_archive_record_init(record);
    record->header_offset = self->base_address;
    record->header_size = 0x5fc;
    record->data_offset = self->base_address;
    record->compressed_size = self->format_size;
    return xx_archive_record_set_meta_str(record, XX_META_ID_ORIGINAL_NAME, XX_LZDIET_PAYLOAD_NAME) &&
           xx_archive_record_set_meta_u64(record, XX_META_ID_COMPRESSED_SIZE, (uint64_t)self->format_size) &&
           xx_archive_record_set_meta_u64(record, XX_META_ID_UNCOMPRESSED_SIZE, archive->uncompressed_size) &&
           xx_archive_record_set_meta_bool(record, XX_META_ID_IS_FOLDER, false) && xx_archive_record_set_meta_bool(record, XX_META_ID_IS_ENCRYPTED, false);
}

void xx_lzdiet_init(xx_lzdiet *archive, xx_io_device *device, int64_t base_address)
XX_ARCHIVE_INIT_BODY(archive, device, base_address, XX_ENDIAN_LITTLE, XX_FILE_TYPE_LZDIET,
    "application/x-lzdiet", "pad", xx_lzdiet, archive->format.destroy = xx_lzdiet_vtable_destroy; archive->stream_end = -1;)

xx_lzdiet *xx_lzdiet_create(xx_io_device *device, int64_t base_address)
XX_ARCHIVE_CREATE_BODY(xx_lzdiet, archive, xx_lzdiet_init, device, base_address)

void xx_lzdiet_destroy(xx_lzdiet *archive)
{
    if (!archive) return;
    if (archive->format.close) archive->format.close(&archive->format);
    xx_format_cleanup_extra_parameters(&archive->format);
    archive->uncompressed_size = 0U;
    archive->stream_end = -1;
    archive->chunk_count = 0U;
}

static void xx_lzdiet_vtable_destroy(Abstractformat *self)
{
    xx_lzdiet_destroy((xx_lzdiet *)self);
}

void xx_lzdiet_free(xx_lzdiet *archive)
XX_ARCHIVE_FREE_BODY(archive, xx_lzdiet_destroy)

bool xx_lzdiet_check_is_valid(Abstractformat *self, xx_pd_struct *pd)
{
    xx_lzdiet_context context;
    return xx_lzdiet_decode_stream(self, NULL, &context, pd);
}

bool xx_lzdiet_handle_base_info(Abstractformat *self, xx_pd_struct *pd)
{
    xx_lzdiet_context context;
    xx_lzdiet *archive;
    if (!self || !xx_lzdiet_decode_stream(self, NULL, &context, pd)) {
        if (self) {
            archive = (xx_lzdiet *)self;
            archive->uncompressed_size = 0U;
            archive->stream_end = -1;
            archive->chunk_count = 0U;
            self->format_size = -1;
            self->overlay_offset = -1;
            self->overlay_size = 0;
            self->number_of_archive_records = 0U;
            self->is_valid = false;
            self->base_info_handled = false;
        }
        return false;
    }
    archive = (xx_lzdiet *)self;
    archive->uncompressed_size = context.uncompressed_size;
    archive->stream_end = self->base_address + context.stream_size;
    archive->chunk_count = context.chunk_count;
    self->format_size = context.stream_size;
    self->number_of_archive_records = 1U;
    self->overlay_offset = context.total_size > context.stream_size ? self->base_address + context.stream_size : -1;
    self->overlay_size = context.total_size > context.stream_size ? context.total_size - context.stream_size : 0;
    self->file_type = XX_FILE_TYPE_LZDIET;
    self->format_type = XX_TYPE_ARCHIVE;
    self->is_archive = true;
    self->is_executable = false;
    self->is_crypted = false;
    self->is_valid = true;
    self->base_info_handled = true;
    return true;
}

int64_t xx_lzdiet_get_format_size(Abstractformat *self, xx_pd_struct *pd)
{
    return xx_archive_size_cached(self, pd, -1, false);
}

uint64_t xx_lzdiet_get_number_of_archive_records(Abstractformat *self, xx_pd_struct *pd)
{
    if (!self || (!self->base_info_handled && !xx_format_handle_base_info(self, pd))) {
        return 0U;
    }
    return 1U;
}

bool xx_lzdiet_unpack_to_device(xx_lzdiet *archive, xx_io_device *destination, xx_pd_struct *pd)
{
    xx_lzdiet_context context;
    if (!archive || !destination || (!archive->format.base_info_handled && !xx_format_handle_base_info(&archive->format, pd)) || !archive->format.is_valid ||
        !xx_lzdiet_decode_stream(&archive->format, destination, &context, pd)) {
        return false;
    }
    return context.stream_size == archive->format.format_size && context.uncompressed_size == archive->uncompressed_size && context.chunk_count == archive->chunk_count;
}

xx_archive_record_state *xx_lzdiet_create_archive_records_reading(Abstractformat *self, const xx_list_s *options, xx_pd_struct *pd)
{
    xx_archive_record_state *state;
    if (!self || !self->device || (!self->base_info_handled && !xx_format_handle_base_info(self, pd)) || !self->is_valid) {
        return NULL;
    }
    state = (xx_archive_record_state *)xx_mem_alloc(sizeof(*state));
    if (!state) return NULL;
    xx_archive_record_state_init(state, self);
    if (!xx_format_append_options(&state->options, options) || !xx_lzdiet_populate_record(self, &state->current_record)) {
        xx_archive_record_state_free(state);
        return NULL;
    }
    state->has_record = true;
    state->current_index = 0;
    state->total_records = 1;
    return state;
}

const xx_archive_record *xx_lzdiet_get_current_archive_record(Abstractformat *self, xx_archive_record_state *state)
{
    return self && state && state->format == self && state->has_record ? &state->current_record : NULL;
}

bool xx_lzdiet_archive_record_move_to_next(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    if (!self || !state || state->format != self || !state->has_record || (pd && xx_pd_is_stopped(pd))) {
        return false;
    }
    xx_archive_record_cleanup(&state->current_record);
    xx_archive_record_init(&state->current_record);
    state->has_record = false;
    return false;
}

bool xx_lzdiet_unpack_current_archive_record(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    const xx_var *path_value;
    const char *base_path = NULL;
    char *owned_path = NULL;
    char *destination_path = NULL;
    bool result;
    bool created = false;
    xx_lzdiet *archive = (xx_lzdiet *)self;
    if (!self || !state || state->format != self || !state->has_record || (pd && xx_pd_is_stopped(pd))) {
        return false;
    }
    path_value = xx_format_find_option(&state->options, XX_META_ID_OPT_UNPACK_PATH);
    if (!path_value) {
        xx_lzdiet_context context;
        return xx_lzdiet_decode_stream(self, NULL, &context, pd) && context.stream_size == self->format_size && context.uncompressed_size == archive->uncompressed_size;
    }
    if (path_value->type == XX_VAR_TYPE_STRING || path_value->type == XX_VAR_TYPE_STRING_VIEW) {
        base_path = xx_var_get_str(path_value);
    } else if (path_value->type == XX_VAR_TYPE_WSTRING || path_value->type == XX_VAR_TYPE_WSTRING_VIEW) {
        owned_path = xx_str_unicode_to_utf8(xx_var_get_wstr(path_value));
        base_path = owned_path;
    }
    if (!base_path) return false;
    if (base_path[0] != '\0' && base_path[xx_str_len(base_path) - 1U] != '/' && base_path[xx_str_len(base_path) - 1U] != '\\') {
        destination_path = xx_str_concat3(base_path, "/", XX_LZDIET_PAYLOAD_NAME);
    } else {
        destination_path = xx_str_concat(base_path, XX_LZDIET_PAYLOAD_NAME);
    }
    xx_str_free(owned_path);
    if (!destination_path || !xx_store_create_dirs_a(destination_path, false)) {
        xx_str_free(destination_path);
        return false;
    }
    {
        xx_io_device *output = xx_io_file_open(destination_path, "wb");
        created = output != NULL;
        result = output && xx_lzdiet_unpack_to_device(archive, output, pd);
        if (output && xx_io_close(output) != 0) result = false;
    }
    if (!result && created) xx_rt_remove(destination_path);
    xx_str_free(destination_path);
    return result;
}

void xx_lzdiet_free_archive_records_reading(Abstractformat *self, xx_archive_record_state *state)
{
    (void)self;
    xx_archive_record_state_free(state);
}

uint64_t xx_lzdiet_get_uncompressed_size(const xx_lzdiet *archive)
{
    return archive ? archive->uncompressed_size : 0U;
}

int64_t xx_lzdiet_get_stream_end(const xx_lzdiet *archive)
{
    return archive ? archive->stream_end : -1;
}

uint16_t xx_lzdiet_get_chunk_count(const xx_lzdiet *archive)
{
    return archive ? archive->chunk_count : 0U;
}
