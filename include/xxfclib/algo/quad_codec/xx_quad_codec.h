/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

/** @file xx_quad_codec.h @brief QUAD 1.12 stream decoder (ROLZ + adaptive range coder + x86 filter). */

#ifndef XXFCLIB_ALGO_QUAD_CODEC_H
#define XXFCLIB_ALGO_QUAD_CODEC_H

#include "xxfclib/xxfc_defs.h"
#include "xxfclib/data/xx_pd.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Bytes of private workspace one xx_quad_codec_decode() call allocates. */
#define XX_QUAD_CODEC_WORKSPACE ((size_t)18U * 1024U * 1024U)

/** Read the plain size stored in the 4-byte header of a complete QUAD file.
 * Returns false when the file is shorter than the 9-byte minimum or the
 * stored size is negative. */
XXFC_API bool xx_quad_codec_plain_size(const uint8_t *input, size_t input_size, uint32_t *plain_size);

/** Decode a complete QUAD 1.12 file (size header included) into @p output.
 * @p output_size must equal the size stored in the header. The stream has no
 * checksum: success means the range-coded stream was consistent, produced
 * exactly @p output_size bytes and ended exactly at the end of @p input.
 * @p pd may be NULL; a stop request makes the call return false. */
XXFC_API bool xx_quad_codec_decode(const uint8_t *input, size_t input_size, uint8_t *output, size_t output_size, xx_pd_struct *pd);

#ifdef __cplusplus
}
#endif

#endif /* XXFCLIB_ALGO_QUAD_CODEC_H */
