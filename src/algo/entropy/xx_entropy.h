/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

#ifndef XX_ENTROPY_INTERNAL_H
#define XX_ENTROPY_INTERNAL_H

#include "xxfclib/algo/entropy/xx_entropy.h"
#include "xxfclib/data/xx_data.h"

#include <string.h>

/* The unread bits of a reverse stream, the next one in the top bit: at least
 * 57 of them, or all that are left with zeros behind them. */
static inline uint64_t xx_reverse_bits_window(const xx_reverse_bits *bits)
{
    const size_t position = bits->bit_position;
    uint64_t window = 0U;
    size_t bytes;
    if (position == 0U) return 0U;
    bytes = ((position - 1U) >> 3) + 1U; /* up to the byte of the next bit */
    if (bytes >= 8U) return xx_data_get_le64(bits->data + bytes - 8U) << (unsigned)(bytes * 8U - position);
    for (size_t index = 0; index < bytes; ++index) window |= (uint64_t)bits->data[index] << (index * 8U);
    return window << (64U - position);
}

/* xx_reverse_bits_read for loops that read many small fields; count is at most 32. */
static inline bool xx_reverse_bits_take(xx_reverse_bits *bits, unsigned count, uint32_t *value)
{
    if ((size_t)count > bits->bit_position) return false;
    *value = count ? (uint32_t)(xx_reverse_bits_window(bits) >> (64U - count)) : 0U;
    bits->bit_position -= count;
    return true;
}

/* Copies a match, whose source lies distance bytes before to and may be what
 * this copy writes, or literals from elsewhere (distance SIZE_MAX). Only the
 * length bytes at to are written. Short runs are copied in pieces that
 * overlap: a branch on every length would be mispredicted too often. */
static inline void xx_lz_copy(uint8_t *to, const uint8_t *from, size_t distance, size_t length)
{
    size_t at = 0U;
    if (length < 4U) {
        if (length == 0U) return;
        to[0] = from[0];
        to[length >> 1] = from[length >> 1];
        to[length - 1U] = from[length - 1U];
    } else if (length >= 16U && distance >= 16U) {
        for (; length - at > 16U; at += 16U) memcpy(to + at, from + at, 16U);
        memcpy(to + length - 16U, from + length - 16U, 16U);
    } else if (distance >= length) {
        const size_t inner = (length >> 3) << 2; /* 0 for less than 8 bytes, otherwise 4 */
        memcpy(to, from, 4U);
        memcpy(to + inner, from + inner, 4U);
        memcpy(to + length - 4U - inner, from + length - 4U - inner, 4U);
        memcpy(to + length - 4U, from + length - 4U, 4U);
    } else {
        if (distance == 8U) {
            for (; length - at >= 8U; at += 8U) memcpy(to + at, from + at, 8U);
        } else if (distance > 8U) {
            /* One word only: the next one would be read from two that were
             * just written, which stalls a processor longer than bytes do. */
            memcpy(to, from, 8U);
            at = 8U;
        }
        for (; at < length; ++at) to[at] = from[at];
    }
}

#endif /* XX_ENTROPY_INTERNAL_H */
