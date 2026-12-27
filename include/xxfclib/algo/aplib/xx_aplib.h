/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT */
#ifndef XXFCLIB_ALGO_APLIB_H
#define XXFCLIB_ALGO_APLIB_H

#include "xxfclib/xxfc_defs.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Decode one NRV2D stream with 8-bit control bytes, as the x86 loader of
 * ANDpakk2 does. Despite the name this is not the aPLib format, whose streams
 * start with a raw byte and fail here. xx_ucl_decompress(XX_UCL_NRV2D, 8, ...)
 * decodes the same streams.
 *
 * The stream ends at its encoded end marker (an offset of 0xffffffff), which
 * must be reached before the input runs out. output_capacity is a ceiling
 * between one byte and 1 GiB, other values fail; *written receives the decoded
 * size on success and zero on failure. Input and output must not overlap.
 */
XXFC_API bool xx_aplib_decompress(const uint8_t *input, size_t input_size, uint8_t *output, size_t output_capacity, size_t *written);

#ifdef __cplusplus
}
#endif
#endif
