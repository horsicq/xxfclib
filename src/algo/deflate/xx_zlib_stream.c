/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

/**
 * @file xx_zlib_stream.c
 * @brief RFC 1950 zlib wrapper around the raw Deflate decoder.
 *
 * A zlib stream is a two-byte header, a raw Deflate stream, and a four-byte
 * big-endian Adler-32 of the decoded bytes. Enough containers store their
 * members this way that each one open-coding the header check would be eight
 * copies of the same two lines, differing only in which of them forgot the
 * FDICT case.
 */

#include "xxfclib/algo/deflate/xx_deflate.h"
#include "xxfclib/algo/adler32/xx_adler32.h"
#include "xx_deflate_internal.h"

#define XX_ZLIB_HEADER_SIZE 2U
#define XX_ZLIB_TRAILER_SIZE 4U
#define XX_ZLIB_CM_DEFLATE 8U
#define XX_ZLIB_FDICT 0x20U

/* Data that does not compress goes into stored blocks with an overhead of 5
 * bytes each. At levels 4 to 9 the encoder may start a new one after every
 * 512 tokens, which cover at least 512 bytes, and with every new parse of up
 * to 65000 tokens. */
size_t xx_zlib_stream_compress_bound(size_t source_size)
{
    size_t stored_blocks = source_size / 512U + source_size / 16384U + 2U;
    size_t overhead = XX_ZLIB_HEADER_SIZE + stored_blocks * 5U + XX_ZLIB_TRAILER_SIZE;
    if (source_size > SIZE_MAX - overhead) return SIZE_MAX;
    return source_size + overhead;
}

bool xx_zlib_stream_encode_memory(const uint8_t *input, size_t input_size, uint8_t *output, size_t output_capacity, size_t *written, int level)
{
    size_t payload_size = 0U;
    uint32_t adler;

    if (written) *written = 0U;
    if ((!input && input_size != 0U) || !output || output_capacity < XX_ZLIB_HEADER_SIZE + XX_ZLIB_TRAILER_SIZE) return false;

    /* CM=Deflate, CINFO=7 (32 KiB window). 0x9c advertises the normal
     * compression class and satisfies the RFC 1950 multiple-of-31 check. */
    output[0] = 0x78U;
    output[1] = 0x9cU;
    if (input_size == 0U) {
        /* A raw Deflate stream still needs a final block when its input is
         * empty. Emit one stored BFINAL block explicitly. */
        if (output_capacity < XX_ZLIB_HEADER_SIZE + 5U + XX_ZLIB_TRAILER_SIZE) return false;
        output[XX_ZLIB_HEADER_SIZE] = 0x01U;
        output[XX_ZLIB_HEADER_SIZE + 1U] = 0x00U;
        output[XX_ZLIB_HEADER_SIZE + 2U] = 0x00U;
        output[XX_ZLIB_HEADER_SIZE + 3U] = 0xffU;
        output[XX_ZLIB_HEADER_SIZE + 4U] = 0xffU;
        payload_size = 5U;
    } else if (!xx_deflate_compress_memory(input, input_size, output + XX_ZLIB_HEADER_SIZE, output_capacity - XX_ZLIB_HEADER_SIZE - XX_ZLIB_TRAILER_SIZE, &payload_size,
                                           level, false)) {
        return false;
    }
    adler = xx_zlib_stream_adler32(input ? input : (const uint8_t *)"", input_size);
    output[XX_ZLIB_HEADER_SIZE + payload_size] = (uint8_t)(adler >> 24);
    output[XX_ZLIB_HEADER_SIZE + payload_size + 1U] = (uint8_t)(adler >> 16);
    output[XX_ZLIB_HEADER_SIZE + payload_size + 2U] = (uint8_t)(adler >> 8);
    output[XX_ZLIB_HEADER_SIZE + payload_size + 3U] = (uint8_t)adler;
    if (written) *written = XX_ZLIB_HEADER_SIZE + payload_size + XX_ZLIB_TRAILER_SIZE;
    return true;
}

