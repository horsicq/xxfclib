/* SPDX-License-Identifier: MIT */
#ifndef XXFCLIB_FORMAT_BMP_RLE_H
#define XXFCLIB_FORMAT_BMP_RLE_H

#include "xxfclib/xxfc_defs.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Output arrays are width * height bytes in file row order (bottom-up).
 * If provided, defined receives 1 for each pixel written by the stream.
 * Pixels skipped by a delta or early end remain unchanged. */
XXFC_API bool xx_bmp_decode_rle(const uint8_t *source, size_t size, bool rle4, uint32_t width,
                              uint32_t height, uint8_t *indices, uint8_t *defined);

#ifdef __cplusplus
}
#endif
#endif
