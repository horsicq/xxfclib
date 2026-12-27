/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Native implementation of the documented Unix compress transport.  Codes are
 * LSB-first and are organized in eight-code groups; a width transition or a
 * CLEAR code discards the remainder of the current group before continuing.
 * The stream has no end mark: it ends where no whole code is left, which may
 * also be inside such a remainder.
 */

#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/algo/compress/xx_compress.h"

#include "xxfclib/io/xx_io.h"
#include "xxfclib/global/xx_global.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>

#define XX_COMPRESS_MIN_BITS 9U
#define XX_COMPRESS_MAX_BITS 16U
#define XX_COMPRESS_CLEAR 256U
#define XX_COMPRESS_FIRST 257U
#define XX_COMPRESS_STOP_CHECK 0x0fffU /* codes between two looks at the stop flag */

typedef struct xx_compress_reader_s {
    xx_io_device *device;
    int64_t remaining;
    uint8_t *input;
    size_t capacity;
    size_t input_used;
    size_t input_position;
    uint32_t bits;
    unsigned bit_count;
    unsigned group_codes; /* codes read of the current group of eight */
} xx_compress_reader;

typedef struct xx_compress_writer_s {
    xx_io_device *device; /* NULL: the codes are checked, no text is made */
    uint8_t *output;
    size_t capacity;
    size_t output_used;
    int64_t output_size;
} xx_compress_writer;

typedef struct xx_compress_decoder_s {
    xx_compress_reader reader;
    xx_compress_writer writer;
    uint16_t *prefix;
    uint8_t *suffix;
    uint8_t *stack;
    unsigned maximum_bits;
    bool block_mode;
    bool bad_code; /* the last pass met a code that is not in the table */
    xx_pd_struct *pd;
} xx_compress_decoder;

static bool xx_compress_read_exact(xx_io_device *device, void *buffer, size_t size, size_t capacity)
{
    size_t done = 0U;
    if (!device || (!buffer && size != 0U)) return false;
    while (done < size) {
        size_t request = size - done;
        ssize_t amount;
        if (request > capacity) request = capacity;
        amount = xx_io_read(device, (uint8_t *)buffer + done, request);
        if (amount <= 0 || (size_t)amount > request) return false;
        done += (size_t)amount;
    }
    return true;
}

bool xx_compress_has_header(const uint8_t *data, size_t size)
{
    unsigned maximum_bits;
    if (!data || size < 3U || data[0] != XX_COMPRESS_MAGIC0 || data[1] != XX_COMPRESS_MAGIC1 || (data[2] & UINT8_C(0x60)) != 0U) {
        return false;
    }
    maximum_bits = data[2] & UINT8_C(0x1f);
    return maximum_bits >= XX_COMPRESS_MIN_BITS && maximum_bits <= XX_COMPRESS_MAX_BITS;
}

/* 1 = code, 0 = fewer than @p width bits left (end of the stream), -1 = device error. */
static int xx_compress_read_code(xx_compress_reader *reader, unsigned width, uint32_t *code)
{
    while (reader->bit_count < width) {
        if (reader->input_position == reader->input_used) {
            size_t wanted = reader->remaining > (int64_t)reader->capacity ? reader->capacity : (size_t)reader->remaining;
            ssize_t amount;
            if (wanted == 0U) return 0;
            amount = xx_io_read(reader->device, reader->input, wanted);
            if (amount <= 0 || (size_t)amount > wanted) return -1;
            reader->input_used = (size_t)amount;
            reader->input_position = 0U;
            reader->remaining -= amount;
        }
        reader->bits |= (uint32_t)reader->input[reader->input_position++] << reader->bit_count;
        reader->bit_count += 8U;
    }
    *code = reader->bits & ((UINT32_C(1) << width) - 1U);
    reader->bits >>= width;
    reader->bit_count -= width;
    reader->group_codes = (reader->group_codes + 1U) & 7U;
    return 1;
}

/* Skips the unused rest of a group of eight codes.  Same results as above. */
static int xx_compress_skip_group(xx_compress_reader *reader, unsigned width)
{
    int status = 1;
    uint32_t unused;
    while (status == 1 && reader->group_codes != 0U) status = xx_compress_read_code(reader, width, &unused);
    return status;
}