bool xx_zlib_stream_header_is_valid(const uint8_t *input, size_t input_size)
{
    uint8_t cmf;
    uint8_t flg;

    if (!input || input_size < XX_ZLIB_HEADER_SIZE) return false;
    cmf = input[0];
    flg = input[1];
    /* Only method 8 is defined, and a window larger than 32 KiB is not. */
    if ((cmf & 0x0FU) != XX_ZLIB_CM_DEFLATE) return false;
    if ((cmf >> 4) > 7U) return false;
    /* The two header bytes read as a big-endian u16 must be a multiple of 31:
     * that check is what makes a two-byte header worth anything at all. */
    if ((((uint16_t)cmf << 8) | (uint16_t)flg) % 31U != 0U) return false;
    /* A preset dictionary would need a dictionary this decoder has no way to
     * obtain, so a stream asking for one cannot be decoded, only refused. */
    if (flg & XX_ZLIB_FDICT) return false;
    return true;
}

bool xx_zlib_stream_decode_memory(const uint8_t *input, size_t input_size, uint8_t *output, size_t output_size, size_t *written)
{
    size_t produced = 0U;

    if (written) *written = 0U;
    if (!xx_zlib_stream_header_is_valid(input, input_size)) return false;
    if (!xx_deflate_decompress_memory(input + XX_ZLIB_HEADER_SIZE, input_size - XX_ZLIB_HEADER_SIZE, output, output_size, &produced, false)) return false;
    if (written) *written = produced;
    return true;
}

bool xx_zlib_stream_decode_memory_ex(const uint8_t *input, size_t input_size, uint8_t *output, size_t output_size, size_t *written,
                                     xx_deflate_decode_status *status)
{
    size_t produced = 0U;

    if (status) *status = XX_DEFLATE_DECODE_BAD_DATA;
    if (written) *written = 0U;
    if (!xx_zlib_stream_header_is_valid(input, input_size)) return false;
    /* The Adler-32 trailer is not required to be present: a container that
     * stores the member's compressed length exactly may cut the stream at the
     * last Deflate byte. Only the header is subtracted here. */
    if (!xx_deflate_decompress_memory_ex(input + XX_ZLIB_HEADER_SIZE, input_size - XX_ZLIB_HEADER_SIZE, output, output_size, &produced, false, status)) {
        return false;
    }
    if (written) *written = produced;
    return true;
}

uint32_t xx_zlib_stream_adler32(const uint8_t *data, size_t size)
{
    return xx_adler32(data, size);
}

bool xx_zlib_stream_trailer_matches(const uint8_t *input, size_t input_size, const uint8_t *plain, size_t plain_size)
{
    size_t at;
    uint32_t stored;

    if (!input || input_size < XX_ZLIB_HEADER_SIZE + XX_ZLIB_TRAILER_SIZE) {
        return false;
    }
    at = input_size - XX_ZLIB_TRAILER_SIZE;
    stored = ((uint32_t)input[at] << 24) | ((uint32_t)input[at + 1U] << 16) | ((uint32_t)input[at + 2U] << 8) | (uint32_t)input[at + 3U];
    return stored == xx_zlib_stream_adler32(plain, plain_size);
}

/* ---- Checked decoding ------------------------------------------------- */

bool xx_zlib_stream_trailer_check(const uint8_t *tail, size_t tail_size, uint32_t adler, unsigned flags)
{
    uint32_t stored;

    if ((flags & ~XX_ZLIB_STREAM_TRAILER_REQUIRED) != 0U) return false;
    if (tail_size == 0U) return (flags & XX_ZLIB_STREAM_TRAILER_REQUIRED) == 0U;
    /* One to three bytes cannot be a container's choice to drop the trailer:
     * the member was cut, or its Deflate data ends where it should not. */
    if (!tail || tail_size < XX_ZLIB_TRAILER_SIZE) return false;
    stored = ((uint32_t)tail[0] << 24) | ((uint32_t)tail[1] << 16) | ((uint32_t)tail[2] << 8) | (uint32_t)tail[3];
    return stored == adler;
}

/* Bytes of a memory source the decoder used: whole bytes fetched minus the
 * whole bytes still waiting in the bit accumulator. The bits of the last
 * byte after the final block are padding and count as used. */
