/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Header validation shared by the image codec and the xxfclib reader.
 * Doodle has no header: a file of exactly 32000 bytes.
 */
#ifndef XX_DOODLE_FORMAT_H
#define XX_DOODLE_FORMAT_H

#include "../xx_atari_st.h"

/* xxfclib reader: the whole file is in d (n == total). */
static XXFC_MAYBE_UNUSED bool doo_reader_check(const uint8_t *d, size_t n, int64_t total, int64_t *size)
{
    (void)d;
    if ((int64_t)n != total || total != (int64_t)XX_ST_SCREEN_SIZE) return false;
    *size = total;
    return true;
}

#endif
