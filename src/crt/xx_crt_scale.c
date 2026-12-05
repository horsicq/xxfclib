/* Copyright (c) 2026 hors<horsicq@gmail.com>. SPDX-License-Identifier: MIT */
#include "xx_crt_scale.h"
#include <stdint.h>

typedef union xx_scale_bits {
    double value;
    uint64_t bits;
} xx_scale_bits;

#define XX_SCALE_SIGN UINT64_C(0x8000000000000000)
#define XX_SCALE_FRAC UINT64_C(0x000fffffffffffff)
#define XX_SCALE_HIDDEN UINT64_C(0x0010000000000000)
#define XX_SCALE_INF UINT64_C(0x7ff0000000000000)
#define XX_SCALE_QUIET UINT64_C(0x0008000000000000)

double xx_crt_scale_frexp(double value, int *exponent)
{
    xx_scale_bits u;
    uint64_t fraction, sign;
    int e;
    u.value = value;
    sign = u.bits & XX_SCALE_SIGN;
    fraction = u.bits & XX_SCALE_FRAC;
    e = (int)((u.bits >> 52) & 2047U);
    *exponent = 0;
    if (e == 2047) {
        *exponent = -1; /* UCRT's nonfinite exponent. */
        if (fraction) u.bits |= XX_SCALE_QUIET;
        return u.value;
    }
    if (e == 0) {
        if (!fraction) return u.value;
        e = 1;
        while (!(fraction & XX_SCALE_HIDDEN)) {
            fraction <<= 1;
            --e;
        }
    }
    *exponent = e - 1022;
    u.bits = sign | (fraction & XX_SCALE_FRAC) | UINT64_C(0x3fe0000000000000);
    return u.value;
}

double xx_crt_scale_ldexp(double value, int exponent)
{
    xx_scale_bits u;
    uint64_t fraction, sign, rounded, remainder, half;
    int e, shift;
    int64_t scaled;
    u.value = value;
    sign = u.bits & XX_SCALE_SIGN;
    fraction = u.bits & XX_SCALE_FRAC;
    e = (int)((u.bits >> 52) & 2047U);
    if (e == 2047) {
        if (fraction) u.bits |= XX_SCALE_QUIET;
        return u.value;
    }
    if (e == 0) {
        if (!fraction) return u.value;
        e = 1;
        while (!(fraction & XX_SCALE_HIDDEN)) {
            fraction <<= 1;
            --e;
        }
    } else {
        fraction |= XX_SCALE_HIDDEN;
    }
    /* Widen before adding so INT_MIN/INT_MAX cannot overflow. */
    scaled = (int64_t)e + (int64_t)exponent;
    if (scaled >= 2047) {
        u.bits = sign | XX_SCALE_INF;
    } else if (scaled > 0) {
        u.bits = sign | ((uint64_t)scaled << 52) | (fraction & XX_SCALE_FRAC);
    } else if (scaled < -52) {
        u.bits = sign;
    } else {
        /* Round once to nearest, ties to even, independent of MXCSR/x87.
         * A carry into bit 52 naturally produces the minimum normal. */
        shift = (int)(1 - scaled); /* 1..53; every shift is defined. */
        rounded = fraction >> shift;
        half = UINT64_C(1) << (shift - 1);
        remainder = fraction & ((half << 1) - 1);
        if (remainder > half || (remainder == half && (rounded & 1U))) ++rounded;
        u.bits = sign | rounded;
    }
    return u.value;
}
