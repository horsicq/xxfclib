/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */
#ifndef XX_FORMAT_ARITHMETIC_H
#define XX_FORMAT_ARITHMETIC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <limits.h>

/* Checked nonnegative signed offset plus unsigned size. Failure leaves result untouched. */
static inline bool xx_format_add_nonnegative ( int64_t left , uint64_t right , int64_t * result )
{
    if (!result || left < 0 || right > (uint64_t)(INT64_MAX - left)) {
        return false;
    }
    *result = left + (int64_t)right;
    return true;
}

#endif /* XX_FORMAT_ARITHMETIC_H */
