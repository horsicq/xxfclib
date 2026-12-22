/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT */
#ifndef XXFCLIB_ALGO_UCL_H
#define XXFCLIB_ALGO_UCL_H

#include "xxfclib/xxfc_defs.h"

#ifdef __cplusplus
extern "C" {
#endif

/** The three NRV2 stream grammars. */
typedef enum xx_ucl_method {
    XX_UCL_NRV2B = 0,
    XX_UCL_NRV2D = 1,
    XX_UCL_NRV2E = 2
} xx_ucl_method;

/** Decode one NRV2B / NRV2D / NRV2E stream (the "UCL" family used by UPX).
 *
 * bit_width selects how the control bits are packed between the literal and
 * offset bytes: 8 (one byte at a time, MSB first), 16 or 32 (little-endian
 * words, MSB first).
 *
 * The stream ends at its encoded end marker (an offset of 0xffffffff), which
 * must be reached before the input runs out. output_capacity is a ceiling:
 * a stream that would write past it, a match that reaches before the start
 * of the output, and a truncated input all fail. On success *written receives
 * the decoded size and *consumed (optional) the number of input bytes used;
 * on failure *written is zero. Input and output must not overlap.
 */
XXFC_API bool xx_ucl_decompress(xx_ucl_method method, unsigned bit_width, const uint8_t *input, size_t input_size, uint8_t *output, size_t output_capacity,
                                size_t *written, size_t *consumed);

#ifdef __cplusplus
}
#endif
#endif
