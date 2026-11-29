/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/formats/archive/lz4/xx_lz4.h"
#include "../../common/xx_format_options.h"

#include "xxfclib/algo/lz4/xx_lz4.h"
#include "xxfclib/algo/store/xx_store.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/strings/xx_string.h"

#include <limits.h>
#include <stdio.h>
#include <string.h>
#include "xxfclib/data/xx_data.h"

#define XX_LZ4_PAYLOAD_NAME "payload"
#define XX_LZ4_FRAME_MAGIC UINT32_C(0x184D2204)
#define XX_LZ4_SKIP_MAGIC UINT32_C(0x184D2A50)
#define XX_LZ4_MAX_STREAM_SIZE ((uint64_t)1024U * 1024U * 1024U)

#define XX_LZ4_XXH_PRIME1 UINT32_C(2654435761)
#define XX_LZ4_XXH_PRIME2 UINT32_C(2246822519)
#define XX_LZ4_XXH_PRIME3 UINT32_C(3266489917)
#define XX_LZ4_XXH_PRIME4 UINT32_C(668265263)
#define XX_LZ4_XXH_PRIME5 UINT32_C(374761393)

static void xx_lz4_vtable_destroy(Abstractformat *self);

static uint32_t xx_lz4_rotl32(uint32_t value, unsigned count)
{
    return (value << count) | (value >> (32U - count));
}

/* A small local xxHash32 implementation used solely to authenticate frame
 * descriptors.  It is independently written from the public LZ4 format. */
static uint32_t xx_lz4_xxh32(const uint8_t *data, size_t size)
{
    uint32_t hash = XX_LZ4_XXH_PRIME5 + (uint32_t)size;
    size_t offset = 0U;
    while (size - offset >= 4U) {
        hash += xx_data_get_u32(data + offset, 4, 0, false) * XX_LZ4_XXH_PRIME3;
        hash = xx_lz4_rotl32(hash, 17U) * XX_LZ4_XXH_PRIME4;
        offset += 4U;
    }
    while (offset < size) {
        hash += (uint32_t)data[offset++] * XX_LZ4_XXH_PRIME5;
        hash = xx_lz4_rotl32(hash, 11U) * XX_LZ4_XXH_PRIME1;
    }
    hash ^= hash >> 15U;
    hash *= XX_LZ4_XXH_PRIME2;
    hash ^= hash >> 13U;
    hash *= XX_LZ4_XXH_PRIME3;
    hash ^= hash >> 16U;
    return hash;
}

static bool xx_lz4_block_limit(uint8_t descriptor, size_t *limit)
{
    if (!limit) return false;
    switch ((descriptor >> 4U) & 7U) {
        case 4U: *limit = 64U * 1024U; return true;
        case 5U: *limit = 256U * 1024U; return true;
        case 6U: *limit = 1024U * 1024U; return true;
        case 7U: *limit = 4U * 1024U * 1024U; return true;
        default: return false;
    }
}

static bool xx_lz4_read_exact_at(xx_io_device *device, int64_t offset, void *data, size_t size)
{
    size_t done = 0U;
    if (!device || (!data && size != 0U) || offset < 0 || xx_io_seek64(device, offset, SEEK_SET) != 0) {
        return false;
    }
    while (done < size) {
        ssize_t amount = xx_io_read(device, (uint8_t *)data + done, size - done);
        if (amount <= 0 || (size_t)amount > size - done) return false;
        done += (size_t)amount;
    }
    return true;
}

static bool xx_lz4_take(const uint8_t **cursor, const uint8_t *end, size_t count)
{
    if (!cursor || !*cursor || !end || (size_t)(end - *cursor) < count) {
        return false;
    }
    *cursor += count;
    return true;
}

