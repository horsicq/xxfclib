/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * GRZipII block transforms, written from a prose description of the format:
 * the three sort-transform inverses (BWT with a virtual end symbol, classic
 * rotation BWT, order-4 sort transform), the LZP inverse and the record /
 * delta filter inverses. All work in caller-provided memory.
 */

#include "xxfclib/rt/xx_rt.h"
#include "xx_grzip_codec_internal.h"

#define XX_GRZ_ROW_LIMIT ((uint32_t)1U << 23) /* rows and counters are packed into 23 bits */

/* BWT over the text plus a virtual end symbol smaller than every byte: n + 1
 * rows, row 0 is the empty suffix, the column omits row `primary` (the whole
 * text). Each table word holds the successor row and the byte of one row. */
bool xx_grzip_unbwt_strong(uint8_t *buf, uint32_t n, uint32_t primary, uint32_t *table)
{
    uint32_t first[256], count[256], i, sum, row;
    unsigned c;
    if (!n || n >= XX_GRZ_ROW_LIMIT || primary < 1U || primary > n) return false;
    xx_rt_memset(count, 0, sizeof(count));
    for (i = 0U; i < n; ++i) ++count[buf[i]];
    sum = 1U;
    for (c = 0U; c < 256U; ++c) {
        first[c] = sum;
        sum += count[c];
    }
    for (i = 0U; i < n; ++i) {
        c = buf[i];
        table[i < primary ? i : i + 1U] = (first[c]++ << 8U) | c;
    }
    table[primary] = 0U; /* never read: the walk rejects this row */
    row = 0U;
    for (i = n; i-- > 0U;) {
        uint32_t entry;
        if (row == primary) return false;
        entry = table[row];
        buf[i] = (uint8_t)entry;
        row = entry >> 8U; /* 1..n by construction */
    }
    return row == primary;
}

/* Rotation-based BWT without an end symbol: n rows, the walk starts at `primary`. */
bool xx_grzip_unbwt_fast(uint8_t *buf, uint32_t n, uint32_t primary, uint32_t *table)
{
    uint32_t first[256], count[256], i, sum, row;
    unsigned c;
    if (!n || n >= XX_GRZ_ROW_LIMIT || primary >= n) return false;
    xx_rt_memset(count, 0, sizeof(count));
    for (i = 0U; i < n; ++i) ++count[buf[i]];
    sum = 0U;
    for (c = 0U; c < 256U; ++c) {
        first[c] = sum;
        sum += count[c];
    }
    for (i = 0U; i < n; ++i) {
        c = buf[i];
        table[i] = (first[c]++ << 8U) | c;
    }
    row = primary;
    for (i = n; i-- > 0U;) {
        uint32_t entry = table[row];
        buf[i] = (uint8_t)entry;
        row = entry >> 8U; /* 0..n-1 by construction */
    }
    return true;
}

/* Order-4 sort transform: rows are ordered by a 4-byte context only, equal
 * contexts keep text order. The column and its sorted form give the order-1
 * ranges; pair counts give the order-2 ranges; mapping every range through
 * the column gives the order-3 group starts; inside an order-3 group all rows
 * with the same column byte share one counter that hands out the rows of
 * their common order-4 successor group in sequence.
 * Table word: bit 31 = indirect, bits 8..30 = counter (direct row) or the
 * direct row referred to (indirect row), bits 0..7 = the column byte. */
bool xx_grzip_unst4(uint8_t *buf, uint32_t n, uint32_t primary, uint32_t *table, uint32_t *pairs)
{
    uint32_t start[256], count[256], ptr[256], stamp[256], last_direct[256];
    bool has_direct[256];
    uint32_t i, sum, row, group, range_id;
    unsigned c, lead;
    if (!n || n >= XX_GRZ_ROW_LIMIT || primary > n) return false;
    xx_rt_memset(count, 0, sizeof(count));
    for (i = 0U; i < n; ++i) ++count[buf[i]];
    sum = 0U;
    for (c = 0U; c < 256U; ++c) {
        start[c] = sum;
        sum += count[c];
    }
    /* Pair counts: column byte followed by the leading (sorted) byte of the row. */
    xx_rt_memset(pairs, 0, 65536U * sizeof(uint32_t));
    i = 0U;
    for (lead = 0U; lead < 256U; ++lead) {
        uint32_t end = start[lead] + count[lead];
        for (; i < end; ++i) ++pairs[((uint32_t)buf[i] << 8U) | lead];
    }
    /* Group starts: within one order-2 range the first row carrying byte c
     * opens a new order-3 group at c's running pointer. */
    xx_rt_memset(table, 0, (size_t)n * sizeof(uint32_t));
    xx_rt_memset(stamp, 0, sizeof(stamp));
    xx_rt_memcpy(ptr, start, sizeof(ptr));
    range_id = 0U;
    row = 0U;
    for (i = 0U; i < 65536U; ++i) {
        uint32_t end = row + pairs[i]; /* the pair counts sum to n */
        if (end == row) continue;
        ++range_id;
        for (; row < end; ++row) {
            c = buf[row];
            if (stamp[c] != range_id) {
                stamp[c] = range_id;
                table[ptr[c]] = 1U;
            }
            ++ptr[c];
        }
    }
    /* Links. */
    xx_rt_memcpy(ptr, start, sizeof(ptr));
    xx_rt_memset(has_direct, 0, sizeof(has_direct));
    xx_rt_memset(last_direct, 0, sizeof(last_direct));
    group = 0U;
    for (i = 0U; i < n; ++i) {
        c = buf[i];
        if (table[i]) group = i;
        if (!has_direct[c] || last_direct[c] < group) {
            table[i] = (ptr[c] << 8U) | c;
            has_direct[c] = true;
            last_direct[c] = i;
        } else {
            table[i] = UINT32_C(0x80000000) | (last_direct[c] << 8U) | c;
        }
        ++ptr[c];
    }
    /* Walk, front to back: the row left only supplies the counter, the byte
     * written is that of the row arrived at. Start index n acts like row 0. */
    row = primary == n ? 0U : primary;
    for (i = 0U; i < n; ++i) {
        uint32_t entry = table[row], direct = row, next;
        if (entry & UINT32_C(0x80000000)) {
            direct = (entry >> 8U) & (XX_GRZ_ROW_LIMIT - 1U);
            entry = table[direct];
        }
        next = (entry >> 8U) & (XX_GRZ_ROW_LIMIT - 1U);
        if (next >= n) return false; /* also keeps every counter inside 23 bits */
        table[direct] = entry + 0x100U;
        row = next;
        buf[i] = (uint8_t)table[row];
    }
    return true;
}