static bool xx_compress_flush(xx_compress_writer *writer, xx_pd_struct *pd)
{
    size_t done = 0U;
    if (pd && xx_pd_is_stopped(pd)) return false;
    while (writer->device && done < writer->output_used) {
        ssize_t amount = xx_io_write(writer->device, writer->output + done, writer->output_used - done);
        if (amount <= 0 || (size_t)amount > writer->output_used - done) {
            return false;
        }
        done += (size_t)amount;
    }
    writer->output_used = 0U;
    return true;
}

/* Emits stack[0..count) in reverse order. */
static bool xx_compress_emit(xx_compress_writer *writer, const uint8_t *stack, size_t count, xx_pd_struct *pd)
{
    if ((uint64_t)count > (uint64_t)(INT64_MAX - writer->output_size)) return false;
    writer->output_size += (int64_t)count;
    while (count != 0U) {
        size_t room = writer->capacity - writer->output_used;
        size_t take = count < room ? count : room;
        uint8_t *output = writer->output + writer->output_used;
        size_t index;
        for (index = 0U; index < take; ++index) output[index] = stack[--count];
        writer->output_used += take;
        if (writer->output_used == writer->capacity && !xx_compress_flush(writer, pd)) return false;
    }
    return true;
}

/* Decodes the codes that follow the header.  Their width grows up to @p maximum_width bits. */
static bool xx_compress_decode_codes(xx_compress_decoder *decoder, unsigned maximum_width)
{
    xx_compress_reader *reader = &decoder->reader;
    uint16_t *prefix = decoder->prefix;
    uint8_t *suffix = decoder->suffix;
    uint8_t *stack = decoder->stack;
    const uint32_t maximum_codes = UINT32_C(1) << decoder->maximum_bits;
    const uint32_t first_code = decoder->block_mode ? XX_COMPRESS_FIRST : 256U;
    uint32_t next_code = first_code;
    uint32_t old_code = 0U;
    uint32_t code;
    uint32_t counter = 0U;
    uint8_t final_byte = 0U;
    unsigned width = XX_COMPRESS_MIN_BITS;
    bool have_old = false;
    int status;

    while ((status = xx_compress_read_code(reader, width, &code)) == 1) {
        uint32_t input_code = code;
        size_t stack_size = 0U;
        if ((++counter & XX_COMPRESS_STOP_CHECK) == 0U && decoder->pd && xx_pd_is_stopped(decoder->pd)) return false;

        if (decoder->block_mode && code == XX_COMPRESS_CLEAR) {
            status = xx_compress_skip_group(reader, width);
            if (status != 1) break;
            width = XX_COMPRESS_MIN_BITS;
            next_code = first_code;
            have_old = false;
            continue;
        }
        if (!have_old) {
            if (code >= 256U) goto bad_code;
        } else if (code >= next_code) {
            /* Only the string that this code completes may be used before it is in the table.  A full table gets no more strings, but the
             * 10-bit codes of a 9-bit limit can still name the one behind it. */
            if (code != next_code || code >= maximum_codes) goto bad_code;
            stack[stack_size++] = final_byte;
            code = old_code;
        }
        /* Nothing limits a pass without a destination, and the text can be 200 times as long as the stream: check only the codes. */
        if (decoder->writer.device) {
            /* The prefix of a string always has a lower code than the string, so this ends before the stack is full. */
            while (code >= 256U) {
                stack[stack_size++] = suffix[code];
                code = prefix[code];
            }
            final_byte = (uint8_t)code;
            stack[stack_size++] = final_byte;
            if (!xx_compress_emit(&decoder->writer, stack, stack_size, decoder->pd)) return false;
        }

        if (have_old && next_code < maximum_codes) {
            prefix[next_code] = (uint16_t)old_code;
            suffix[next_code] = final_byte;
            ++next_code;
            if (next_code >> width != 0U && width < maximum_width) {
                status = xx_compress_skip_group(reader, width);
                if (status != 1) break;
                ++width;
            }
        }
        old_code = input_code;
        have_old = true;
    }
    return status == 0 && xx_compress_flush(&decoder->writer, decoder->pd);
bad_code:
    decoder->bad_code = true;
    return false;
}