/* A partial next frame must remain a truncation, not become an overlay. */
static bool xx_lz4_magic_prefix(const uint8_t *bytes, size_t size)
{
    static const uint8_t standard[] = {4U, 0x22U, 0x4dU, 0x18U};
    static const uint8_t legacy[] = {2U, 0x21U, 0x4cU, 0x18U};
    uint8_t skippable[] = {0x50U, 0x2aU, 0x4dU, 0x18U};
    if (size == 0U || size >= 4U) return false;
    if (bytes[0] >= 0x50U && bytes[0] <= 0x5fU) skippable[0] = bytes[0];
    return xx_rt_memcmp(bytes, standard, size) == 0 || xx_rt_memcmp(bytes, legacy, size) == 0 || xx_rt_memcmp(bytes, skippable, size) == 0;
}

/* Walk LZ4 frames without decompressing their blocks. A block-count ceiling
 * bounds decoding when a frame omits the optional content-size field. */
static bool xx_lz4_scan_frames(const uint8_t *source, size_t size, uint64_t *uncompressed_size, uint64_t *frame_count, uint64_t *upper_bound,
                               bool *all_content_sizes_present, size_t *encoded_size)
{
    const uint8_t *cursor = source;
    const uint8_t *end;
    uint64_t total = 0U;
    uint64_t frames = 0U;
    /* Every block expands to at most the frame's declared blockMaxSize, so
     * blocks x block_limit is an exact ceiling on the output. That is what a
     * caller needs when no content size is present, and it beats guessing a
     * capacity and growing: the bound comes from the data, not from a ratio. */
    uint64_t ceiling = 0U;
    bool all_sized = true;

    if (!source || !uncompressed_size || !frame_count || size < 4U) {
        return false;
    }
    end = source + size;
    while (cursor < end) {
        uint32_t magic;
        const uint8_t *descriptor_start;
        uint8_t flags;
        uint8_t block_descriptor;
        size_t block_limit;
        uint64_t content_size;
        bool block_checksum;
        bool content_checksum;

        if ((size_t)(end - cursor) < 4U) {
            if (frames == 0U || xx_lz4_magic_prefix(cursor, (size_t)(end - cursor))) return false;
            break;
        }
        magic = xx_data_get_u32(cursor, 4, 0, false);
        if (magic != XX_LZ4_FRAME_MAGIC && (magic & UINT32_C(0xfffffff0)) != XX_LZ4_SKIP_MAGIC) {
            /* An unrelated tail after complete frames is an overlay. A known
             * legacy frame is unsupported input, not unrelated tail data. */
            if (frames == 0U || magic == UINT32_C(0x184c2102)) return false;
            break;
        }
        cursor += 4U;
        if ((magic & UINT32_C(0xFFFFFFF0)) == XX_LZ4_SKIP_MAGIC) {
            uint32_t skipped_size;
            if ((size_t)(end - cursor) < 4U) return false;
            skipped_size = xx_data_get_u32(cursor, 4, 0, false);
            cursor += 4U;
            if (!xx_lz4_take(&cursor, end, (size_t)skipped_size)) {
                return false;
            }
            continue;
        }
        if (magic != XX_LZ4_FRAME_MAGIC || (size_t)(end - cursor) < 3U) {
            return false;
        }
        descriptor_start = cursor;
        flags = *cursor++;
        block_descriptor = *cursor++;
        if ((flags >> 6U) != 1U || (flags & UINT8_C(0x02)) != 0U || (flags & UINT8_C(0x01)) != 0U || (block_descriptor & UINT8_C(0x8F)) != 0U ||
            !xx_lz4_block_limit(block_descriptor, &block_limit)) {
            return false;
        }
        /* The content-size field is OPTIONAL: bit 0x08 says whether it is
         * present, and the lz4 CLI does not write it by default. Requiring it
         * -- and then reading eight bytes that are not there -- rejected every
         * ordinary .lz4 file. The codec in src/algo/lz4 already treats it as
         * optional; only this scanner did not. */
        content_size = 0U;
        if ((flags & UINT8_C(0x08)) != 0U) {
            if ((size_t)(end - cursor) < 8U) return false;
            content_size = xx_data_get_u64(cursor, 8, 0, false);
            cursor += 8U;
        } else {
            all_sized = false;
        }
        if (cursor == end || *cursor != (uint8_t)(xx_lz4_xxh32(descriptor_start, (size_t)(cursor - descriptor_start)) >> 8U)) {
            return false;
        }
        ++cursor;
        if (content_size > XX_LZ4_MAX_STREAM_SIZE || total > XX_LZ4_MAX_STREAM_SIZE - content_size) {
            return false;
        }
        total += content_size;
        block_checksum = (flags & UINT8_C(0x10)) != 0U;
        content_checksum = (flags & UINT8_C(0x04)) != 0U;

        for (;;) {
            uint32_t stored_size;
            size_t block_size;
            if ((size_t)(end - cursor) < 4U) return false;
            stored_size = xx_data_get_u32(cursor, 4, 0, false);
            cursor += 4U;
            if (stored_size == 0U) break;
            block_size = (size_t)(stored_size & UINT32_C(0x7FFFFFFF));
            if (block_size == 0U || block_size > block_limit || !xx_lz4_take(&cursor, end, block_size)) {
                return false;
            }
            if (ceiling > XX_LZ4_MAX_STREAM_SIZE - (uint64_t)block_limit) {
                return false;
            }
            ceiling += (uint64_t)block_limit;
            if (block_checksum && !xx_lz4_take(&cursor, end, 4U)) {
                return false;
            }
        }
        if (content_checksum && !xx_lz4_take(&cursor, end, 4U)) return false;
        if (frames == UINT64_MAX) return false;
        ++frames;
    }
    if (frames == 0U) return false;
    *uncompressed_size = total;
    *frame_count = frames;
    if (upper_bound) *upper_bound = ceiling;
    if (all_content_sizes_present) *all_content_sizes_present = all_sized;
    if (encoded_size) *encoded_size = (size_t)(cursor - source);
    return true;
}

