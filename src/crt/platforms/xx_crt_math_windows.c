/* Copyright (c) 2026 hors<horsicq@gmail.com>. SPDX-License-Identifier: MIT */
/* Private standard names needed by the complete freestanding DLL. */
#if defined(_WIN32) && defined(_MSC_VER)
#include "../xx_crt_scale.h"
#include "xxfclib/rt/xx_rt.h"
#include <errno.h>
#include <math.h>
#include <stdint.h>
#pragma function(log, pow)

double __cdecl log(double value)
{
    if (value == 0.0) errno = ERANGE;
    else if (value < 0.0) errno = EDOM;
    return xx_rt_log(value);
}

double __cdecl pow(double base, double exponent)
{
    return xx_rt_pow(base, exponent);
}

typedef union xx_math_bits { double value; uint64_t bits; } xx_math_bits;

static int xx_math_signaling_nan(uint64_t bits)
{
    return (bits & UINT64_C(0x7ff8000000000000)) == UINT64_C(0x7ff0000000000000) &&
           (bits & UINT64_C(0x000fffffffffffff)) != 0;
}

double __cdecl frexp(double value, int *exponent)
{
    xx_math_bits input;
    input.value = value;
    if (xx_math_signaling_nan(input.bits)) errno = EDOM;
    return xx_crt_scale_frexp(value, exponent);
}

double __cdecl ldexp(double value, int exponent)
{
    xx_math_bits input, result;
    input.value = value;
    result.value = xx_crt_scale_ldexp(value, exponent);
    if (xx_math_signaling_nan(input.bits)) errno = EDOM;
    else if ((input.bits & UINT64_C(0x7ff0000000000000)) != UINT64_C(0x7ff0000000000000) &&
             (result.bits & UINT64_C(0x7fffffffffffffff)) == UINT64_C(0x7ff0000000000000)) errno = ERANGE;
    /* UCRT leaves errno unchanged on subnormal and zero underflow. */
    return result.value;
}
#endif
