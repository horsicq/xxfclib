/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

#include "xx_data_platform.h"
#include "xx_data_filter.h"

#ifdef XX_DATA_ARM_NEON

#include "xxfclib/data/xx_pd.h"
#include <arm_neon.h>

#if defined(_MSC_VER)
#define XX_DATA_NEON_INLINE __forceinline
#elif defined(__GNUC__) || defined(__clang__)
#define XX_DATA_NEON_INLINE inline __attribute__((always_inline))
#else
#define XX_DATA_NEON_INLINE inline
#endif

static XX_DATA_NEON_INLINE int xx_data_neon_any(uint8x16_t value)
{
    return vmaxvq_u8(value) != 0;
}

static XX_DATA_NEON_INLINE int xx_data_neon_should_stop(xx_pd_struct *pd, size_t at, size_t start)
{
    /* SIMD advances in multiples of 16 bytes, so this polls at most every
     * 16 KiB regardless of the caller's absolute start alignment. */
    return pd && (((at - start) & 0x3fffU) == 0) && xx_pd_is_stopped(pd);
}

static XX_DATA_NEON_INLINE uint8x16_t xx_data_neon_filter(const uint8_t *p1, const uint8_t *p2, uint8x16_t wanted1, uint8x16_t wanted2)
{
    return vandq_u8(vceqq_u8(vld1q_u8(p1), wanted1), vceqq_u8(vld1q_u8(p2), wanted2));
}

static XX_DATA_NEON_INLINE int xx_data_neon_equal(const uint8_t *data, const uint8_t *value, const uint8_t *mask, size_t size)
{
    size_t i;
    if (mask) {
        for (i = 0; i < size; ++i) {
            if ((uint8_t)(data[i] & mask[i]) != value[i]) return 0;
        }
    } else if (size > 2) {
        if (data[size - 1] != value[size - 1]) return 0;
        for (i = 0; size - i >= 16; i += 16) {
            if (xx_data_neon_any(veorq_u8(vld1q_u8(data + i), vld1q_u8(value + i)))) return 0;
        }
        for (; i < size; ++i) {
            if (data[i] != value[i]) return 0;
        }
    }
    return 1;
}

static XX_DATA_NEON_INLINE size_t xx_data_neon_check(uint8x16_t matches, const uint8_t *data, size_t pos, const uint8_t *value, const uint8_t *mask, size_t size)
{
#if (defined(__GNUC__) || defined(__clang__)) && defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    /* Keep a nibble per candidate so we only visit the matching starts. */
    uint64_t bits = vget_lane_u64(vreinterpret_u64_u8(vshrn_n_u16(vreinterpretq_u16_u8(matches), 4)), 0);
    while (bits) {
        unsigned lane = (unsigned)__builtin_ctzll(bits) >> 2;
        if (xx_data_neon_equal(data + pos + lane, value, mask, size)) return pos + lane;
        bits &= ~(UINT64_C(15) << (lane * 4));
    }
#else
    uint8_t lanes[16];
    size_t lane;
    vst1q_u8(lanes, matches);
    for (lane = 0; lane < 16; ++lane) {
        if (lanes[lane] && xx_data_neon_equal(data + pos + lane, value, mask, size)) return pos + lane;
    }
#endif
    return SIZE_MAX;
}