static bool xx_lz4_scan_device(Abstractformat *self, uint64_t *uncompressed_size, uint64_t *frame_count, int64_t *stream_size, xx_pd_struct *pd)
{
    int64_t total_size;
    int64_t input_size;
    uint8_t *input = NULL;
    bool result = false;
    size_t encoded_size = 0U;

    if (!self || !self->device || self->base_address < 0 || !uncompressed_size || !frame_count || !stream_size || (pd && xx_pd_is_stopped(pd))) {
        return false;
    }
    total_size = xx_io_total_size(self->device);
    if (total_size < self->base_address || total_size - self->base_address < 4 || (uint64_t)(total_size - self->base_address) > XX_LZ4_MAX_STREAM_SIZE ||
        (uint64_t)(total_size - self->base_address) > (uint64_t)SIZE_MAX) {
        return false;
    }
    input_size = total_size - self->base_address;
    input = (uint8_t *)xx_mem_alloc((size_t)input_size);
    if (!input || !xx_lz4_read_exact_at(self->device, self->base_address, input, (size_t)input_size)) {
        goto cleanup;
    }
    result = xx_lz4_scan_frames(input, (size_t)input_size, uncompressed_size, frame_count, NULL, NULL, &encoded_size);
    if (result) *stream_size = (int64_t)encoded_size;

cleanup:
    xx_mem_free(input);
    return result;
}

static bool xx_lz4_write_all(xx_io_device *device, const void *data, size_t size, xx_pd_struct *pd)
{
    size_t done = 0U;
    if (!device || (!data && size != 0U)) return false;
    while (done < size) {
        ssize_t amount;
        if (pd && xx_pd_is_stopped(pd)) return false;
        amount = xx_io_write(device, (const uint8_t *)data + done, size - done);
        if (amount <= 0 || (size_t)amount > size - done) return false;
        done += (size_t)amount;
    }
    return true;
}

