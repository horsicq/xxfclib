/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Decoder for the 13-byte LZMA-Alone transport used by .lzma and .tlz.
 */

#ifndef XXFCLIB_ALGO_LZMA_ALONE_H
#define XXFCLIB_ALGO_LZMA_ALONE_H

#include "xxfclib/io/xx_io.h"
#include "xxfclib/data/xx_pd.h"

#ifdef __cplusplus
extern "C" {
#endif

#define XX_LZMA_ALONE_HEADER_SIZE 13U

/** Check whether a buffer begins with a syntactically valid LZMA-Alone header.
 * All LZMA1 properties pass, also lc + lp above 4, which LZMA2 excludes. */
XXFC_API bool xx_lzma_alone_has_header(const uint8_t *data, size_t size);

/**
 * Decode one complete LZMA-Alone stream.  The source extent begins with its
 * 13-byte header; what follows the stream is ignored.  A stream whose header
 * gives no size must end with an LZMA end marker.  One whose header gives a
 * size must end once it has that size, with an end marker or without; more
 * data, or less, fails.
 */
XXFC_API bool xx_lzma_alone_decode_device(xx_io_device *source, int64_t source_offset, int64_t source_size, xx_io_device *destination, int64_t *output_size,
                                          xx_pd_struct *pd);
/** The same; when the extent ends inside the stream (a cut file), false with
 * `*cut` (optional) set: the destination then holds every byte decoded
 * before that point. LZMA has no check of its own to tell them good. */
XXFC_API bool xx_lzma_alone_decode_device_ex(xx_io_device *source, int64_t source_offset, int64_t source_size, xx_io_device *destination, int64_t *output_size, bool *cut,
                                             xx_pd_struct *pd);

#ifdef __cplusplus
}
#endif

#endif /* XXFCLIB_ALGO_LZMA_ALONE_H */