static XX_DATA_NEON_INLINE size_t xx_data_neon_search(const uint8_t *data, size_t count, const uint8_t *value, const uint8_t *mask, size_t size, size_t idx1,
                                                       size_t idx2, xx_pd_struct *pd)
{
    uint8x16_t wanted1 = vdupq_n_u8(value[idx1]);
    uint8x16_t wanted2 = vdupq_n_u8(value[idx2]);
    const uint8_t *p1 = data + idx1;
    const uint8_t *p2 = data + idx2;
    size_t i = 0;

    /* count includes only complete starts. Keep polling at the original
     * 16 KiB boundaries, outside the common no-match loop. */
    while (count - i >= 128) {
        size_t span = count - i;
        size_t end;
        if (pd && xx_pd_is_stopped(pd)) return SIZE_MAX;
        if (span > 16384) span = 16384;
        end = i + (span & ~(size_t)127);
        do {
            /* Reduce once per block, then verify candidates in address order. */
            uint8x16_t any = vdupq_n_u8(0);
            uint8x16_t matches[8];
            size_t k;
            for (k = 0; k < 128; k += 16) {
                uint8x16_t m = xx_data_neon_filter(p1 + i + k, p2 + i + k, wanted1, wanted2);
                matches[k / 16] = m;
                any = vmaxq_u8(any, m);
            }
            if (xx_data_neon_any(any)) {
                for (k = 0; k < 128; k += 16) {
                    uint8x16_t m = matches[k / 16];
                    size_t found = xx_data_neon_check(m, data, i + k, value, mask, size);
                    if (found != SIZE_MAX) return found;
                }
            }
            i += 128;
        } while (i < end);
    }
    while (count - i >= 16) {
        uint8x16_t matches;
        if (xx_data_neon_should_stop(pd, i, 0)) return SIZE_MAX;
        matches = xx_data_neon_filter(p1 + i, p2 + i, wanted1, wanted2);
        if (xx_data_neon_any(matches)) {
            size_t found = xx_data_neon_check(matches, data, i, value, mask, size);
            if (found != SIZE_MAX) return found;
        }
        i += 16;
    }
    for (; i < count; ++i) {
        if (p1[i] == value[idx1] && p2[i] == value[idx2] && xx_data_neon_equal(data + i, value, mask, size)) return i;
    }
    return SIZE_MAX;
}

int64_t xx_data_find_bytes_neon(const uint8_t *pdata, size_t data_size, size_t start_offset, const uint8_t *pat, size_t pattern_size, xx_pd_struct *pd)
{
    size_t i;

    if (!pdata || !pat || pattern_size == 0 || start_offset > data_size || pattern_size > data_size - start_offset) return -1;
    if (xx_pd_is_stopped(pd)) return -1;

    i = start_offset;
    if (pattern_size == 1) {
        uint8x16_t wanted = vdupq_n_u8(pat[0]);

        while (data_size - i >= 16) {
            uint8x16_t matches;
            if (xx_data_neon_should_stop(pd, i, start_offset)) return -1;
            matches = vceqq_u8(vld1q_u8(pdata + i), wanted);
            if (xx_data_neon_any(matches)) {
                uint8_t lanes[16];
                size_t lane;
                vst1q_u8(lanes, matches);
                for (lane = 0; lane < 16; ++lane) {
                    if (lanes[lane] != 0) return (int64_t)(i + lane);
                }
            }
            i += 16;
        }
        for (; i < data_size; ++i) {
            if (pdata[i] == pat[0]) return (int64_t)i;
        }
        return -1;
    }

    {
        size_t idx1, idx2;
        size_t found;
        xx_select_filter_indices(pat, pattern_size, &idx1, &idx2);
        found = xx_data_neon_search(pdata + start_offset, data_size - start_offset - pattern_size + 1, pat, NULL, pattern_size, idx1, idx2, pd);
        return found == SIZE_MAX ? -1 : (int64_t)(start_offset + found);
    }
}

int64_t xx_data_find_masked_neon(const uint8_t *data, size_t size, const uint8_t *value, const uint8_t *mask, size_t pattern_size, size_t idx1, size_t idx2)
{
    size_t found;
    if (!data || !value || !mask || pattern_size == 0 || pattern_size > size || idx1 >= pattern_size || idx2 >= pattern_size) return -1;
    found = xx_data_neon_search(data, size - pattern_size + 1, value, mask, pattern_size, idx1, idx2, NULL);
    return found == SIZE_MAX ? -1 : (int64_t)found;
}

#undef XX_DATA_NEON_INLINE
#endif
