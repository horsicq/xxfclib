/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */
#include "../../xx_format_small_templates.h"

#include "../../xx_archive_reader_common.h"
#include "../../xx_archive_reader_templates.h"
#include "../../xx_format_io_helpers.h"
#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/formats/archive/unixpack/xx_unixpack.h"
#include "../../common/xx_format_options.h"

#include "xxfclib/algo/store/xx_store.h"
#include "xxfclib/algo/unixpack/xx_unixpack.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/strings/xx_string.h"

#include <limits.h>
#include <stdio.h>

#define XX_UNIXPACK_PAYLOAD_NAME "payload"
#define XX_UNIXPACK_MAX_STREAM_SIZE ((uint64_t)1024U * 1024U * 1024U)

static void xx_unixpack_vtable_destroy(Abstractformat *self);

static bool xx_unixpack_read_exact_at(xx_io_device *device, int64_t offset, void *data, size_t size)
{
    return (data || size == 0U) && xx_format_read_exact_abs(device, offset, data, size, SIZE_MAX);
}

static bool xx_unixpack_write_all(xx_io_device *device, const void *data, size_t size, xx_pd_struct *pd)
{ return xx_format_write_all(device, data, size, pd); }

static bool xx_unixpack_decode_stream(Abstractformat *self, xx_io_device *destination, uint64_t *uncompressed_size, int64_t *stream_size, bool *is_old_version,
                                      xx_pd_struct *pd)
{
    int64_t total_size;
    int64_t input_size;
    uint8_t *input = NULL;
    uint8_t *output = NULL;
    uint64_t decoded_size;
    bool old_version;
    size_t written = 0U;
    bool result = false;
    if (!self || !self->device || self->base_address < 0 || !uncompressed_size || !stream_size || !is_old_version || (pd && xx_pd_is_stopped(pd))) {
        return false;
    }
    total_size = xx_io_total_size(self->device);
    if (total_size < self->base_address || total_size - self->base_address < 6 || (uint64_t)(total_size - self->base_address) > XX_UNIXPACK_MAX_STREAM_SIZE ||
        (uint64_t)(total_size - self->base_address) > (uint64_t)SIZE_MAX) {
        return false;
    }
    input_size = total_size - self->base_address;
    input = (uint8_t *)xx_mem_alloc((size_t)input_size);
    if (!input || !xx_unixpack_read_exact_at(self->device, self->base_address, input, (size_t)input_size) ||
        !xx_unixpack_parse_header(input, (size_t)input_size, &decoded_size, &old_version) || decoded_size > XX_UNIXPACK_MAX_STREAM_SIZE ||
        decoded_size > (uint64_t)SIZE_MAX) {
        goto cleanup;
    }
    output = (uint8_t *)xx_mem_alloc(decoded_size != 0U ? (size_t)decoded_size : 1U);
    if (!output || !xx_unixpack_decode_memory(input, (size_t)input_size, output, (size_t)decoded_size, &written) || written != (size_t)decoded_size ||
        (destination && !xx_unixpack_write_all(destination, output, written, pd))) {
        goto cleanup;
    }
    *uncompressed_size = decoded_size;
    *stream_size = input_size;
    *is_old_version = old_version;
    result = true;
cleanup:
    xx_mem_free(output);
    xx_mem_free(input);
    return result;
}

/* Member name: an old (1F 1F) pack file opened on its own is named after the file with
 * its ".p" suffix removed (pack's convention); everything else stays "payload". */
static void xx_unixpack_member_name(Abstractformat *self, char *out, size_t capacity)
{
    const xx_unixpack *archive = (const xx_unixpack *)self;
    const char *path = self->device && self->base_address == 0 ? xx_io_source_path(self->device) : NULL;
    const char *leaf;
    const char *c;
    size_t n;
    xx_rt_snprintf(out, capacity, "%s", XX_UNIXPACK_PAYLOAD_NAME);
    if (!path || !archive->is_old_version) return;
    leaf = path;
    for (c = path; *c; ++c) {
        if (*c == '/' || *c == '\\') leaf = c + 1;
    }
    n = xx_str_len(leaf);
    if (n < 3U || leaf[n - 2U] != '.' || (leaf[n - 1U] != 'p' && leaf[n - 1U] != 'P')) return;
    n -= 2U;
    if (n >= capacity) return;
    xx_rt_memcpy(out, leaf, n);
    out[n] = '\0';
}

