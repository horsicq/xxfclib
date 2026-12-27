/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

#include "xxfclib/global/xx_global.h"
#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/algo/lzma_alone/xx_lzma_alone.h"

#include "xxfclib/algo/lzma/xx_lzma.h"
#include "../lzma/xx_lzma_internal.h"

#include <limits.h>
#include <string.h>
#include "xxfclib/data/xx_data.h"

typedef struct xx_lzma_alone_counter_s {
    xx_io_device *destination;
    size_t io_capacity;
    uint64_t written;
    bool failed;
} xx_lzma_alone_counter;

static bool xx_lzma_alone_read_exact_at(xx_io_device *device, int64_t offset, void *buffer, size_t size, size_t io_capacity)
{
    size_t done = 0U;
    if (!device || (!buffer && size != 0U) || offset < 0 || xx_io_seek64(device, offset, SEEK_SET) != 0) {
        return false;
    }
    while (done < size) {
        size_t request = size - done;
        if (request > io_capacity) request = io_capacity;
        ssize_t amount = xx_io_read(device, (uint8_t *)buffer + done, request);
        if (amount <= 0 || (size_t)amount > request) return false;
        done += (size_t)amount;
    }
    return true;
}

bool xx_lzma_alone_has_header(const uint8_t *data, size_t size)
{
    uint64_t declared_size;
    lzma_props properties;
    if (!data || size < XX_LZMA_ALONE_HEADER_SIZE || !lzma_parse_props(data, XX_LZMA_PROPS_SIZE, &properties)) {
        return false;
    }
    declared_size = xx_data_get_u64(data + 5U, 8, 0, false);
    return declared_size == UINT64_MAX || declared_size <= (uint64_t)INT64_MAX;
}

static ssize_t xx_lzma_alone_counter_write(xx_io_device *device, const void *data, size_t size)
{
    xx_lzma_alone_counter *counter = device ? (xx_lzma_alone_counter *)device->priv : NULL;
    size_t done = 0U;
    if (!counter || (!data && size != 0U)) {
        if (counter) counter->failed = true;
        return -1;
    }
    while (done < size) {
        size_t request = size - done;
        ssize_t amount;
        if (request > counter->io_capacity) request = counter->io_capacity;
        amount = xx_io_write(counter->destination, (const uint8_t *)data + done, request);
        if (amount <= 0 || (size_t)amount > request) {
            counter->failed = true;
            return -1;
        }
        done += (size_t)amount;
    }
    counter->written += (uint64_t)size;
    return (ssize_t)size;
}

bool xx_lzma_alone_decode_device(xx_io_device *source, int64_t source_offset, int64_t source_size, xx_io_device *destination, int64_t *output_size, xx_pd_struct *pd)
{
    return xx_lzma_alone_decode_device_ex(source, source_offset, source_size, destination, output_size, NULL, pd);
}

bool xx_lzma_alone_decode_device_ex(xx_io_device *source, int64_t source_offset, int64_t source_size, xx_io_device *destination, int64_t *output_size, bool *cut,
                                    xx_pd_struct *pd)
{
    const size_t io_capacity = xx_get_file_buffer_size();
    uint8_t header[XX_LZMA_ALONE_HEADER_SIZE];
    uint64_t declared_size;
    int64_t total_size;
    int64_t compressed_offset;
    int64_t compressed_size;
    xx_lzma_alone_counter counter;
    xx_io_device sink;
    lzma_props properties;
    lzma_range_dec range;
    bool decoded;

    if (output_size) *output_size = -1;
    if (cut) *cut = false;
    if (!source || !destination || source_offset < 0 || source_size < (int64_t)XX_LZMA_ALONE_HEADER_SIZE + 5 || (pd && xx_pd_is_stopped(pd))) {
        return false;
    }
    total_size = xx_io_total_size(source);
    if (total_size < source_offset || source_size > total_size - source_offset ||
        !xx_lzma_alone_read_exact_at(source, source_offset, header, sizeof(header), io_capacity) || !xx_lzma_alone_has_header(header, sizeof(header))) {
        return false;
    }
    declared_size = xx_data_get_u64(header + 5U, 8, 0, false);
    compressed_offset = source_offset + (int64_t)sizeof(header);
    compressed_size = source_size - (int64_t)sizeof(header);
    xx_rt_memset(&counter, 0, sizeof(counter));
    counter.destination = destination;
    counter.io_capacity = io_capacity;
    xx_rt_memset(&sink, 0, sizeof(sink));
    sink.write = xx_lzma_alone_counter_write;
    sink.priv = &counter;
    /* xx_lzma_unpack_device, with the range decoder at hand, which tells an
     * input that ends inside the stream (a cut file) from damaged data. */
    if (compressed_size <= 0 || !lzma_parse_props(header, XX_LZMA_PROPS_SIZE, &properties) || xx_io_seek64(source, compressed_offset, SEEK_SET) != 0 ||
        !lzma_rd_init(&range, source, NULL, 0, compressed_size)) {
        return false;
    }
    decoded = xx_lzma_decompress_stream_strict(&range, &properties, declared_size == UINT64_MAX ? -1 : (int64_t)declared_size, &sink, NULL, 0, NULL, pd);
    if (!decoded && cut && range.eof && !counter.failed && !(pd && xx_pd_is_stopped(pd))) *cut = true;
    lzma_rd_free(&range);
    if (!decoded) return false;
    if (output_size) *output_size = (int64_t)counter.written;
    return true;
}