static bool xx_zlib_stream_memory_consumed(const xx_bit_reader *reader, size_t source_size, size_t *consumed)
{
    size_t bits;

    if (reader->mem_pos > SIZE_MAX / 8U || reader->bit_count < 0 || (size_t)reader->bit_count > reader->mem_pos * 8U) return false;
    bits = reader->mem_pos * 8U - (size_t)reader->bit_count;
    if (bits > SIZE_MAX - 7U) return false;
    *consumed = (bits + 7U) / 8U;
    return *consumed != 0U && *consumed <= source_size;
}

bool xx_zlib_stream_decode_memory_checked(const uint8_t *input, size_t input_size, uint8_t *output, size_t output_size, size_t *written, size_t *consumed,
                                          unsigned flags)
{
    xx_bit_reader reader;
    size_t produced = 0U, used = 0U, payload_size;
    bool ok;

    if (written) *written = 0U;
    if (consumed) *consumed = 0U;
    /* No count-only mode: without the output bytes there is nothing to sum.
     * A caller that wants no output uses the device variant with a sink. */
    if ((flags & ~XX_ZLIB_STREAM_TRAILER_REQUIRED) != 0U || !output) return false;
    if (!xx_zlib_stream_header_is_valid(input, input_size)) return false;
    payload_size = input_size - XX_ZLIB_HEADER_SIZE;
    if (payload_size == 0U || payload_size > (size_t)INT64_MAX) return false;
    if (!xx_br_init(&reader, NULL, input + XX_ZLIB_HEADER_SIZE, payload_size, (int64_t)payload_size)) return false;
    ok = xx_deflate_decompress_stream_with_flags(&reader, NULL, output, output_size, &produced, false, 0U, NULL, NULL, 0U, 0U);
    if (ok) ok = xx_zlib_stream_memory_consumed(&reader, payload_size, &used);
    xx_br_free(&reader);
    if (written) *written = produced;
    if (!ok) return false;
    if (!xx_zlib_stream_trailer_check(input + XX_ZLIB_HEADER_SIZE + used, payload_size - used, xx_adler32(output, produced), flags)) {
        /* The DEFLATE data decoded and only the trailer is wrong: report where
         * it starts, so a caller can tell this from a stream that did not
         * decode (consumed stays 0). */
        if (consumed) *consumed = XX_ZLIB_HEADER_SIZE + used;
        return false;
    }
    if (consumed) *consumed = XX_ZLIB_HEADER_SIZE + used + (payload_size - used >= XX_ZLIB_TRAILER_SIZE ? XX_ZLIB_TRAILER_SIZE : 0U);
    return true;
}

static ssize_t xx_zlib_stream_adler_sink_write(xx_io_device *self, const void *buffer, size_t size)
{
    xx_zlib_stream_adler_sink *sink = self ? (xx_zlib_stream_adler_sink *)self->priv : NULL;
    const uint8_t *bytes = (const uint8_t *)buffer;
    size_t done = 0U;

    if (!sink || (!buffer && size != 0U) || size > (size_t)PTRDIFF_MAX) return -1;
    if (!sink->target) {
        sink->adler = xx_adler32_update(sink->adler, buffer, size);
        sink->written += (uint64_t)size;
        return (ssize_t)size;
    }
    /* xx_io_write() is one call of the device's write and may be short: the
     * rest is written here, and the sum always covers exactly the bytes the
     * target took, also when it then fails. */
    while (done < size) {
        ssize_t got = xx_io_write(sink->target, bytes + done, size - done);
        if (got <= 0 || (size_t)got > size - done) return -1;
        sink->adler = xx_adler32_update(sink->adler, bytes + done, (size_t)got);
        sink->written += (uint64_t)got;
        done += (size_t)got;
    }
    return (ssize_t)size;
}

void xx_zlib_stream_adler_sink_init(xx_zlib_stream_adler_sink *sink, xx_io_device *target)
{
    xx_io_device blank = {0};

    if (!sink) return;
    sink->device = blank;
    sink->device.write = xx_zlib_stream_adler_sink_write;
    sink->device.priv = sink;
    sink->target = target;
    sink->adler = XX_ADLER32_INIT;
    sink->written = 0U;
}

