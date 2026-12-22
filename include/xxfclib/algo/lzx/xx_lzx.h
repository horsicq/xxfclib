/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */
#ifndef XXFCLIB_ALGO_LZX_H
#define XXFCLIB_ALGO_LZX_H

#include "xxfclib/xxfc_defs.h"

#ifdef __cplusplus
extern "C" {
#endif

XXFC_API bool xx_lzx_cab_decode(const uint8_t *const *blocks, const size_t *block_sizes, const size_t *plain_sizes, size_t block_count, unsigned window_bits,
                                uint8_t *output, size_t output_size, size_t *written);

/* Decodes one self-contained LZX stream given as a single contiguous input (no per-frame blocks), for containers
   whose writers are sloppy (Microsoft Reader .lit sections). Differences from xx_lzx_cab_decode: frames of 32768
   bytes are counted from the start of the output and the bit stream is re-aligned to 16 bits after each of them; a
   block may announce more bytes than the output holds; the final match may run past output_size (the surplus is
   dropped); the last match of a frame may spill into the next frame; unused input may follow. A match that reaches
   before the start of the output is an error. Never reads outside input or writes outside output. */
XXFC_API bool xx_lzx_decode_lenient(const uint8_t *input, size_t input_size, unsigned window_bits, uint8_t *output, size_t output_size, size_t *written);

#ifdef __cplusplus
}
#endif
#endif
