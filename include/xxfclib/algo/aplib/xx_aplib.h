/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT */
#ifndef XXFCLIB_ALGO_APLIB_H
#define XXFCLIB_ALGO_APLIB_H

#include "xxfclib/xxfc_defs.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Decode one aPLib stream as executed by the packer-embedded x86 depacker.
 *
 * The stream grammar is the classic aPLib one (Jibz's depack.asm), including
 * its bit-buffer quirk: when the eight-bit buffer shifts to zero, the bit
 * just shifted out is folded into the low bit of the next byte and the
 * current bit comes from that byte's MSB. The first stream byte is consumed
 * with the entry carry set, so its MSB is the first token flag and its low
 * bit position holds the deferred one.
 *
 * The stream terminates on the encoded end marker (aPLib's offset sentinel),
 * which must arrive before the input is exhausted. output_capacity is a
 * ceiling; *written receives the decoded size on success and zero on
 * failure. Input and output must not overlap.
 */
XXFC_API bool xx_aplib_decompress(const uint8_t *input, size_t input_size, uint8_t *output, size_t output_capacity, size_t *written);

#ifdef __cplusplus
}
#endif
#endif