static bool xx_lz4_decode_stream(Abstractformat *self, xx_io_device *destination, uint64_t *uncompressed_size, uint64_t *frame_count, int64_t *stream_size,
                                 xx_pd_struct *pd)
{
    int64_t total_size;
    int64_t input_size;
    uint8_t *input = NULL;
    uint8_t *output = NULL;
    uint64_t declared_size;
    uint64_t ceiling = 0U;
    uint64_t frames;
    size_t written = 0U;
    size_t encoded_size = 0U;
    bool all_sized = false;
    bool result = false;

    if (!self || !self->device || self->base_address < 0 || !uncompressed_size || !frame_count || !stream_size || (pd && xx_pd_is_stopped(pd))) {
        return false;
    }
    total_size = xx_io_total_size(self->device);
    if (total_size < self->base_address || total_size - self->base_address < 4 || (uint64_t)(total_size - self->base_address) > XX_LZ4_MAX_STREAM_SIZE ||
        (uint64_t)(total_size - self->base_address) > (uint64_t)SIZE_MAX) {
        return false;
    }
    input_size = total_size - self->base_address;
    input = (uint8_t *)xx_mem_alloc((size_t)input_size);
    if (!input || !xx_lz4_read_exact_at(self->device, self->base_address, input, (size_t)input_size) ||
        !xx_lz4_scan_frames(input, (size_t)input_size, &declared_size, &frames, &ceiling, &all_sized, &encoded_size) || declared_size > (uint64_t)SIZE_MAX) {
        goto cleanup;
    }
    if (all_sized && declared_size != 0U) {
        output = (uint8_t *)xx_mem_alloc((size_t)declared_size);
        if (!output || !xx_lz4_decompress_memory(input, encoded_size, output, (size_t)declared_size, &written) || written != (size_t)declared_size) {
            goto cleanup;
        }
    } else {
        /* One or more frames omit content size. Decode into the block ceiling
         * and take the reported length; this also handles mixed declared and
         * undeclared sizes in concatenated streams. */
        /* A frame with no blocks is a legitimately empty stream, and its
         * ceiling is zero; allocate a byte so the pointer is valid and let the
         * decoder report the zero length. */
        if (ceiling > (uint64_t)SIZE_MAX) goto cleanup;
        output = (uint8_t *)xx_mem_alloc(ceiling == 0U ? 1U : (size_t)ceiling);
        if (!output || !xx_lz4_decompress_frames(input, encoded_size, output, (size_t)ceiling, &written)) {
            goto cleanup;
        }
        declared_size = (uint64_t)written;
    }
    if (destination && !xx_lz4_write_all(destination, output, written, pd)) {
        goto cleanup;
    }
    *uncompressed_size = declared_size;
    *frame_count = frames;
    *stream_size = (int64_t)encoded_size;
    result = true;

cleanup:
    xx_mem_free(output);
    xx_mem_free(input);
    return result;
}

static bool xx_lz4_populate_record(Abstractformat *self, xx_archive_record *record)
{
    const xx_lz4 *archive;
    if (!self || !record || !self->base_info_handled || !self->is_valid || self->format_size < 4) {
        return false;
    }
    archive = (const xx_lz4 *)self;
    xx_archive_record_cleanup(record);
    xx_archive_record_init(record);
    record->header_offset = self->base_address;
    record->header_size = 4;
    /* The decoder consumes the complete framed stream, including its magic. */
    record->data_offset = self->base_address;
    record->compressed_size = self->format_size;
    return xx_archive_record_set_meta_str(record, XX_META_ID_ORIGINAL_NAME, XX_LZ4_PAYLOAD_NAME) &&
           xx_archive_record_set_meta_u64(record, XX_META_ID_UNCOMPRESSED_SIZE, archive->uncompressed_size) &&
           xx_archive_record_set_meta_u64(record, XX_META_ID_COMPRESSED_SIZE, (uint64_t)self->format_size) &&
           xx_archive_record_set_meta_bool(record, XX_META_ID_IS_FOLDER, false) && xx_archive_record_set_meta_bool(record, XX_META_ID_IS_ENCRYPTED, false);
}

