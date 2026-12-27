/* Copyright (c) 2026 hors<horsicq@gmail.com>
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all
 * copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 * SOFTWARE.
 */

/* Native Zstandard framing, raw-block encoding, and decompression. */

#include "xxfclib/global/xx_global.h"
#include "xxfclib/algo/zstd/xx_zstd.h"
#include "xxfclib/algo/crc/xx_crc.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/rt/xx_rt.h"
#include "xx_zstd_dec.h"

#include <limits.h>
#include <stddef.h>
#include <stdint.h>

#define XX_ZSTD_RAW_BLOCK_MAX (128U * 1024U)
#define XX_ZSTD_BLOCK_HEADER_SIZE 3U
#define XX_ZSTD_FRAME_HEADER_MAX 14U

bool xx_zstd_is_available(void)
{
    return true;
}

/* Up to one block the frame is a single segment, whose window is its content.
 * Larger content names the 128 KiB window that raw blocks need: streaming
 * decoders keep a window of history and refuse one above 128 MiB. */
static size_t xx_zstd_put_frame_header(uint8_t output[XX_ZSTD_FRAME_HEADER_MAX], uint64_t content_size)
{
    const bool single_segment = content_size <= XX_ZSTD_RAW_BLOCK_MAX;
    uint64_t stored_size = content_size;
    unsigned size_flag;
    unsigned size_bytes;
    size_t position = 0U;

    if (content_size < 256U) {
        size_flag = 0U;
        size_bytes = 1U;
    } else if (content_size < 65792U) {
        size_flag = 1U;
        size_bytes = 2U;
        stored_size -= 256U;
    } else if (content_size <= UINT32_MAX) {
        size_flag = 2U;
        size_bytes = 4U;
    } else {
        size_flag = 3U;
        size_bytes = 8U;
    }
    output[position++] = UINT8_C(0x28);
    output[position++] = UINT8_C(0xB5);
    output[position++] = UINT8_C(0x2F);
    output[position++] = UINT8_C(0xFD);
    output[position++] = (uint8_t)((size_flag << 6) | (single_segment ? 0x20U : 0U));
    if (!single_segment) output[position++] = UINT8_C(0x38);
    for (unsigned index = 0; index < size_bytes; ++index) output[position++] = (uint8_t)(stored_size >> (index * 8U));
    return position;
}

static void xx_zstd_put_raw_block_header(uint8_t output[XX_ZSTD_BLOCK_HEADER_SIZE], size_t block_size, bool last)
{
    const uint32_t header = ((uint32_t)block_size << 3) | (last ? 1U : 0U);
    output[0] = (uint8_t)header;
    output[1] = (uint8_t)(header >> 8);
    output[2] = (uint8_t)(header >> 16);
}

size_t xx_zstd_compress_bound(size_t source_size)
{
    uint8_t frame_header[XX_ZSTD_FRAME_HEADER_MAX];
    size_t blocks = source_size == 0U ? 1U : source_size / XX_ZSTD_RAW_BLOCK_MAX + (source_size % XX_ZSTD_RAW_BLOCK_MAX != 0U);
    size_t headers = xx_zstd_put_frame_header(frame_header, source_size) + blocks * XX_ZSTD_BLOCK_HEADER_SIZE;
    if (source_size > SIZE_MAX - headers) return 0U;
    return source_size + headers;
}

static bool xx_zstd_read_exact(xx_io_device *device, void *buffer, size_t size, size_t io_capacity)
{
    uint8_t *bytes = (uint8_t *)buffer;
    size_t done = 0;
    while (done < size) {
        size_t request = size - done;
        ssize_t amount;
        if (request > io_capacity) request = io_capacity;
        amount = xx_io_read(device, bytes + done, request);
        if (amount <= 0 || (size_t)amount > request) {
            return false;
        }
        done += (size_t)amount;
    }
    return true;
}

static bool xx_zstd_write_exact(xx_io_device *device, const void *buffer, size_t size, xx_pd_struct *progress, size_t io_capacity)
{
    const uint8_t *bytes = (const uint8_t *)buffer;
    size_t done = 0;

    if (!device || (!buffer && size != 0U)) {
        return false;
    }
    while (done < size) {
        size_t chunk = size - done;
        ssize_t amount;
        if (chunk > io_capacity) {
            chunk = io_capacity;
        }
        if (progress && xx_pd_is_stopped(progress)) {
            return false;
        }
        amount = xx_io_write(device, bytes + done, chunk);
        if (amount <= 0 || (size_t)amount > chunk) {
            return false;
        }
        done += (size_t)amount;
    }
    return true;
}

