/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */
#ifndef XXFCLIB_ALGO_AMPK_H
#define XXFCLIB_ALGO_AMPK_H

#include "xxfclib/xxfc_defs.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Decoders used by methods 1 and 2 of the Amiga AMPK archive format.
 *
 * xx_ampk_lzari_decode_memory() knows how AMPK ends a stream, so it fails when
 * the last byte is missing.  xx_ampk_lzari_decode_memory_ex() is for other
 * containers of the same codec: it reports the bytes it has fetched, and it
 * fails when it needs more bits behind the input than a complete stream lacks. */
XXFC_API bool xx_ampk_lzari_decode_memory(const uint8_t *input, size_t input_size, uint8_t *output, size_t output_size, size_t *written);
XXFC_API bool xx_ampk_lzari_decode_memory_ex(const uint8_t *input, size_t input_size, uint8_t *output, size_t output_size, size_t *written, size_t *consumed);
XXFC_API bool xx_ampk_lzss_decode_memory(const uint8_t *input, size_t input_size, uint8_t *output, size_t output_size, size_t *written);

#ifdef __cplusplus
}
#endif

#endif
