/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Linear min/max tone mapping of scientific sample planes (FITS, SPIDER) to
 * 8-bit grey: v -> round((v - min) * 255 / (max - min)), NaN and infinities
 * ignored for the range and shown as 0; a constant plane is 0.
 */
#ifndef XX_IMAGE_TONEMAP_H
#define XX_IMAGE_TONEMAP_H

#include "xxfclib/formats/image/xx_image_codec.h"

#include <math.h>

static inline bool xx_tm_finite(double v)
{
    return v == v && v <= 1.7976931348623157e308 && v >= -1.7976931348623157e308;
}

/* Range of count values; false when none is finite. */
static inline bool xx_tm_range(const double *v, size_t count, double *lo, double *hi)
{
    size_t i;
    bool any = false;
    for (i = 0; i < count; ++i) {
        if (!xx_tm_finite(v[i])) continue;
        if (!any || v[i] < *lo) *lo = v[i];
        if (!any || v[i] > *hi) *hi = v[i];
        any = true;
    }
    return any;
}

static inline uint8_t xx_tm_map(double v, double lo, double hi)
{
    double t;
    if (!xx_tm_finite(v) || !(hi > lo)) return 0;
    t = (v - lo) * 255.0 / (hi - lo) + 0.5;
    if (t < 0) t = 0;
    if (t > 255) t = 255;
    return (uint8_t)t;
}

/* count values -> grey RGBA pixels (rows as given). */
static inline void xx_tm_gray(const double *v, size_t count, uint8_t *rgba)
{
    double lo = 0, hi = 0;
    size_t i;
    if (!xx_tm_range(v, count, &lo, &hi)) lo = hi = 0;
    for (i = 0; i < count; ++i) {
        uint8_t g = xx_tm_map(v[i], lo, hi);
        rgba[i * 4] = rgba[i * 4 + 1] = rgba[i * 4 + 2] = g;
        rgba[i * 4 + 3] = 255;
    }
}

static inline double xx_tm_f32(const uint8_t *p, bool be)
{
    union {
        uint32_t u;
        float f;
    } x;
    x.u = be ? xx_image_rd_u32be(p) : xx_image_rd_u32le(p);
    return (double)x.f;
}

static inline double xx_tm_f64(const uint8_t *p, bool be)
{
    union {
        uint64_t u;
        double f;
    } x;
    uint64_t hi = be ? xx_image_rd_u32be(p) : xx_image_rd_u32le(p + 4);
    uint64_t lo = be ? xx_image_rd_u32be(p + 4) : xx_image_rd_u32le(p);
    x.u = (hi << 32) | lo;
    return x.f;
}

#endif