bool xx_zstd_compress_memory(const void *source, size_t source_size, void *destination, size_t destination_capacity, size_t *out_written, int level)
{
    const uint8_t *input = (const uint8_t *)source;
    uint8_t *output = (uint8_t *)destination;
    size_t required;
    size_t input_position = 0U;
    size_t output_position;

    (void)level;
    if (out_written) *out_written = 0U;
    if (!out_written || (!input && source_size != 0U) || !output || (required = xx_zstd_compress_bound(source_size)) == 0U || destination_capacity < required)
        return false;

    output_position = xx_zstd_put_frame_header(output, source_size);
    do {
        size_t block_size = source_size - input_position;
        if (block_size > XX_ZSTD_RAW_BLOCK_MAX) block_size = XX_ZSTD_RAW_BLOCK_MAX;
        xx_zstd_put_raw_block_header(output + output_position, block_size, input_position + block_size == source_size);
        output_position += XX_ZSTD_BLOCK_HEADER_SIZE;
        if (block_size) xx_rt_memcpy(output + output_position, input + input_position, block_size);
        output_position += block_size;
        input_position += block_size;
    } while (input_position < source_size);
    *out_written = output_position;
    return true;
}

bool xx_zstd_decompress_memory(const void *source, size_t source_size, void *destination, size_t destination_size, size_t *out_written)
{
    return xx_zstd_decode_frames(source, source_size, destination, destination_size, out_written);
}

bool xx_zstd_decompress_memory_ex(const void *source, size_t source_size, void *destination, size_t destination_size, size_t *out_written,
                                  xx_zstd_decode_status *status)
{
    return xx_zstd_decode_frames_ex(source, source_size, destination, destination_size, out_written, status);
}

bool xx_zstd_decompress_memory_bounded(const void *source, size_t source_size, void *destination, size_t destination_capacity, size_t *out_written)
{
    return xx_zstd_decompress_memory_bounded_ex(source, source_size, destination, destination_capacity, out_written, NULL);
}

bool xx_zstd_decompress_memory_bounded_ex(const void *source, size_t source_size, void *destination, size_t destination_capacity, size_t *out_written,
                                          bool *needs_more_output)
{
    return xx_zstd_decode_frames_bounded_retry(source, source_size, destination, destination_capacity, out_written, needs_more_output);
}

static bool xx_zstd_pack_device_internal(xx_io_device *source, int64_t source_offset, int64_t uncompressed_size, xx_io_device *destination, xx_pd_struct *progress,
                                         int64_t *out_compressed_size, uint32_t *out_crc32)
{
    const size_t io_capacity = xx_get_file_buffer_size();
    uint8_t frame_header[XX_ZSTD_FRAME_HEADER_MAX];
    uint8_t *block = NULL; /* A block header and its content. */
    size_t block_size;
    uint64_t remaining;
    uint64_t compressed_size;
    uint32_t crc32 = 0;
    int progress_level = -1;
    bool success = false;

    if (out_compressed_size) {
        *out_compressed_size = 0;
    }
    if (out_crc32) {
        *out_crc32 = 0;
    }
    if (!source || !destination || source == destination || source_offset < 0 || uncompressed_size < 0 || (progress && xx_pd_is_stopped(progress))) {
        return false;
    }

    remaining = (uint64_t)uncompressed_size;
    block_size = remaining < XX_ZSTD_RAW_BLOCK_MAX ? (size_t)remaining : XX_ZSTD_RAW_BLOCK_MAX;
    block = (uint8_t *)xx_mem_alloc(XX_ZSTD_BLOCK_HEADER_SIZE + block_size);
    if (!block) {
        return false;
    }
    if (progress) {
        progress_level = xx_pd_enter_level(progress, remaining, "Compressing Zstandard data");
    }
    compressed_size = xx_zstd_put_frame_header(frame_header, remaining);
    if (xx_io_seek64(source, source_offset, SEEK_SET) != 0 || !xx_zstd_write_exact(destination, frame_header, (size_t)compressed_size, progress, io_capacity)) {
        goto cleanup;
    }
    do {
        if (block_size > remaining) block_size = (size_t)remaining;
        if ((progress && xx_pd_is_stopped(progress)) || !xx_zstd_read_exact(source, block + XX_ZSTD_BLOCK_HEADER_SIZE, block_size, io_capacity)) {
            goto cleanup;
        }
        remaining -= block_size;
        crc32 = xx_crc32_calc(crc32, block + XX_ZSTD_BLOCK_HEADER_SIZE, block_size);
        xx_zstd_put_raw_block_header(block, block_size, remaining == 0U);
        if (!xx_zstd_write_exact(destination, block, XX_ZSTD_BLOCK_HEADER_SIZE + block_size, progress, io_capacity)) {
            goto cleanup;
        }
        compressed_size += XX_ZSTD_BLOCK_HEADER_SIZE + block_size;
        if (progress && progress_level >= 0) {
            xx_pd_set_current(progress, progress_level, (uint64_t)uncompressed_size - remaining);
        }
    } while (remaining > 0U);
    if (compressed_size > (uint64_t)INT64_MAX) {
        goto cleanup;
    }

    if (out_compressed_size) {
        *out_compressed_size = (int64_t)compressed_size;
    }
    if (out_crc32) {
        *out_crc32 = crc32;
    }
    success = true;

cleanup:
    if (progress && progress_level >= 0) {
        xx_pd_leave_level(progress, progress_level);
    }
    xx_mem_free(block);
    return success;
}

