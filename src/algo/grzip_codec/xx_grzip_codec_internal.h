/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Stages of the GRZipII decoder; private to src/algo/grzip_codec.
 */

#ifndef XX_GRZIP_CODEC_INTERNAL_H
#define XX_GRZIP_CODEC_INTERNAL_H

#include "xxfclib/algo/grzip_codec/xx_grzip_codec.h"

/* Entropy stage (run lengths + ranks + binary/frequency range coder).
 * mtf = false: ranks refer to the weighted-frequency list (WFC);
 * mtf = true: ranks refer to a plain move-to-front list.
 * Succeeds only when the stream ends with its end code after exactly n bytes. */
bool xx_grzip_entropy_decode(const uint8_t *in, uint32_t in_size, uint8_t *out, uint32_t n, bool mtf, xx_pd_struct *pd);

/* Sort-transform inverses, in place over buf[0..n-1]; table holds n + 1 words. */
bool xx_grzip_unbwt_strong(uint8_t *buf, uint32_t n, uint32_t primary, uint32_t *table);
bool xx_grzip_unbwt_fast(uint8_t *buf, uint32_t n, uint32_t primary, uint32_t *table);
bool xx_grzip_unst4(uint8_t *buf, uint32_t n, uint32_t primary, uint32_t *table, uint32_t *pairs);

/* LZP inverse. table holds 2^18 words. Succeeds only when exactly out_size bytes result. */
bool xx_grzip_unlzp(const uint8_t *in, uint32_t in_size, uint8_t *out, uint32_t out_size, unsigned parameter, uint32_t *table);

/* Record/delta filter inverse, type 1..4, from b to out (size bytes each). */
bool xx_grzip_unfilter(const uint8_t *b, uint8_t *out, uint32_t size, uint32_t type);

#endif /* XX_GRZIP_CODEC_INTERNAL_H */