/* LZP: a hash of the last four bytes predicts one earlier position. When the
 * slot is occupied the stream carries either a literal or 0xF2 + length bytes
 * (0xF2 0x0C = a literal 0xF2); when it is empty the byte is a plain literal.
 * The slot is replaced by the current position in every step. */
bool xx_grzip_unlzp(const uint8_t *in, uint32_t in_size, uint8_t *out, uint32_t out_size, unsigned parameter, uint32_t *table)
{
    unsigned hash_bits = 3U + (parameter & 0x0FU);
    uint32_t mask = ((uint32_t)1U << hash_bits) - 1U, min_length = 2U + 3U * ((parameter >> 4U) & 0x0FU);
    uint32_t ip = 4U, op = 4U, ctx;
    if (in_size < 4U || out_size < 4U) return false;
    xx_rt_memset(table, 0, ((size_t)mask + 1U) * sizeof(uint32_t)); /* positions start at 4: 0 = empty */
    xx_rt_memcpy(out, in, 4U);
    ctx = ((uint32_t)in[0] << 24U) | ((uint32_t)in[1] << 16U) | ((uint32_t)in[2] << 8U) | (uint32_t)in[3];
    while (ip < in_size) {
        uint32_t h = ((ctx >> 15U) ^ ctx ^ (ctx >> 3U)) & mask, candidate = table[h];
        uint8_t t;
        table[h] = op;
        t = in[ip++];
        if (candidate && t == 0xF2U) {
            uint32_t length = 0U;
            uint8_t v;
            do {
                if (ip >= in_size) return false; /* input ends inside a length */
                v = in[ip++];
                length += (uint32_t)(v ^ 0x0CU);
                if (length > out_size) return false;
            } while (v == 0xF3U);
            if (length) {
                length += min_length - 1U;
                if (length > out_size - op) return false;
                while (length--) out[op++] = out[candidate++]; /* may overlap its own output */
                ctx = ((uint32_t)out[op - 4U] << 24U) | ((uint32_t)out[op - 3U] << 16U) | ((uint32_t)out[op - 2U] << 8U) | (uint32_t)out[op - 1U];
                continue;
            }
        }
        if (op >= out_size) return false;
        out[op++] = t;
        ctx = (ctx << 8U) | t;
    }
    return op == out_size;
}

/* Fold used by the delta filters: sign in bit 0 (odd = complement of the shifted value). */
static uint32_t xx_grz_unfold(uint32_t d, uint32_t mask)
{
    return ((d & 1U) ? ~(d >> 1U) : (d >> 1U)) & mask;
}

bool xx_grzip_unfilter(const uint8_t *b, uint8_t *out, uint32_t size, uint32_t type)
{
    uint32_t i, r, k = 0U;
    switch (type) {
    case 1U: /* 2-byte records stored as two planes */
    case 2U: { /* 4-byte records stored as four planes */
        uint32_t step = type == 1U ? 2U : 4U, plane;
        for (plane = 0U; plane < step; ++plane)
            for (i = plane; i < size; i += step) out[i] = b[k++];
        return true;
    }
    case 3U: { /* 16-bit delta: plane of high bytes, then plane of low bytes */
        uint32_t count = size / 2U, prev = 0U;
        for (r = 0U; r < count; ++r) {
            uint32_t d = ((uint32_t)b[r] << 8U) | (uint32_t)b[count + r];
            prev = (xx_grz_unfold(d, 0xFFFFU) + prev) & 0xFFFFU;
            out[2U * r] = (uint8_t)prev;
            out[2U * r + 1U] = (uint8_t)(prev >> 8U);
        }
        if (size & 1U) out[size - 1U] = b[size - 1U];
        return true;
    }
    case 4U: { /* 32-bit delta: planes in the order byte 3, byte 0, byte 1, byte 2 */
        uint32_t count = size / 4U, prev = 0U;
        for (r = 0U; r < count; ++r) {
            uint32_t d = ((uint32_t)b[r] << 24U) | ((uint32_t)b[3U * count + r] << 16U) | ((uint32_t)b[2U * count + r] << 8U) | (uint32_t)b[count + r];
            prev += xx_grz_unfold(d, UINT32_MAX);
            out[4U * r] = (uint8_t)prev;
            out[4U * r + 1U] = (uint8_t)(prev >> 8U);
            out[4U * r + 2U] = (uint8_t)(prev >> 16U);
            out[4U * r + 3U] = (uint8_t)(prev >> 24U);
        }
        for (i = 4U * count; i < size; ++i) out[i] = b[i];
        return true;
    }
    default:
        return false;
    }
}
