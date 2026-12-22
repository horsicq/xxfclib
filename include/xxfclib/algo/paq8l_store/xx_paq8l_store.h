/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

/** @file xx_paq8l_store.h @brief PAQ8L/PAQ8F level-0 ("stored") data-stream decoder. */

#ifndef XXFCLIB_ALGO_PAQ8L_STORE_H
#define XXFCLIB_ALGO_PAQ8L_STORE_H

#include "xxfclib/xxfc_defs.h"
#include "xxfclib/data/xx_pd.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Decode the frame sequence that follows the text header of a level-0
 * PAQ8L archive (everything after the 0x1A byte).
 *
 * The stream is a list of frames "type, BE32 length, body": type 0 (plain)
 * and 1 (JPEG-tagged) are stored bytes, type 2 is stored x86 code whose
 * CALL/JMP addresses were made absolute and are restored here.
 *
 * @p member_sizes / @p member_count give the sizes of the archive members in
 * header order (their sum must be @p output_size); a frame may not cross a
 * member boundary. Pass NULL / 0 to treat the output as one member.
 * Returns true only when exactly @p output_size bytes were produced and the
 * input ended exactly after the last frame. @p pd may be NULL. */
XXFC_API bool xx_paq8l_store_decode(const uint8_t *input, size_t input_size, uint8_t *output, size_t output_size,
                                    const uint32_t *member_sizes, size_t member_count, xx_pd_struct *pd);

#ifdef __cplusplus
}
#endif

#endif /* XXFCLIB_ALGO_PAQ8L_STORE_H */