/* One pass over the body of the stream; the header has been checked. */
static bool xx_compress_run(xx_compress_decoder *decoder, int64_t body_offset, int64_t body_size, unsigned maximum_width)
{
    decoder->reader.remaining = body_size;
    decoder->reader.input_used = 0U;
    decoder->reader.input_position = 0U;
    decoder->reader.bits = 0U;
    decoder->reader.bit_count = 0U;
    decoder->reader.group_codes = 0U;
    decoder->bad_code = false;
    decoder->writer.output_used = 0U;
    decoder->writer.output_size = 0;
    return xx_io_seek64(decoder->reader.device, body_offset, SEEK_SET) == 0 && xx_compress_decode_codes(decoder, maximum_width);
}

bool xx_compress_decode_device(xx_io_device *source, int64_t source_offset, int64_t source_size, xx_io_device *destination, int64_t *output_size, xx_pd_struct *pd)
{
    uint8_t header[3];
    xx_compress_decoder decoder = {0};
    const int64_t header_size = (int64_t)sizeof(header);
    size_t table_size;
    unsigned maximum_width;
    int64_t total_size;
    bool result = false;
    size_t capacity = xx_get_file_buffer_size();
    if (!capacity) capacity = XX_DEFAULT_FILE_BUFFER_SIZE;
    if (capacity > (SIZE_MAX >> 1)) capacity = SIZE_MAX >> 1;

    if (output_size) *output_size = -1;
    if (!source || !destination || source_offset < 0 || source_size < header_size || (pd && xx_pd_is_stopped(pd))) {
        return false;
    }
    total_size = xx_io_total_size(source);
    if (total_size < source_offset || source_size > total_size - source_offset || xx_io_seek64(source, source_offset, SEEK_SET) != 0 ||
        !xx_compress_read_exact(source, header, sizeof(header), capacity) || !xx_compress_has_header(header, sizeof(header))) {
        return false;
    }
    decoder.maximum_bits = header[2] & UINT8_C(0x1f);
    decoder.block_mode = (header[2] & UINT8_C(0x80)) != 0U;
    decoder.pd = pd;
    table_size = (size_t)1U << decoder.maximum_bits;
    decoder.prefix = (uint16_t *)xx_rt_malloc(table_size * sizeof(*decoder.prefix));
    decoder.suffix = (uint8_t *)xx_rt_malloc(table_size);
    decoder.stack = (uint8_t *)xx_rt_malloc(table_size);
    decoder.reader.input = (uint8_t *)xx_rt_malloc(capacity);
    decoder.writer.output = (uint8_t *)xx_rt_malloc(capacity);
    if (!decoder.prefix || !decoder.suffix || !decoder.stack || !decoder.reader.input || !decoder.writer.output) goto cleanup;
    decoder.reader.device = source;
    decoder.reader.capacity = capacity;
    decoder.writer.capacity = capacity;

    maximum_width = decoder.maximum_bits;
    if (maximum_width == XX_COMPRESS_MIN_BITS) {
        /* When a table of 512 strings is full, gzip, uncompress and 7-Zip go on with 10-bit codes, but "compress -b 9" of ncompress 5.0
         * writes 9-bit codes to the end.  Prefer the first form if the stream decodes that way; the destination can be written only once, so
         * find out without it. */
        if (xx_compress_run(&decoder, source_offset + header_size, source_size - header_size, maximum_width + 1U)) ++maximum_width;
        else if (!decoder.bad_code) goto cleanup; /* a read error or a stop says nothing about the form */
    }
    decoder.writer.device = destination;
    result = xx_compress_run(&decoder, source_offset + header_size, source_size - header_size, maximum_width);
cleanup:
    xx_rt_free(decoder.writer.output);
    xx_rt_free(decoder.reader.input);
    if (result && output_size) *output_size = decoder.writer.output_size;
    xx_rt_free(decoder.stack);
    xx_rt_free(decoder.suffix);
    xx_rt_free(decoder.prefix);
    return result;
}
