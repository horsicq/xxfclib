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

#ifndef XX_ZSTD_H
#define XX_ZSTD_H

#include "xxfclib/xxfc_defs.h"
#include "xxfclib/io/xx_io.h"
#include "xxfclib/data/xx_pd.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Per-call decoder result. LIMIT means output capacity or a representable
 * size stopped decoding; later bytes may still be malformed. */
typedef enum xx_zstd_decode_status {
    XX_ZSTD_DECODE_OK = 0,
    XX_ZSTD_DECODE_OUT_OF_MEMORY,
    XX_ZSTD_DECODE_BAD_DATA,
    XX_ZSTD_DECODE_LIMIT
} xx_zstd_decode_status;

/** Exact-size memory decoding with optional per-call status. out_written is
 * zero on failure. Existing bool entry points retain their behavior. */
XXFC_API bool xx_zstd_decompress_memory_ex(const void *source, size_t source_size, void *destination, size_t destination_size, size_t *out_written,
                                          xx_zstd_decode_status *status);

/** Common Zstandard compression levels. */
#define XX_ZSTD_LEVEL_FASTEST 1
#define XX_ZSTD_LEVEL_DEFAULT 3
#define XX_ZSTD_LEVEL_BEST 22

/** Returns true because the native Zstandard implementation is built in. */
XXFC_API bool xx_zstd_is_available(void);

/**
 * Returns the maximum destination size needed by one-shot Zstandard
 * compression, or zero when the input size is unsupported.
 */
XXFC_API size_t xx_zstd_compress_bound(size_t source_size);

/**
 * Writes one standard Zstandard frame. The native baseline encoder uses raw
 * blocks, so output is interoperable but currently prioritizes independence
 * and bounded behavior over compression ratio.
 */
XXFC_API bool xx_zstd_compress_memory(const void *source, size_t source_size, void *destination, size_t destination_capacity, size_t *out_written, int level);

/** Decompresses complete standard Zstandard frames into an exact-size buffer. */
XXFC_API bool xx_zstd_decompress_memory(const void *source, size_t source_size, void *destination, size_t destination_size, size_t *out_written);

/** Decompresses complete frames into at most destination_capacity bytes. */
XXFC_API bool xx_zstd_decompress_memory_bounded(const void *source, size_t source_size, void *destination, size_t destination_capacity, size_t *out_written);

/** Like the bounded decoder, but reports when decoding first stops for lack
 * of output capacity. Bytes after that point may still be malformed. */
XXFC_API bool xx_zstd_decompress_memory_bounded_ex(const void *source, size_t source_size, void *destination, size_t destination_capacity, size_t *out_written,
                                                   bool *needs_more_output);

/** Compresses a fixed-size device range into one standard Zstandard frame.
 * Blocks are written as they are read, so a failure can leave part of the
 * output written, and source and destination must be different devices. */
XXFC_API bool xx_zstd_pack_device(xx_io_device *source, int64_t source_offset, int64_t uncompressed_size, xx_io_device *destination, int level, xx_pd_struct *progress);

/**
 * Compresses a source device or file and reports its uncompressed size,
 * compressed size, and CRC-32. A supplied device takes precedence over the
 * source path. As with xx_zstd_pack_device(), a failure can leave part of
 * the output written.
 */
XXFC_API bool xx_zstd_pack_source(xx_io_device *source, const char *source_path, int64_t *out_uncompressed_size, int64_t *out_compressed_size, uint32_t *out_crc32,
                                  xx_io_device *destination, int level, xx_pd_struct *progress);

/** Decompresses the standard Zstandard frames that fill a device range into
 * an output device. uncompressed_size is the exact total output; any other
 * value fails, also 0 for a size that is not known: use
 * xx_zstd_unpack_device_streaming() then. Input and output are held in memory. */
XXFC_API bool xx_zstd_unpack_device_to_device(xx_io_device *source, int64_t source_offset, int64_t compressed_size, xx_io_device *destination, uint64_t uncompressed_size,
                                              xx_pd_struct *progress);

/**
 * The history window limit of xx_zstd_unpack_device_streaming() when 0 is
 * passed: libzstd's default window limit for streaming decompression
 * (ZSTD_WINDOWLOG_LIMIT_DEFAULT 27: 128 MiB, plus the byte libzstd allows),
 * which Detect It Easy's Zstandard decoder keeps.
 */
#define XX_ZSTD_STREAM_WINDOW_LIMIT_DEFAULT ((UINT64_C(1) << 27) + 1U)

/**
 * Decompresses the standard Zstandard frames that fill a device range into
 * an output device, block by block. Memory holds one frame's history window
 * (at most window_limit bytes; 0 selects XX_ZSTD_STREAM_WINDOW_LIMIT_DEFAULT)
 * plus up to 16 MiB of room and about 400 KiB of fixed buffers, whatever the
 * sizes of the input and the output. A frame whose window exceeds the limit
 * fails, unless it declares at most 16 KiB of content (libzstd's single-pass
 * path skips its window limit for those). expected_size is the exact total
 * output, or UINT64_MAX when unknown. Blocks are written as they decode, so
 * a failure can leave part of the output written. The source position is
 * restored. Unlike xx_zstd_unpack_device_to_device(), Block_Maximum_Size
 * bounds compressed blocks too, and the frame header's Unused_bit is ignored,
 * as in libzstd.
 */
XXFC_API bool xx_zstd_unpack_device_streaming(xx_io_device *source, int64_t source_offset, int64_t compressed_size, xx_io_device *destination, uint64_t expected_size,
                                              uint64_t window_limit, xx_pd_struct *progress);

/** Decodes the first complete Zstandard frame inside a device range.
 * Uses the default streaming window limit and stops if output would exceed
 * output_limit. Bytes after the frame are ignored. The source position is restored. */
XXFC_API bool xx_zstd_unpack_first_frame(xx_io_device *source, int64_t source_offset, int64_t available_size, xx_io_device *destination, uint64_t output_limit,
                                         uint64_t *out_written, xx_pd_struct *progress);

/** Like xx_zstd_unpack_device_to_device(), but into a file, which is removed on failure. */
XXFC_API bool xx_zstd_unpack_device_to_file(xx_io_device *source, int64_t source_offset, int64_t compressed_size, const char *destination_path,
                                            uint64_t uncompressed_size, xx_pd_struct *progress);

#ifdef __cplusplus
}
#endif

#endif /* XX_ZSTD_H */
