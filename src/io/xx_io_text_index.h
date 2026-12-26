/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

/* Which four-character pieces of text a block of bytes contains.
 *
 * Every piece of four printable ASCII characters sets one bit of a hashed bit
 * map. A pattern holding a piece whose bit is clear is certainly absent, so a
 * search for it needs no pass over the data; a set bit proves nothing. Code and
 * tables add few pieces, which keeps the map sparse for files of any size. */
#ifndef XX_IO_TEXT_INDEX_H
#define XX_IO_TEXT_INDEX_H

#include "xxfclib/global/xx_global.h"
#include "xxfclib/rt/xx_rt.h"

#if defined(__aarch64__) || defined(_M_ARM64)
#define XX_IO_TEXT_INDEX_NEON
#include <arm_neon.h>
#elif defined(__SSE2__) || defined(_M_X64)
#define XX_IO_TEXT_INDEX_SSE2
#include <emmintrin.h>
#endif

#define XX_IO_TEXT_INDEX_BITS 22
#define XX_IO_TEXT_INDEX_BYTES ((size_t)1 << (XX_IO_TEXT_INDEX_BITS - 3))

static inline bool xx_io_text_index_is_text(uint8_t value)
{
    return (uint8_t)(value - 0x20U) < 0x5FU;
}

static inline uint32_t xx_io_text_index_hash(const uint8_t *piece)
{
    uint32_t value = (uint32_t)piece[0] | (uint32_t)piece[1] << 8 | (uint32_t)piece[2] << 16 | (uint32_t)piece[3] << 24;
    return (uint32_t)(value * 2654435761U) >> (32 - XX_IO_TEXT_INDEX_BITS);
}

static inline void xx_io_text_index_add(uint8_t *index, const uint8_t *piece)
{
    uint32_t hash = xx_io_text_index_hash(piece);
    index[hash >> 3] |= (uint8_t)(1U << (hash & 7U));
}

/* index holds XX_IO_TEXT_INDEX_BYTES zero bytes. */
static inline void xx_io_text_index_build(uint8_t *index, const uint8_t *data, size_t size)
{
    size_t i = 0;
    unsigned run = 0;

    /* Each round takes the 16 pieces starting in one block; the last of them
     * ends three bytes into the next. */
#if defined(XX_IO_TEXT_INDEX_NEON)
    if (xx_is_neon_enabled()) {
        const uint8x16_t first = vdupq_n_u8(0x20), count = vdupq_n_u8(0x5F);
        for (; size - i >= 32; i += 16) {
            uint8x16_t here = vcltq_u8(vsubq_u8(vld1q_u8(data + i), first), count);
            uint8x16_t next = vcltq_u8(vsubq_u8(vld1q_u8(data + i + 16), first), count);
            uint8x16_t starts = vandq_u8(vandq_u8(here, vextq_u8(here, next, 1)), vandq_u8(vextq_u8(here, next, 2), vextq_u8(here, next, 3)));
            uint8x8_t packed = vshrn_n_u16(vreinterpretq_u16_u8(starts), 4);
            uint64_t bits = vget_lane_u64(vreinterpret_u64_u8(packed), 0);
            size_t k;
            for (k = i; bits; bits >>= 4, ++k) {
                if (bits & 15U) xx_io_text_index_add(index, data + k);
            }
        }
    }
#elif defined(XX_IO_TEXT_INDEX_SSE2)
    if (xx_is_sse2_enabled()) {
        /* Biased to signed values: 0x20..0x7E becomes the lowest 0x5F ones. */
        const __m128i bias = _mm_set1_epi8((char)0x60), limit = _mm_set1_epi8((char)(-128 + 0x5F));
        for (; size - i >= 32; i += 16) {
            __m128i here = _mm_cmplt_epi8(_mm_add_epi8(_mm_loadu_si128((const __m128i *)(const void *)(data + i)), bias), limit);
            __m128i next = _mm_cmplt_epi8(_mm_add_epi8(_mm_loadu_si128((const __m128i *)(const void *)(data + i + 16)), bias), limit);
            uint32_t text = (uint32_t)_mm_movemask_epi8(here) | (uint32_t)_mm_movemask_epi8(next) << 16;
            uint32_t bits = text & text >> 1 & text >> 2 & text >> 3 & 0xFFFFU;
            size_t k;
            for (k = i; bits; bits >>= 1, ++k) {
                if (bits & 1U) xx_io_text_index_add(index, data + k);
            }
        }
    }
#endif
    for (; i < size; ++i) {
        run = xx_io_text_index_is_text(data[i]) ? run + (run < 4U) : 0;
        if (run == 4U) xx_io_text_index_add(index, data + i - 3);
    }
}

/* Whether the pattern has a piece of text the indexed bytes do not contain. */
static inline bool xx_io_text_index_lacks(const uint8_t *index, const uint8_t *pattern, size_t size)
{
    size_t i;
    unsigned run = 0;
    for (i = 0; i < size; ++i) {
        run = xx_io_text_index_is_text(pattern[i]) ? run + (run < 4U) : 0;
        if (run == 4U) {
            uint32_t hash = xx_io_text_index_hash(pattern + i - 3);
            if (!(index[hash >> 3] >> (hash & 7U) & 1U)) return true;
        }
    }
    return false;
}

#endif /* XX_IO_TEXT_INDEX_H */
