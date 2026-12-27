/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT */
#ifndef XXFCLIB_ALGO_LPAQ_H
#define XXFCLIB_ALGO_LPAQ_H

#include "xxfclib/xxfc_defs.h"
#include "xxfclib/data/xx_pd.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Working memory, in bytes, that xx_lpaq_decode() allocates for one stream.
 *
 * version is the format version byte (1, 5 or 8), level the memory option
 * 0..9 from the stream header (the level sets the table sizes and is part of
 * the format: a stream only decodes with the tables it was written with).
 * Returns 0 for an unknown version or level.
 */
XXFC_API uint64_t xx_lpaq_memory_required(unsigned version, unsigned level);

/** Decode one complete LPAQ1 / LPAQ5 / LPAQ8 stream (standard builds).
 *
 * packed points at the whole stream including its header ("pQ", version,
 * level digit, big-endian size, and for LPAQ8 the method byte); version must
 * equal the header's version byte and out_size the header's size field.
 *
 * The stream does not record where it ends, and the decoder reads up to three
 * bytes behind it, so pass the exact size where it is known. Other data that
 * follow the stream can change the end of the output. In most cases, but not in
 * all, the stream then fails like a damaged one; so does a stream that is padded
 * with the value of its own last byte.
 * The streams carry no checksum: success means the header is valid, the coded
 * data starts with the very bytes that the original encoder writes for this
 * output, and (LPAQ8) the stored method agrees with the decoded data the way
 * the original decoder requires.
 *
 * Returns false on any inconsistency, on allocation failure and when pd is
 * stopped; out may then hold partial data. Input and output must not overlap.
 */
XXFC_API bool xx_lpaq_decode(unsigned version, const uint8_t *packed, size_t packed_size, uint8_t *out, size_t out_size, xx_pd_struct *pd);

/** Result of xx_lpaq_decode_status(). */
typedef enum xx_lpaq_status {
    XX_LPAQ_OK = 0,        /**< stream decoded */
    XX_LPAQ_BAD_DATA = 1,  /**< invalid header, damaged or truncated coded data, wrong method byte */
    XX_LPAQ_NO_MEMORY = 2, /**< the model tables could not be allocated */
    XX_LPAQ_STOPPED = 3    /**< pd was stopped */
} xx_lpaq_status;

/** Same as xx_lpaq_decode(), but says why a stream failed. */
XXFC_API xx_lpaq_status xx_lpaq_decode_status(unsigned version, const uint8_t *packed, size_t packed_size, uint8_t *out, size_t out_size, xx_pd_struct *pd);

#ifdef __cplusplus
}
#endif
#endif
