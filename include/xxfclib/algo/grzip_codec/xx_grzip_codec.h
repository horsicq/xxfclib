/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

/** @file xx_grzip_codec.h @brief GRZipII decoder (LZP, BWT/ST4, WFC/MTF + range coder, record filters). */

#ifndef XXFCLIB_ALGO_GRZIP_CODEC_H
#define XXFCLIB_ALGO_GRZIP_CODEC_H

#include "xxfclib/xxfc_defs.h"
#include "xxfclib/data/xx_pd.h"

#ifdef __cplusplus
extern "C" {
#endif

#define XX_GRZIP_CODEC_SIGNATURE_SIZE 12U
#define XX_GRZIP_CODEC_HEADER_SIZE 28U
/** Largest plain size of one block (8 MiB - 512). */
#define XX_GRZIP_CODEC_MAX_BLOCK 8388096U

/** Walk the top-level blocks of a complete GRZipII file (signature included).
 * Checks the signature, every top-level header CRC and that the blocks tile
 * the file exactly; payload CRCs are left to the decoder.
 * @p plain_size receives the sum of the blocks' plain sizes, @p workspace an
 * upper bound of the private memory xx_grzip_codec_decode() will allocate. */
XXFC_API bool xx_grzip_codec_scan(const uint8_t *input, size_t input_size, uint64_t *plain_size, uint64_t *workspace);

/** Decode a complete GRZipII file into @p output; @p output_size must be the
 * plain size reported by xx_grzip_codec_scan(). Every block form the format
 * defines is handled: stored, stored after LZP, coded (WFC or MTF entropy
 * stage; strong BWT, fast-sorter BWT or ST4; optional LZP) and the
 * record/delta filter container. The format checksums cover only stored
 * bytes, so success means: all CRCs matched and every stage produced exactly
 * the lengths the headers declare. @p pd may be NULL. */
XXFC_API bool xx_grzip_codec_decode(const uint8_t *input, size_t input_size, uint8_t *output, size_t output_size, xx_pd_struct *pd);

#ifdef __cplusplus
}
#endif

#endif /* XXFCLIB_ALGO_GRZIP_CODEC_H */