void xx_lz4_init(xx_lz4 *archive, xx_io_device *device, int64_t base_address)
{
    if (!archive) return;
    xx_mem_zero(archive, sizeof(*archive));
    xx_format_init(&archive->format, device, base_address);
    archive->format.endian = XX_ENDIAN_LITTLE;
    archive->format.file_type = XX_FILE_TYPE_LZ4;
    archive->format.format_type = XX_TYPE_ARCHIVE;
    archive->format.is_archive = true;
    xx_format_set_mime_type(&archive->format, "application/x-lz4");
    xx_format_set_extension(&archive->format, "lz4");
    archive->format.check_is_valid = xx_lz4_check_is_valid;
    archive->format.handle_base_info = xx_lz4_handle_base_info;
    archive->format.get_format_size = xx_lz4_get_format_size;
    archive->format.get_number_of_archive_records = xx_lz4_get_number_of_archive_records;
    archive->format.create_archive_records_reading = xx_lz4_create_archive_records_reading;
    archive->format.get_current_archive_record = xx_lz4_get_current_archive_record;
    archive->format.unpack_current_archive_record = xx_lz4_unpack_current_archive_record;
    archive->format.archive_record_move_to_next = xx_lz4_archive_record_move_to_next;
    archive->format.free_archive_records_reading = xx_lz4_free_archive_records_reading;
    archive->format.destroy = xx_lz4_vtable_destroy;
    archive->stream_end = -1;
}

xx_lz4 *xx_lz4_create(xx_io_device *device, int64_t base_address)
{
    xx_lz4 *archive = (xx_lz4 *)xx_mem_alloc(sizeof(*archive));
    if (archive) xx_lz4_init(archive, device, base_address);
    return archive;
}

void xx_lz4_destroy(xx_lz4 *archive)
{
    if (!archive) return;
    if (archive->format.close) archive->format.close(&archive->format);
    xx_format_cleanup_extra_parameters(&archive->format);
    archive->number_of_frames = 0U;
    archive->uncompressed_size = 0U;
    archive->stream_end = -1;
}

static void xx_lz4_vtable_destroy(Abstractformat *self)
{
    xx_lz4_destroy((xx_lz4 *)self);
}

void xx_lz4_free(xx_lz4 *archive)
{
    if (!archive) return;
    xx_lz4_destroy(archive);
    xx_mem_free(archive);
}

bool xx_lz4_check_is_valid(Abstractformat *self, xx_pd_struct *pd)
{
    uint64_t uncompressed_size;
    uint64_t frame_count;
    int64_t stream_size;
    return xx_lz4_scan_device(self, &uncompressed_size, &frame_count, &stream_size, pd);
}

bool xx_lz4_handle_base_info(Abstractformat *self, xx_pd_struct *pd)
{
    uint64_t uncompressed_size;
    uint64_t frame_count;
    int64_t stream_size;
    int64_t total_size;
    xx_lz4 *archive;

    if (!self || !xx_lz4_check_is_valid(self, pd) || !xx_lz4_decode_stream(self, NULL, &uncompressed_size, &frame_count, &stream_size, pd)) {
        if (self) {
            archive = (xx_lz4 *)self;
            archive->number_of_frames = 0U;
            archive->uncompressed_size = 0U;
            archive->stream_end = -1;
            self->format_size = -1;
            self->overlay_offset = -1;
            self->overlay_size = 0;
            self->number_of_archive_records = 0U;
            self->is_valid = false;
            self->base_info_handled = false;
        }
        return false;
    }
    total_size = xx_io_total_size(self->device);
    archive = (xx_lz4 *)self;
    archive->number_of_frames = frame_count;
    archive->uncompressed_size = uncompressed_size;
    archive->stream_end = self->base_address + stream_size;
    self->format_size = stream_size;
    self->number_of_archive_records = 1U;
    self->overlay_offset = archive->stream_end < total_size ? archive->stream_end : -1;
    self->overlay_size = archive->stream_end < total_size ? total_size - archive->stream_end : 0;
    self->file_type = XX_FILE_TYPE_LZ4;
    self->format_type = XX_TYPE_ARCHIVE;
    self->is_archive = true;
    self->is_executable = false;
    self->is_crypted = false;
    self->is_valid = true;
    self->base_info_handled = true;
    return true;
}

int64_t xx_lz4_get_format_size(Abstractformat *self, xx_pd_struct *pd)
{
    if (!self || (!self->base_info_handled && !xx_format_handle_base_info(self, pd))) {
        return -1;
    }
    return self->format_size;
}