static bool xx_unixpack_populate_record(Abstractformat *self, xx_archive_record *record)
{
    const xx_unixpack *archive;
    char member_name[256];
    if (!self || !record || !self->base_info_handled || !self->is_valid || self->format_size < 6) {
        return false;
    }
    archive = (const xx_unixpack *)self;
    xx_unixpack_member_name(self, member_name, sizeof(member_name));
    xx_archive_record_cleanup(record);
    xx_archive_record_init(record);
    record->header_offset = self->base_address;
    record->header_size = 6;
    record->data_offset = self->base_address + 6;
    record->compressed_size = self->format_size;
    return xx_archive_record_set_meta_str(record, XX_META_ID_ORIGINAL_NAME, member_name) &&
           xx_archive_record_set_meta_u64(record, XX_META_ID_UNCOMPRESSED_SIZE, archive->uncompressed_size) &&
           xx_archive_record_set_meta_u64(record, XX_META_ID_COMPRESSED_SIZE, (uint64_t)self->format_size) &&
           xx_archive_record_set_meta_bool(record, XX_META_ID_IS_FOLDER, false) && xx_archive_record_set_meta_bool(record, XX_META_ID_IS_ENCRYPTED, false);
}

void xx_unixpack_init(xx_unixpack *archive, xx_io_device *device, int64_t base_address)
XX_ARCHIVE_INIT_BODY(archive, device, base_address, XX_ENDIAN_BIG, XX_FILE_TYPE_UNIX_PACK,
    "application/x-pack", "z", xx_unixpack, archive->format.destroy = xx_unixpack_vtable_destroy; archive->stream_end = -1;)

xx_unixpack *xx_unixpack_create(xx_io_device *device, int64_t base_address)
XX_ARCHIVE_CREATE_BODY(xx_unixpack, archive, xx_unixpack_init, device, base_address)

void xx_unixpack_destroy(xx_unixpack *archive)
{
    if (!archive) return;
    if (archive->format.close) archive->format.close(&archive->format);
    xx_format_cleanup_extra_parameters(&archive->format);
    archive->uncompressed_size = 0U;
    archive->stream_end = -1;
    archive->is_old_version = false;
}

static void xx_unixpack_vtable_destroy(Abstractformat *self)
{
    xx_unixpack_destroy((xx_unixpack *)self);
}

void xx_unixpack_free(xx_unixpack *archive)
XX_ARCHIVE_FREE_BODY(archive, xx_unixpack_destroy)

bool xx_unixpack_check_is_valid(Abstractformat *self, xx_pd_struct *pd)
{
    uint64_t uncompressed_size;
    int64_t stream_size;
    bool old_version;
    return xx_unixpack_decode_stream(self, NULL, &uncompressed_size, &stream_size, &old_version, pd);
}

bool xx_unixpack_handle_base_info(Abstractformat *self, xx_pd_struct *pd)
{
    uint64_t uncompressed_size;
    int64_t stream_size;
    bool old_version;
    xx_unixpack *archive;
    if (!self || !xx_unixpack_decode_stream(self, NULL, &uncompressed_size, &stream_size, &old_version, pd)) {
        if (self) {
            archive = (xx_unixpack *)self;
            archive->uncompressed_size = 0U;
            archive->stream_end = -1;
            archive->is_old_version = false;
            self->format_size = -1;
            self->overlay_offset = -1;
            self->overlay_size = 0;
            self->number_of_archive_records = 0U;
            self->is_valid = false;
            self->base_info_handled = false;
        }
        return false;
    }
    archive = (xx_unixpack *)self;
    archive->uncompressed_size = uncompressed_size;
    archive->stream_end = self->base_address + stream_size;
    archive->is_old_version = old_version;
    self->format_size = stream_size;
    self->number_of_archive_records = 1U;
    self->overlay_offset = -1;
    self->overlay_size = 0;
    self->file_type = XX_FILE_TYPE_UNIX_PACK;
    self->format_type = XX_TYPE_ARCHIVE;
    self->is_archive = true;
    self->is_executable = false;
    self->is_crypted = false;
    self->is_valid = true;
    self->base_info_handled = true;
    return true;
}

int64_t xx_unixpack_get_format_size(Abstractformat *self, xx_pd_struct *pd)
{
    return xx_archive_size_cached(self, pd, -1, false);
}

uint64_t xx_unixpack_get_number_of_archive_records(Abstractformat *self, xx_pd_struct *pd)
{
    if (!self || (!self->base_info_handled && !xx_format_handle_base_info(self, pd))) {
        return 0U;
    }
    return 1U;
}

