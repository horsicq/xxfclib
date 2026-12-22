/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * PAQ8L level 0, written from a prose description of the format. At level 0
 * no model or arithmetic coder runs: the archive stores the bytes in frames.
 * The encoder still runs its data-type detector, so x86 code arrives in
 * type-2 frames with transformed CALL/JMP operands; that transform is undone
 * here. Frames written by the original never span two members.
 */

#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/algo/paq8l_store/xx_paq8l_store.h"

#define XX_PAQ8L_FRAME_PLAIN 0U
#define XX_PAQ8L_FRAME_JPEG 1U
#define XX_PAQ8L_FRAME_X86 2U

static uint32_t xx_paq8l_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24U) | ((uint32_t)p[1] << 16U) | ((uint32_t)p[2] << 8U) | (uint32_t)p[3];
}

/* Inverse E8/E9 transform of one segment, left to right and in place: a test
 * at index k sees the already restored values of earlier indices, and the
 * newest byte of the window (the 00/FF sign byte) is always still raw. The
 * 65536-byte units count from the segment start; begin is the segment's
 * offset inside its plain file and only enters the subtraction. */
static void xx_paq8l_unx86(uint8_t *seg, uint32_t len, uint32_t begin)
{
    uint32_t k;
    for (k = 4U; k < len; ++k) {
        uint8_t op = seg[k - 4U], top = seg[k];
        uint32_t a;
        if ((op != 0xE8U && op != 0xE9U) || (top != 0x00U && top != 0xFFU) || ((k - 4U) >> 16U) != (k >> 16U)) continue;
        a = (uint32_t)seg[k - 3U] | ((uint32_t)seg[k - 2U] << 8U) | ((uint32_t)seg[k - 1U] << 16U) | ((uint32_t)top << 24U);
        a = a - (k + 1U) - begin;
        a &= UINT32_C(0x01FFFFFF); /* keep 25 bits, sign-extend bit 24 */
        if (a & UINT32_C(0x01000000)) a |= UINT32_C(0xFE000000);
        seg[k - 3U] = (uint8_t)a;
        seg[k - 2U] = (uint8_t)(a >> 8U);
        seg[k - 1U] = (uint8_t)(a >> 16U);
        seg[k] = (uint8_t)(a >> 24U);
    }
}

bool xx_paq8l_store_decode(const uint8_t *input, size_t input_size, uint8_t *output, size_t output_size,
                           const uint32_t *member_sizes, size_t member_count, xx_pd_struct *pd)
{
    size_t in = 0U, out = 0U, member = 0U, member_end;
    if ((input_size && !input) || (output_size && !output) || (member_count && !member_sizes)) return false;
    if (member_count) {
        /* The member sizes must tile the output exactly. */
        size_t i, sum = 0U;
        for (i = 0U; i < member_count; ++i) {
            if (member_sizes[i] > output_size - sum) return false;
            sum += member_sizes[i];
        }
        if (sum != output_size) return false;
        member_end = member_sizes[0];
    } else {
        member_end = output_size;
    }
    while (out < output_size) {
        unsigned type;
        uint32_t len;
        if (pd && xx_pd_is_stopped(pd)) return false;
        /* Empty members own no frame: step to the member that holds the next byte. */
        while (member_count && out == member_end && member + 1U < member_count) member_end += member_sizes[++member];
        if (input_size - in < 5U) return false;
        type = input[in];
        len = xx_paq8l_be32(input + in + 1U);
        in += 5U;
        /* Stricter than the original program, which skips empty frames, reads a
         * negative length as 1 and copies unknown types; its encoder writes none
         * of those. */
        if (type > XX_PAQ8L_FRAME_X86 || !len || (len & UINT32_C(0x80000000))) return false;
        if (len > member_end - out) return false; /* also bounds the output */
        if (type == XX_PAQ8L_FRAME_X86) {
            uint32_t begin;
            if (input_size - in < 8U || xx_paq8l_be32(input + in) != len) return false;
            begin = xx_paq8l_be32(input + in + 4U);
            in += 8U;
            if (len > input_size - in) return false;
            xx_rt_memcpy(output + out, input + in, len);
            xx_paq8l_unx86(output + out, len, begin);
        } else {
            if (len > input_size - in) return false;
            xx_rt_memcpy(output + out, input + in, len);
        }
        in += len;
        out += len;
    }
    return in == input_size && !(pd && xx_pd_is_stopped(pd));
}