bool xx_zstd_pack_device(xx_io_device *source, int64_t source_offset, int64_t uncompressed_size, xx_io_device *destination, int level, xx_pd_struct *progress)
{
    (void)level;
    return xx_zstd_pack_device_internal(source, source_offset, uncompressed_size, destination, progress, NULL, NULL);
}

bool xx_zstd_pack_source(xx_io_device *source, const char *source_path, int64_t *out_uncompressed_size, int64_t *out_compressed_size, uint32_t *out_crc32,
                         xx_io_device *destination, int level, xx_pd_struct *progress)
{
    xx_io_device *owned_source = NULL;
    xx_io_device *actual_source = source;
    int64_t uncompressed_size;
    int64_t compressed_size = 0;
    uint32_t crc32 = 0;
    bool success = false;

    (void)level;
    if (out_uncompressed_size) {
        *out_uncompressed_size = 0;
    }
    if (out_compressed_size) {
        *out_compressed_size = 0;
    }
    if (out_crc32) {
        *out_crc32 = 0;
    }
    if (!out_uncompressed_size || !out_compressed_size || !out_crc32 || !destination || (!source && !source_path)) {
        return false;
    }

    if (!actual_source) {
        owned_source = xx_io_file_open(source_path, "rb");
        actual_source = owned_source;
        if (!actual_source) {
            return false;
        }
    }
    uncompressed_size = xx_io_size(actual_source);
    if (uncompressed_size < 0) {
        goto cleanup;
    }

    success = xx_zstd_pack_device_internal(actual_source, 0, uncompressed_size, destination, progress, &compressed_size, &crc32);
    if (!success) {
        goto cleanup;
    }

    *out_uncompressed_size = uncompressed_size;
    *out_compressed_size = compressed_size;
    *out_crc32 = crc32;

cleanup:
    if (owned_source) {
        xx_io_close(owned_source);
    }
    return success;
}

bool xx_zstd_unpack_device_to_device(xx_io_device *source, int64_t source_offset, int64_t compressed_size, xx_io_device *destination, uint64_t uncompressed_size,
                                     xx_pd_struct *progress)
{
    const size_t io_capacity = xx_get_file_buffer_size();
    if (!source || !destination || source_offset < 0 || compressed_size < 0 || (uint64_t)compressed_size > (uint64_t)SIZE_MAX || uncompressed_size > (uint64_t)SIZE_MAX) {
        return false;
    }
    if (progress && xx_pd_is_stopped(progress)) {
        return false;
    }

    size_t input_size = (size_t)compressed_size;
    size_t output_size = (size_t)uncompressed_size;
    uint8_t *input = (uint8_t *)xx_mem_alloc(input_size ? input_size : 1);
    uint8_t *output = (uint8_t *)xx_mem_alloc(output_size ? output_size : 1);
    if (!input || !output) {
        xx_mem_free(input);
        xx_mem_free(output);
        return false;
    }

    bool success = xx_io_seek64(source, source_offset, SEEK_SET) == 0 && xx_zstd_read_exact(source, input, input_size, io_capacity);
    if (success) {
        size_t result = 0;
        success = xx_zstd_decompress_memory(input, input_size, output, output_size, &result) && result == output_size;
    }
    if (success && output_size > 0) {
        success = xx_zstd_write_exact(destination, output, output_size, progress, io_capacity);
    }

    xx_mem_free(input);
    xx_mem_free(output);
    return success;
}

typedef struct xx_zstd_device_stream {
    xx_io_device *source;
    int64_t position;   /* Source offset of the next unread byte. */
    uint64_t remaining; /* Compressed bytes not yet read or skipped. */
    xx_io_device *destination;
    xx_pd_struct *progress;
    size_t io_capacity;
} xx_zstd_device_stream;

