/* Copyright (c) 2026 hors<horsicq@gmail.com>. SPDX-License-Identifier: MIT */
#ifndef XX_CRT_SCALE_H
#define XX_CRT_SCALE_H
/* Internal binary64 helpers; no change to the public API. */
double xx_crt_scale_frexp(double value, int *exponent);
double xx_crt_scale_ldexp(double value, int exponent);
#endif
