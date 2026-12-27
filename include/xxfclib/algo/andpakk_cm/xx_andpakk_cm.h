/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT */
#ifndef XXFCLIB_ALGO_ANDPAKK_CM_H
#define XXFCLIB_ALGO_ANDPAKK_CM_H

#include "xxfclib/xxfc_defs.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Decode one ANDpakk2 stage-2 context-mixing stream.
 *
 * The stream starts with a 12-byte little-endian header: [0] the output
 * size, [4] zero, [8] the initial range-coder code word; the compressed
 * bytes follow. The decoder is the one the packer's stage-2 blob carries:
 * a 12-bit range coder over a context mixer (three hash-table context
 * models, an 8-input sub-mixer layer and a final 8-input mixer, a log
 * stretch/squash probability map), followed by the classic E8/E9 call
 * filter applied to the decoded image in place.
 *
 * The semantics were validated against the unpacked reference image of
 * ANDpakk2 0.06 clear32.exe (every byte except the twenty load-time
 * resolved IAT slots) and the output boots the original application in the
 * emulator. output_capacity is a ceiling and must cover the size named by
 * the header; *written receives the decoded size on success and zero on
 * failure. Input and output must not overlap.
 *
 * The stream has neither a length of its own nor a checksum: input may reach
 * beyond it, and decoding fails when the output needs more bytes than there
 * are. The packer puts 0xFF bytes behind its last byte for the four-byte
 * window of the decoder; up to three of them may be missing.
 */
XXFC_API bool xx_andpakk_cm_decompress(const uint8_t *input, size_t input_size, uint8_t *output, size_t output_capacity, size_t *written);

/** Decode one ANDpakk2 0.18 stage-2 context-mixing stream.
 *
 * Same 12-byte stream header as the 0.06 layout, but the stage-2 blob is a
 * different compiler build: it owns a 0xE944B0-byte arena with 25 context
 * models, a four-row sub-mixer and a final mixer with MMX-equivalent dot
 * training. The decoded stage-3 image is returned in output; *written
 * receives its size on success. The end of the input is treated as in the
 * 0.06 decoder.
 */
XXFC_API bool xx_andpakk18_cm_decompress(const uint8_t *input, size_t input_size, uint8_t *output, size_t output_capacity, size_t *written);

#ifdef __cplusplus
}
#endif
#endif