static ptrdiff_t xx_zstd_device_stream_read(void *opaque, void *buffer, size_t size)
{
    xx_zstd_device_stream *stream = (xx_zstd_device_stream *)opaque;
    ssize_t amount;
    if ((uint64_t)size > stream->remaining) size = (size_t)stream->remaining;
    if (size == 0U) return 0;
    if ((stream->progress && xx_pd_is_stopped(stream->progress)) || xx_io_seek64(stream->source, stream->position, SEEK_SET) != 0) return -1;
    amount = xx_io_read(stream->source, buffer, size);
    /* The range lies inside the source: running short is a read failure. */
    if (amount <= 0 || (size_t)amount > size) return -1;
    stream->position += (int64_t)amount;
    stream->remaining -= (uint64_t)amount;
    return (ptrdiff_t)amount;
}

static bool xx_zstd_device_stream_skip(void *opaque, uint64_t size)
{
    xx_zstd_device_stream *stream = (xx_zstd_device_stream *)opaque;
    if (size > stream->remaining) return false;
    stream->position += (int64_t)size;
    stream->remaining -= size;
    return true;
}

static bool xx_zstd_device_stream_write(void *opaque, const void *data, size_t size)
{
    xx_zstd_device_stream *stream = (xx_zstd_device_stream *)opaque;
    if (stream->progress && xx_pd_is_stopped(stream->progress)) return false;
    return xx_zstd_write_exact(stream->destination, data, size, stream->progress, stream->io_capacity);
}

static bool xx_zstd_unpack_device_stream(xx_io_device *source, int64_t source_offset, int64_t compressed_size, xx_io_device *destination, uint64_t size_limit,
                                         uint64_t window_limit, bool first_frame, uint64_t *out_written, xx_pd_struct *progress)
{
    xx_zstd_device_stream stream;
    xx_zstd_stream_io io;
    int64_t saved;
    bool success;

    if (!source || !destination || source == destination || source_offset < 0 || compressed_size < 0 || source_offset > INT64_MAX - compressed_size ||
        (progress && xx_pd_is_stopped(progress))) {
        return false;
    }
    saved = xx_io_tell(source);
    stream.source = source;
    stream.position = source_offset;
    stream.remaining = (uint64_t)compressed_size;
    stream.destination = destination;
    stream.progress = progress;
    stream.io_capacity = xx_get_file_buffer_size();
    if (stream.io_capacity == 0U) stream.io_capacity = 65536U;
    io.read = xx_zstd_device_stream_read;
    io.skip = xx_zstd_device_stream_skip;
    io.write = xx_zstd_device_stream_write;
    io.opaque = &stream;
    success = xx_zstd_decode_stream(&io, window_limit ? window_limit : XX_ZSTD_STREAM_WINDOW_LIMIT_DEFAULT, size_limit, first_frame, out_written);
    /* Leave the source where the caller had it, as ZIP's XZ range reader does. */
    if (saved >= 0 && xx_io_seek64(source, saved, SEEK_SET) != 0) success = false;
    return success && !(progress && xx_pd_is_stopped(progress));
}

bool xx_zstd_unpack_device_streaming(xx_io_device *source, int64_t source_offset, int64_t compressed_size, xx_io_device *destination, uint64_t expected_size,
                                     uint64_t window_limit, xx_pd_struct *progress)
{
    return xx_zstd_unpack_device_stream(source, source_offset, compressed_size, destination, expected_size, window_limit, false, NULL, progress);
}

bool xx_zstd_unpack_first_frame(xx_io_device *source, int64_t source_offset, int64_t available_size, xx_io_device *destination, uint64_t output_limit,
                                uint64_t *out_written, xx_pd_struct *progress)
{
    if (out_written) *out_written = 0;
    return xx_zstd_unpack_device_stream(source, source_offset, available_size, destination, output_limit, 0, true, out_written, progress);
}

bool xx_zstd_unpack_device_to_file(xx_io_device *source, int64_t source_offset, int64_t compressed_size, const char *destination_path, uint64_t uncompressed_size,
                                   xx_pd_struct *progress)
{
    if (!destination_path) {
        return false;
    }
    xx_io_device *destination = xx_io_file_open(destination_path, "wb");
    if (!destination) {
        return false;
    }
    bool success = xx_zstd_unpack_device_to_device(source, source_offset, compressed_size, destination, uncompressed_size, progress);
    if (xx_io_close(destination) != 0) success = false;
    if (!success) {
        xx_io_file_remove_a(destination_path);
    }
    return success;
}
