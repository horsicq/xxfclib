/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * aPLib decode as the packer-embedded x86 depacker executes it. The control
 * flow below mirrors that depacker instruction for instruction (validated
 * against ANDpakk2 0.06/0.18 streams and the emulator's own step trace of the
 * same loaders): the add/adc bit reader with the carry folded into the next
 * tag byte, the gamma-coded distance loop, the two-bit/RLE length build, the
 * far-match length adjustment through cmp ebp,-0x500, and the inverted
 * end marker. A plain MSB-first tag reader mis-reads these streams as soon
 * as the buffer empties with a carry pending, so the quirk is reproduced.
 */
#include "xxfclib/algo/aplib/xx_aplib.h"

#include <stdint.h>
#include <string.h>

#define XX_APLIB_MAX_OUTPUT ((size_t)UINT32_C(0x40000000))
#define XX_APLIB_MIN_DISTANCE 0x500U
#define XX_APLIB_SHORT_SENTINEL 0xFFFFFB00U

typedef struct xx_aplib_bits_s {
    const uint8_t *input;
    size_t input_size;
    size_t input_cursor;
    uint8_t bitbuf;
    unsigned carry; /* CF as the depacker leaves it for the next consumer */
    int failed;
} xx_aplib_bits;

/* add bl,bl / mov bl,[esi] / inc esi / adc bl,bl */
static int xx_aplib_bit(xx_aplib_bits *bits)
{
    bits->carry = (bits->bitbuf >> 7) & 1u;
    bits->bitbuf = (uint8_t)((bits->bitbuf << 1) & 0xFFu);
    if (bits->bitbuf != 0u) return (int)bits->carry;
    if (bits->input_cursor >= bits->input_size) {
        bits->failed = 1;
        bits->carry = 0u;
        return 0;
    }
    {
        uint8_t loaded = bits->input[bits->input_cursor++];
        bits->bitbuf = (uint8_t)(((unsigned)loaded * 2u + bits->carry) & 0xFFu);
        bits->carry = (loaded >> 7) & 1u;
    }
    return (int)bits->carry;
}

static uint32_t xx_aplib_adc32(uint32_t value, unsigned carry, unsigned *carry_out)
{
    uint32_t result = value * 2u + carry;
    *carry_out = (value >> 31) & 1u;
    return result;
}

XXFC_API bool xx_aplib_decompress(const uint8_t *input, size_t input_size, uint8_t *output, size_t output_capacity, size_t *written)
{
    xx_aplib_bits bits;
    uint8_t first;
    uint32_t distance_register = 0xFFFFFFFFu; /* ebp after 'or ebp,-1' */
    uint32_t length_register = 0;              /* ecx after 'xor ecx,ecx' */
    size_t done = 0;
    if (written) *written = 0;
    if (!input || !output || !input_size || !output_capacity || output_capacity > XX_APLIB_MAX_OUTPUT) return false;
    memset(&bits, 0, sizeof(bits));
    bits.input = input;
    bits.input_size = input_size;
    /* Entry: stc, then the refill loads the first byte with the carry set. */
    first = bits.input[bits.input_cursor++];
    bits.bitbuf = (uint8_t)(((unsigned)first * 2u + 1u) & 0xFFu);
    bits.carry = (first >> 7) & 1u;
    for (;;) {
        if (bits.failed) return false;
        if (bits.carry) {
            /* Literal: movsb. */
            if (bits.input_cursor >= bits.input_size || done >= output_capacity) return false;
            output[done++] = bits.input[bits.input_cursor++];
        } else {
            /* Gamma-coded token. */
            uint32_t gamma = 1;
            unsigned ignored;
            for (;;) {
                int bit = xx_aplib_bit(&bits);
                gamma = xx_aplib_adc32(gamma, (unsigned)bit, &ignored);
                if (bits.failed) return false;
                if (xx_aplib_bit(&bits)) break; /* jb done: the token bit ends the gamma loop */
                gamma -= 1u;
                gamma = xx_aplib_adc32(gamma, (unsigned)xx_aplib_bit(&bits), &ignored);
                if (bits.failed) return false;
            }
            if (gamma < 3u) {
                /* Short form: one more bit feeds the length build directly. */
                (void)xx_aplib_bit(&bits);
                if (bits.failed) return false;
            } else {
                /* Long form: shl eax,8; lodsb; xor eax,-1; je end; sar eax,1. */
                uint32_t combined;
                int32_t signed_value;
                if (bits.input_cursor >= bits.input_size) return false;
                combined = (((gamma - 3u) & 0x00FFFFFFu) << 8) | bits.input[bits.input_cursor++];
                combined ^= 0xFFFFFFFFu;
                if (combined == 0u) { /* end marker */
                    if (written) *written = done;
                    return true;
                }
                bits.carry = combined & 1u; /* sar leaves the low bit in CF */
                signed_value = (int32_t)combined;
                distance_register = (uint32_t)(signed_value >> 1);
            }
            /* Length: adc ecx,ecx on the live carry, then a bit, then either
             * the RLE run or a direct match. ecx is zero here: the previous
             * rep movsb consumed it. */
            length_register = length_register * 2u + bits.carry;
            length_register = length_register * 2u + (uint32_t)xx_aplib_bit(&bits);
            if (bits.failed) return false;
            if (length_register == 0u) {
                length_register = 1u; /* inc ecx */
                for (;;) {
                    length_register = length_register * 2u + (uint32_t)xx_aplib_bit(&bits);
                    if (bits.failed) return false;
                    if (xx_aplib_bit(&bits)) break; /* jae leaves the loop on CF set */
                    if (bits.failed) return false;
                }
                length_register += 2u; /* add ecx,2 */
            }
            /* cmp ebp,0xfffffb00; adc ecx,1: far matches copy one byte less. */
            length_register += 1u + (distance_register < XX_APLIB_SHORT_SENTINEL ? 1u : 0u);
            {
                int32_t offset = (int32_t)distance_register;
                size_t source;
                uint32_t count = length_register;
                if (count > output_capacity - done) return false;
                source = (size_t)((int64_t)done + offset);
                if (offset < 0 && source >= done) return false; /* underflow */
                if (offset > 0 && source >= done) return false; /* aPLib offsets are backwards only */
                while (count-- != 0u) {
                    if (source >= done) return false;
                    output[done] = output[source];
                    ++done;
                    ++source;
                }
            }
            length_register = 0u; /* rep movsb leaves ecx at zero */
        }
        /* L_after: fetch the next literal flag. */
        (void)xx_aplib_bit(&bits);
    }
}