bool xx_zlib_stream_unpack_memory_to_device_checked(const uint8_t *input, size_t input_size, xx_io_device *dst_dev, size_t *consumed, unsigned flags,
                                                    xx_pd_struct *pd)
{
    xx_zlib_stream_adler_sink sink;
    size_t used = 0U, payload_size;

    if (consumed) *consumed = 0U;
    if ((flags & ~XX_ZLIB_STREAM_TRAILER_REQUIRED) != 0U || !dst_dev) return false;
    if (!xx_zlib_stream_header_is_valid(input, input_size)) return false;
    payload_size = input_size - XX_ZLIB_HEADER_SIZE;
    if (payload_size == 0U || payload_size > (size_t)INT64_MAX) return false;
    xx_zlib_stream_adler_sink_init(&sink, dst_dev);
    if (!xx_deflate_unpack_memory_to_device_ex(input + XX_ZLIB_HEADER_SIZE, payload_size, &sink.device, &used, false, pd)) return false;
    if (!xx_zlib_stream_trailer_check(input + XX_ZLIB_HEADER_SIZE + used, payload_size - used, sink.adler, flags)) return false;
    if (consumed) *consumed = XX_ZLIB_HEADER_SIZE + used + (payload_size - used >= XX_ZLIB_TRAILER_SIZE ? XX_ZLIB_TRAILER_SIZE : 0U);
    return true;
}

bool xx_zlib_stream_unpack_device_checked(xx_io_device *src_dev, int64_t src_offset, int64_t comp_size, xx_io_device *dst_dev, int64_t *consumed, unsigned flags,
                                          xx_pd_struct *pd)
{
    xx_zlib_stream_adler_sink sink;
    uint8_t edge[XX_ZLIB_TRAILER_SIZE];
    int64_t used = 0, payload_size, left;
    size_t tail_size;

    if (consumed) *consumed = 0;
    if ((flags & ~XX_ZLIB_STREAM_TRAILER_REQUIRED) != 0U || !src_dev || !dst_dev) return false;
    if (src_offset < 0) {
        src_offset = xx_io_tell(src_dev);
        if (src_offset < 0) return false;
    }
    if (comp_size < 0) {
        int64_t total = xx_io_size(src_dev);
        if (total < src_offset) return false;
        comp_size = total - src_offset;
    }
    if (comp_size <= (int64_t)XX_ZLIB_HEADER_SIZE || src_offset > INT64_MAX - comp_size) return false;
    if (!xx_io_read_at(src_dev, src_offset, edge, XX_ZLIB_HEADER_SIZE) || !xx_zlib_stream_header_is_valid(edge, XX_ZLIB_HEADER_SIZE)) return false;
    payload_size = comp_size - (int64_t)XX_ZLIB_HEADER_SIZE;
    xx_zlib_stream_adler_sink_init(&sink, dst_dev);
    if (!xx_deflate_unpack_device_ex(src_dev, src_offset + (int64_t)XX_ZLIB_HEADER_SIZE, payload_size, &sink.device, false, 0U, NULL, 0U, &used, pd)) return false;
    left = payload_size - used;
    if (left < 0) return false;
    tail_size = left >= (int64_t)XX_ZLIB_TRAILER_SIZE ? XX_ZLIB_TRAILER_SIZE : (size_t)left;
    /* The decoder read ahead in blocks, so the trailer is fetched by position. */
    if (tail_size != 0U && !xx_io_read_at(src_dev, src_offset + (int64_t)XX_ZLIB_HEADER_SIZE + used, edge, tail_size)) return false;
    if (!xx_zlib_stream_trailer_check(edge, tail_size, sink.adler, flags)) return false;
    if (consumed) *consumed = (int64_t)XX_ZLIB_HEADER_SIZE + used + (int64_t)(tail_size == XX_ZLIB_TRAILER_SIZE ? XX_ZLIB_TRAILER_SIZE : 0U);
    return true;
}