uint64_t xx_lz4_get_number_of_archive_records(Abstractformat *self, xx_pd_struct *pd)
{
    if (!self || (!self->base_info_handled && !xx_format_handle_base_info(self, pd))) {
        return 0U;
    }
    return 1U;
}

bool xx_lz4_unpack_to_device(xx_lz4 *archive, xx_io_device *destination, xx_pd_struct *pd)
{
    uint64_t uncompressed_size;
    uint64_t frame_count;
    int64_t stream_size;
    if (!archive || !destination || (!archive->format.base_info_handled && !xx_format_handle_base_info(&archive->format, pd)) || !archive->format.is_valid ||
        !xx_lz4_decode_stream(&archive->format, destination, &uncompressed_size, &frame_count, &stream_size, pd)) {
        return false;
    }
    return stream_size == archive->format.format_size && frame_count == archive->number_of_frames && uncompressed_size == archive->uncompressed_size;
}

xx_archive_record_state *xx_lz4_create_archive_records_reading(Abstractformat *self, const xx_list_s *options, xx_pd_struct *pd)
{
    xx_archive_record_state *state;
    if (!self || !self->device || (!self->base_info_handled && !xx_format_handle_base_info(self, pd)) || !self->is_valid) {
        return NULL;
    }
    state = (xx_archive_record_state *)xx_mem_alloc(sizeof(*state));
    if (!state) return NULL;
    xx_archive_record_state_init(state, self);
    if (!xx_format_append_options(&state->options, options) || !xx_lz4_populate_record(self, &state->current_record)) {
        xx_archive_record_state_free(state);
        return NULL;
    }
    state->has_record = true;
    state->current_index = 0;
    state->total_records = 1;
    return state;
}

const xx_archive_record *xx_lz4_get_current_archive_record(Abstractformat *self, xx_archive_record_state *state)
{
    return self && state && state->format == self && state->has_record ? &state->current_record : NULL;
}

bool xx_lz4_archive_record_move_to_next(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    if (!self || !state || state->format != self || !state->has_record || (pd && xx_pd_is_stopped(pd))) {
        return false;
    }
    xx_archive_record_cleanup(&state->current_record);
    xx_archive_record_init(&state->current_record);
    state->has_record = false;
    return false;
}

