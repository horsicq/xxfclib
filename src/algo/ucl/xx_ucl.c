/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * NRV2B / NRV2D / NRV2E stream decoders, written from the stream grammar.
 *
 * A stream is a sequence of control bits interleaved with whole bytes. The
 * bits are taken MSB first from a refillable buffer of 8, 16 or 32 bits
 * (little-endian words); literal bytes and the low offset byte are taken
 * from the same input cursor, between the refills.
 *
 *   1 bit  = 1 : one literal byte follows.
 *   1 bit  = 0 : a match.
 *     offset prefix "m_off", starting at 1:
 *       2B:    repeat { m_off = m_off*2 + bit } until bit == 1
 *       2D/2E: repeat { m_off = m_off*2 + bit; if bit == 1 stop;
 *                       m_off = (m_off-1)*2 + bit }
 *     m_off == 2 : reuse the previous offset (2D/2E: one more bit is the
 *                  first length bit).
 *     otherwise  : m_off = (m_off-3)*256 + next byte; 0xffffffff ends the
 *                  stream. 2B: offset = m_off + 1.
 *                  2D/2E: first length bit = ~m_off & 1, offset = (m_off>>1)+1.
 *     length:
 *       2B/2D: m_len = (first)*2 + bit; if 0: gamma code from 1, then +2.
 *       2E:    first set   : m_len = 1 + bit
 *              else bit set: m_len = 3 + bit
 *              else        : gamma code from 1, then +3.
 *     one more byte when the offset is far (2B: > 0xd00, 2D/2E: > 0x500);
 *     the match copies m_len + 1 bytes, possibly overlapping.
 */
#include "xxfclib/algo/ucl/xx_ucl.h"

#include <stdint.h>

typedef struct xx_ucl_bits_s {
    const uint8_t *input;
    size_t size, cursor;
    uint32_t buffer;
    unsigned count; /* 32-bit width: bits left in buffer */
    unsigned width;
    bool failed;
} xx_ucl_bits;

static unsigned xx_ucl_byte(xx_ucl_bits *b)
{
    if (b->cursor >= b->size) {
        b->failed = true;
        return 0;
    }
    return b->input[b->cursor++];
}

static unsigned xx_ucl_bit(xx_ucl_bits *b)
{
    if (b->width == 8U) {
        /* A sentinel bit follows the eight data bits; when only the sentinel
         * is left the next byte is loaded. */
        if (b->buffer & 0x7fU) b->buffer <<= 1;
        else b->buffer = (uint32_t)xx_ucl_byte(b) * 2U + 1U;
        return (unsigned)((b->buffer >> 8) & 1U);
    }
    if (b->width == 16U) {
        b->buffer <<= 1;
        if (!(b->buffer & 0xffffU)) {
            uint32_t lo = xx_ucl_byte(b), hi = xx_ucl_byte(b);
            b->buffer = (lo | (hi << 8)) * 2U + 1U;
        }
        return (unsigned)((b->buffer >> 16) & 1U);
    }
    if (!b->count) {
        uint32_t b0 = xx_ucl_byte(b), b1 = xx_ucl_byte(b), b2 = xx_ucl_byte(b), b3 = xx_ucl_byte(b);
        b->buffer = b0 | (b1 << 8) | (b2 << 16) | (b3 << 24);
        b->count = 32U;
    }
    return (unsigned)((b->buffer >> --b->count) & 1U);
}

bool xx_ucl_decompress(xx_ucl_method method, unsigned bit_width, const uint8_t *input, size_t input_size, uint8_t *output, size_t output_capacity, size_t *written,
                       size_t *consumed)
{
    xx_ucl_bits bits;
    size_t out = 0;
    uint32_t last_offset = 1;
    if (written) *written = 0;
    if (consumed) *consumed = 0;
    if (!input || (!output && output_capacity) || (bit_width != 8U && bit_width != 16U && bit_width != 32U) ||
        (method != XX_UCL_NRV2B && method != XX_UCL_NRV2D && method != XX_UCL_NRV2E))
        return false;
    bits.input = input;
    bits.size = input_size;
    bits.cursor = 0;
    bits.buffer = 0;
    bits.count = 0;
    bits.width = bit_width;
    bits.failed = false;
    for (;;) {
        uint32_t m_off = 1, m_len;
        size_t from, count;
        while (xx_ucl_bit(&bits)) {
            unsigned literal = xx_ucl_byte(&bits);
            if (bits.failed || out >= output_capacity) return false;
            output[out++] = (uint8_t)literal;
        }
        if (bits.failed) return false;
        /* Offset prefix. The 32-bit accumulator cannot be left to wrap: a
         * prefix past 24 significant bits addresses nothing in a 4 GiB file. */
        for (;;) {
            m_off = m_off * 2U + xx_ucl_bit(&bits);
            if (bits.failed || m_off > UINT32_C(0x00ffffff) + 3U) return false;
            if (xx_ucl_bit(&bits)) break;
            if (method != XX_UCL_NRV2B) m_off = (m_off - 1U) * 2U + xx_ucl_bit(&bits);
            if (bits.failed) return false;
        }
        if (bits.failed) return false;
        if (m_off == 2U) {
            m_off = last_offset;
            m_len = method == XX_UCL_NRV2B ? 0U : xx_ucl_bit(&bits);
        } else {
            m_off = (m_off - 3U) * 256U + xx_ucl_byte(&bits);
            if (bits.failed) return false;
            if (m_off == UINT32_C(0xffffffff)) break;
            if (method == XX_UCL_NRV2B) {
                m_len = 0U;
                ++m_off;
            } else {
                m_len = (m_off ^ UINT32_C(0xffffffff)) & 1U;
                m_off = (m_off >> 1) + 1U;
            }
            last_offset = m_off;
        }
        if (method == XX_UCL_NRV2E) {
            if (m_len) m_len = 1U + xx_ucl_bit(&bits);
            else if (xx_ucl_bit(&bits)) m_len = 3U + xx_ucl_bit(&bits);
            else {
                m_len = 1U;
                do {
                    m_len = m_len * 2U + xx_ucl_bit(&bits);
                    if (bits.failed || m_len > UINT32_C(0x7fffffff)) return false;
                } while (!xx_ucl_bit(&bits));
                m_len += 3U;
            }
        } else {
            if (method == XX_UCL_NRV2B) m_len = xx_ucl_bit(&bits);
            m_len = m_len * 2U + xx_ucl_bit(&bits);
            if (!m_len) {
                m_len = 1U;
                do {
                    m_len = m_len * 2U + xx_ucl_bit(&bits);
                    if (bits.failed || m_len > UINT32_C(0x7fffffff)) return false;
                } while (!xx_ucl_bit(&bits));
                m_len += 2U;
            }
        }
        if (bits.failed) return false;
        if (m_off > (method == XX_UCL_NRV2B ? 0xd00U : 0x500U)) ++m_len;
        count = (size_t)m_len + 1U;
        if (m_off > out || count > output_capacity - out) return false;
        from = out - m_off;
        /* Byte by byte: the source may overlap the bytes being written. */
        while (count--) output[out++] = output[from++];
    }
    if (written) *written = out;
    if (consumed) *consumed = bits.cursor;
    return true;
}