bool xx_unixpack_unpack_to_device(xx_unixpack *archive, xx_io_device *destination, xx_pd_struct *pd)
{
    uint64_t uncompressed_size;
    int64_t stream_size;
    bool old_version;
    if (!archive || !destination || (!archive->format.base_info_handled && !xx_format_handle_base_info(&archive->format, pd)) || !archive->format.is_valid ||
        !xx_unixpack_decode_stream(&archive->format, destination, &uncompressed_size, &stream_size, &old_version, pd)) {
        return false;
    }
    return stream_size == archive->format.format_size && uncompressed_size == archive->uncompressed_size && old_version == archive->is_old_version;
}

xx_archive_record_state *xx_unixpack_create_archive_records_reading(Abstractformat *self, const xx_list_s *options, xx_pd_struct *pd)
{
    xx_archive_record_state *state;
    if (!self || !self->device || (!self->base_info_handled && !xx_format_handle_base_info(self, pd)) || !self->is_valid) {
        return NULL;
    }
    state = (xx_archive_record_state *)xx_mem_alloc(sizeof(*state));
    if (!state) return NULL;
    xx_archive_record_state_init(state, self);
    if (!xx_format_append_options(&state->options, options) || !xx_unixpack_populate_record(self, &state->current_record)) {
        xx_archive_record_state_free(state);
        return NULL;
    }
    state->has_record = true;
    state->current_index = 0;
    state->total_records = 1;
    return state;
}

const xx_archive_record *xx_unixpack_get_current_archive_record(Abstractformat *self, xx_archive_record_state *state)
{
    return self && state && state->format == self && state->has_record ? &state->current_record : NULL;
}

bool xx_unixpack_archive_record_move_to_next(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    XX_FORMAT_RECORDS_EOF_BODY(self, state, pd)
}

bool xx_unixpack_unpack_current_archive_record(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    const xx_var *path_value;
    const char *base_path = NULL;
    char *owned_path = NULL;
    char *destination_path;
    char member_name[256];
    bool result;
    bool created = false;
    xx_unixpack *archive = (xx_unixpack *)self;
    if (!self || !state || state->format != self || !state->has_record || (pd && xx_pd_is_stopped(pd))) {
        return false;
    }
    path_value = xx_format_find_option(&state->options, XX_META_ID_OPT_UNPACK_PATH);
    if (!path_value) {
        uint64_t size;
        int64_t compressed_size;
        bool old_version;
        return xx_unixpack_decode_stream(self, NULL, &size, &compressed_size, &old_version, pd) && compressed_size == self->format_size &&
               size == archive->uncompressed_size && old_version == archive->is_old_version;
    }
    if (path_value->type == XX_VAR_TYPE_STRING || path_value->type == XX_VAR_TYPE_STRING_VIEW) {
        base_path = xx_var_get_str(path_value);
    } else if (path_value->type == XX_VAR_TYPE_WSTRING || path_value->type == XX_VAR_TYPE_WSTRING_VIEW) {
        owned_path = xx_str_unicode_to_utf8(xx_var_get_wstr(path_value));
        base_path = owned_path;
    }
    if (!base_path) {
        if (owned_path) xx_str_free(owned_path);
        return false;
    }
    xx_unixpack_member_name(self, member_name, sizeof(member_name));
    if (base_path[0] != '\0' && base_path[xx_str_len(base_path) - 1U] != '/' && base_path[xx_str_len(base_path) - 1U] != '\\') {
        destination_path = xx_str_concat3(base_path, "/", member_name);
    } else {
        destination_path = xx_str_concat(base_path, member_name);
    }
    if (owned_path) xx_str_free(owned_path);
    if (!destination_path || !xx_store_create_dirs_a(destination_path, false)) {
        if (destination_path) xx_str_free(destination_path);
        return false;
    }
    {
        xx_io_device *output = xx_io_file_open(destination_path, "wb");
        created = output != NULL;
        result = output && xx_unixpack_unpack_to_device(archive, output, pd);
        if (output && xx_io_close(output) != 0) result = false;
    }
    if (!result && created) xx_rt_remove(destination_path);
    xx_str_free(destination_path);
    return result;
}

void xx_unixpack_free_archive_records_reading(Abstractformat *self, xx_archive_record_state *state)
{
    (void)self;
    xx_archive_record_state_free(state);
}

uint64_t xx_unixpack_get_uncompressed_size(const xx_unixpack *archive)
{
    return archive ? archive->uncompressed_size : 0U;
}

int64_t xx_unixpack_get_stream_end(const xx_unixpack *archive)
{
    return archive ? archive->stream_end : -1;
}

bool xx_unixpack_is_old_version(const xx_unixpack *archive)
{
    return archive && archive->is_old_version;
}
