/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

#include "xx_maskscan_platform.h"

#ifdef XX_MASKSCAN_ARM_NEON
#if defined(_MSC_VER) && !defined(__clang__)
#include <arm64_neon.h>
#else
#include <arm_neon.h>
#endif

#define XX_MASKSCAN_NEON_PROBE(k, at) vceqq_u8(vandq_u8(vld1q_u8(base[k] + (at)), mask[k]), value[k])
#define XX_MASKSCAN_NEON_PAIR(at) vandq_u8(vceqq_u8(vld1q_u8(base[0] + (at)), value[0]), vceqq_u8(vld1q_u8(base[1] + (at)), value[1]))
#define XX_MASKSCAN_NEON_TEST1(at) XX_MASKSCAN_NEON_PROBE(0, at)
#define XX_MASKSCAN_NEON_TEST2(at) vandq_u8(XX_MASKSCAN_NEON_TEST1(at), XX_MASKSCAN_NEON_PROBE(1, at))
#define XX_MASKSCAN_NEON_TEST3(at) vandq_u8(XX_MASKSCAN_NEON_TEST2(at), XX_MASKSCAN_NEON_PROBE(2, at))
#define XX_MASKSCAN_NEON_TEST4(at) vandq_u8(XX_MASKSCAN_NEON_TEST3(at), XX_MASKSCAN_NEON_PROBE(3, at))

/* Reduce once per four vectors. Let the scalar search order the rare hits. */
#define XX_MASKSCAN_NEON_LOOP(test)                                                                                     \
    while (remaining >= 64U) {                                                                                          \
        uint8x16_t a = vorrq_u8(test(position), test(position + 16U));                                                  \
        uint8x16_t b = vorrq_u8(test(position + 32U), test(position + 48U));                                            \
        if (vmaxvq_u8(vorrq_u8(a, b))) return xx_maskscan_find_scalar(data, position, position + 63U, probes, count);   \
        position += 64U;                                                                                                \
        remaining -= 64U;                                                                                               \
    }                                                                                                                   \
    while (remaining >= 16U) {                                                                                          \
        if (vmaxvq_u8(test(position))) return xx_maskscan_find_scalar(data, position, position + 15U, probes, count);   \
        position += 16U;                                                                                                \
        remaining -= 16U;                                                                                               \
    }

size_t xx_maskscan_find_neon(const uint8_t *data, size_t first, size_t last, const xx_maskscan_probe *probes, size_t count)
{
    const uint8_t *base[XX_MASKSCAN_MAX_PROBES];
    uint8x16_t mask[XX_MASKSCAN_MAX_PROBES], value[XX_MASKSCAN_MAX_PROBES];
    size_t position = first, remaining = last - first + 1U, k;
    for (k = 0; k < count; ++k) {
        base[k] = data + probes[k].offset;
        mask[k] = vdupq_n_u8(probes[k].mask);
        value[k] = vdupq_n_u8(probes[k].value);
    }
    switch (count) {
        case 1: XX_MASKSCAN_NEON_LOOP(XX_MASKSCAN_NEON_TEST1) break;
        case 2:
            if (probes[0].mask == 0xff && probes[1].mask == 0xff) {
                XX_MASKSCAN_NEON_LOOP(XX_MASKSCAN_NEON_PAIR)
            } else {
                XX_MASKSCAN_NEON_LOOP(XX_MASKSCAN_NEON_TEST2)
            }
            break;
        case 3: XX_MASKSCAN_NEON_LOOP(XX_MASKSCAN_NEON_TEST3) break;
        default: XX_MASKSCAN_NEON_LOOP(XX_MASKSCAN_NEON_TEST4) break;
    }
    return remaining ? xx_maskscan_find_scalar(data, position, last, probes, count) : SIZE_MAX;
}

#endif /* XX_MASKSCAN_ARM_NEON */