bool xx_lz4_unpack_current_archive_record(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    const xx_var *path_value;
    const char *base_path = NULL;
    char *owned_path = NULL;
    char *destination_path;
    bool result;
    bool created = false;
    xx_lz4 *archive = (xx_lz4 *)self;

    if (!self || !state || state->format != self || !state->has_record || (pd && xx_pd_is_stopped(pd))) {
        return false;
    }
    path_value = xx_format_find_option(&state->options, XX_META_ID_OPT_UNPACK_PATH);
    if (!path_value) {
        uint64_t size;
        uint64_t frames;
        int64_t compressed_size;
        return xx_lz4_decode_stream(self, NULL, &size, &frames, &compressed_size, pd) && compressed_size == self->format_size;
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
    if (base_path[0] != '\0' && base_path[xx_str_len(base_path) - 1U] != '/' && base_path[xx_str_len(base_path) - 1U] != '\\') {
        destination_path = xx_str_concat3(base_path, "/", XX_LZ4_PAYLOAD_NAME);
    } else {
        destination_path = xx_str_concat(base_path, XX_LZ4_PAYLOAD_NAME);
    }
    if (owned_path) xx_str_free(owned_path);
    if (!destination_path || !xx_store_create_dirs_a(destination_path, false)) {
        if (destination_path) xx_str_free(destination_path);
        return false;
    }
    {
        xx_io_device *output = xx_io_file_open(destination_path, "wb");
        created = output != NULL;
        result = output && xx_lz4_unpack_to_device(archive, output, pd);
        if (output && xx_io_close(output) != 0) result = false;
    }
    if (!result && created) xx_rt_remove(destination_path);
    xx_str_free(destination_path);
    return result;
}

void xx_lz4_free_archive_records_reading(Abstractformat *self, xx_archive_record_state *state)
{
    (void)self;
    xx_archive_record_state_free(state);
}

uint64_t xx_lz4_get_number_of_frames(const xx_lz4 *archive)
{
    return archive ? archive->number_of_frames : 0U;
}

uint64_t xx_lz4_get_uncompressed_size(const xx_lz4 *archive)
{
    return archive ? archive->uncompressed_size : 0U;
}

int64_t xx_lz4_get_stream_end(const xx_lz4 *archive)
{
    return archive ? archive->stream_end : -1;
}

bool xx_lz4_exceeds_stream_limit(xx_io_device *device, int64_t base_address, uint64_t *limit)
{
    int64_t total;
    int64_t position;
    uint64_t sizes = 0U;
    uint64_t ceiling = 0U;
    bool frames = false;

    if (limit) *limit = XX_LZ4_MAX_STREAM_SIZE;
    if (!device || base_address < 0) return false;
    total = xx_io_total_size(device);
    if (total < base_address || total - base_address < 4) return false;
    for (position = base_address; position < total;) {
        uint8_t head[15];
        size_t have = total - position < (int64_t)sizeof(head) ? (size_t)(total - position) : sizeof(head);
        size_t descriptor_size;
        size_t block_limit;
        uint32_t magic;
        uint8_t flags;

        if (have < 4U || !xx_lz4_read_exact_at(device, position, head, have)) return false;
        magic = xx_data_get_u32(head, 4, 0, false);
        if ((magic & UINT32_C(0xFFFFFFF0)) == XX_LZ4_SKIP_MAGIC) {
            if (have < 8U) return false;
            position += 8 + (int64_t)xx_data_get_u32(head + 4, 4, 0, false);
            if (position > total) return false;
            continue;
        }
        if (magic != XX_LZ4_FRAME_MAGIC || have < 7U) return false;
        flags = head[4];
        if ((flags >> 6U) != 1U || (flags & UINT8_C(0x02)) != 0U || (flags & UINT8_C(0x01)) != 0U || (head[5] & UINT8_C(0x8F)) != 0U ||
            !xx_lz4_block_limit(head[5], &block_limit)) {
            return false;
        }
        descriptor_size = (flags & UINT8_C(0x08)) != 0U ? 10U : 2U;
        if (have < 5U + descriptor_size || head[4U + descriptor_size] != (uint8_t)(xx_lz4_xxh32(head + 4, descriptor_size) >> 8U)) return false;
        if (descriptor_size == 10U) {
            uint64_t content_size = xx_data_get_u64(head + 6, 8, 0, false);
            sizes = sizes > UINT64_MAX - content_size ? UINT64_MAX : sizes + content_size;
        }
        position += (int64_t)(5U + descriptor_size);
        for (;;) {
            uint8_t word[4];
            uint32_t stored_size;
            uint64_t block_size;
            if (total - position < 4 || !xx_lz4_read_exact_at(device, position, word, sizeof(word))) return false;
            stored_size = xx_data_get_u32(word, 4, 0, false);
            position += 4;
            if (stored_size == 0U) break;
            block_size = stored_size & UINT32_C(0x7FFFFFFF);
            if (block_size == 0U || block_size > block_limit || (uint64_t)(total - position) < block_size) return false;
            position += (int64_t)block_size;
            if ((flags & UINT8_C(0x10)) != 0U) {
                if (total - position < 4) return false;
                position += 4;
            }
            /* The scanner's bound: every block decodes to at most its limit. */
            if (ceiling <= XX_LZ4_MAX_STREAM_SIZE) ceiling += block_limit;
        }
        if ((flags & UINT8_C(0x04)) != 0U) {
            if (total - position < 4) return false;
            position += 4;
        }
        frames = true;
    }
    return frames && (sizes > XX_LZ4_MAX_STREAM_SIZE || ceiling > XX_LZ4_MAX_STREAM_SIZE || (uint64_t)(total - base_address) > XX_LZ4_MAX_STREAM_SIZE);
}
