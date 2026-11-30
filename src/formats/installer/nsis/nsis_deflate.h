/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * NSIS raw DEFLATE omits NLEN in stored blocks. The shared RFC1951 decoder
 * cannot decode those blocks. This bounded decoder retains a 32 KiB window
 * and writes directly to the existing temporary device; no new dependency. */
#ifndef NSIS_DEFLATE_H
#define NSIS_DEFLATE_H
typedef struct ns_huffman {
    uint16_t count[16], first[16], index[16], symbol[288];
} ns_huffman;
static bool ns_huffman_init(ns_huffman *h, const uint8_t *length, unsigned n)
{
    unsigned i, code = 0, at = 0, next[16];
    xx_mem_zero(h, sizeof(*h));
    if (n > 288U) return false;
    for (i = 0; i < n; ++i) {
        if (length[i] > 15U) return false;
        if (length[i]) ++h->count[length[i]];
    }
    for (i = 1; i <= 15U; ++i) {
        code = (code + h->count[i - 1U]) << 1U;
        if (code + h->count[i] > (1U << i)) return false;
        h->first[i] = (uint16_t)code;
        h->index[i] = (uint16_t)at;
        next[i] = at;
        at += h->count[i];
    }
    for (i = 0; i < n; ++i)
        if (length[i]) h->symbol[next[length[i]]++] = (uint16_t)i;
    return true;
}
static bool ns_huffman_get(ac_bits *bits, const ns_huffman *h, unsigned *value)
{
    unsigned code = 0, width;
    for (width = 1; width <= 15U; ++width) {
        code = (code << 1U) | ac_bits_get(bits, 1U);
        if (bits->failed) return false;
        if (code >= h->first[width] && code - h->first[width] < h->count[width]) {
            *value = h->symbol[h->index[width] + code - h->first[width]];
            return true;
        }
    }
    return false;
}
typedef struct ns_window {
    uint8_t ring[32768];
    uint64_t total;
    xx_io_device *dst;
    ac_blob *blob;
} ns_window;
static bool ns_window_put(ns_window *w, uint8_t value)
{
    w->ring[(unsigned)(w->total & 32767U)] = value;
    ++w->total;
    if (!(w->total & 32767U))
        return ac_poll(w->blob) && (!w->dst || xx_io_write(w->dst, w->ring, sizeof(w->ring)) == (ssize_t)sizeof(w->ring));
    return true;
}
static bool ns_inflate_variant(ac_blob *b, const uint8_t *in, uint32_t packed, xx_io_device *dst, uint64_t *total, bool standard)
{
    static const uint16_t lengths[29] = {3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,35,43,51,59,67,83,99,115,131,163,195,227,258};
    static const uint8_t length_bits[29] = {0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,3,3,3,3,4,4,4,4,5,5,5,5,0};
    static const uint16_t distances[30] = {1,2,3,4,5,7,9,13,17,25,33,49,65,97,129,193,257,385,513,769,1025,1537,2049,3073,4097,6145,8193,12289,16385,24577};
    static const uint8_t distance_bits[30] = {0,0,0,0,1,1,2,2,3,3,4,4,5,5,6,6,7,7,8,8,9,9,10,10,11,11,12,12,13,13};
    static const uint8_t order[19] = {16,17,18,0,8,7,9,6,10,5,11,4,12,3,13,2,14,1,15};
    ns_window w;
    ac_bits bits;
    ns_huffman lit, dist, codes;
    uint8_t widths[320], cl[19];
    unsigned final, kind, i, nl, nd, nc, sym, count, value, length, distance;
    xx_mem_zero(&w, sizeof(w));
    xx_mem_zero(&bits, sizeof(bits));
    w.dst = dst;
    w.blob = b;
    bits.p = in;
    bits.n = packed;
    bits.lsb = true;
    *total = 0;
    do {
        if (!ac_poll(b)) return false;
        final = ac_bits_get(&bits, 1U);
        kind = ac_bits_get(&bits, 2U);
        if (bits.failed) return false;
        if (!kind) {
            bits.bit = (bits.bit + 7U) & ~UINT64_C(7);
            count = ac_bits_get(&bits, 16U); /* NSIS has LEN only, no NLEN. */
            if (standard && ac_bits_get(&bits, 16U) != (count ^ 0xFFFFU)) return false;
            if (bits.failed || bits.bit > (uint64_t)packed * 8U || count > ((uint64_t)packed * 8U - bits.bit) / 8U) return false;
            for (i = 0; i < count; ++i)
                if (!ns_window_put(&w, (uint8_t)ac_bits_get(&bits, 8U))) return false;
        } else if (kind == 1U || kind == 2U) {
            if (kind == 1U) {
                for (i = 0; i < 288U; ++i) widths[i] = (uint8_t)(i < 144U ? 8U : i < 256U ? 9U : i < 280U ? 7U : 8U);
                if (!ns_huffman_init(&lit, widths, 288U)) return false;
                xx_rt_memset(widths, 5, 32U);
                if (!ns_huffman_init(&dist, widths, 32U)) return false;
            } else {
                nl = ac_bits_get(&bits, 5U) + 257U;
                nd = ac_bits_get(&bits, 5U) + 1U;
                nc = ac_bits_get(&bits, 4U) + 4U;
                if (bits.failed || nl > 286U) return false;
                xx_mem_zero(cl, sizeof(cl));
                for (i = 0; i < nc; ++i) cl[order[i]] = (uint8_t)ac_bits_get(&bits, 3U);
                if (bits.failed || !ns_huffman_init(&codes, cl, 19U)) return false;
                i = 0;
                while (i < nl + nd) {
                    if (!ns_huffman_get(&bits, &codes, &sym)) return false;
                    if (sym < 16U) widths[i++] = (uint8_t)sym;
                    else {
                        if (sym == 16U) {
                            if (!i) return false;
                            count = ac_bits_get(&bits, 2U) + 3U;
                            value = widths[i - 1U];
                        } else {
                            count = ac_bits_get(&bits, sym == 17U ? 3U : 7U) + (sym == 17U ? 3U : 11U);
                            value = 0;
                        }
                        if (bits.failed || count > nl + nd - i) return false;
                        while (count--) widths[i++] = (uint8_t)value;
                    }
                }
                if (!widths[256] || !ns_huffman_init(&lit, widths, nl) || !ns_huffman_init(&dist, widths + nl, nd)) return false;
            }
            for (;;) {
                if (!ns_huffman_get(&bits, &lit, &sym)) return false;
                if (sym < 256U) {
                    if (!ns_window_put(&w, (uint8_t)sym)) return false;
                } else if (sym == 256U) break;
                else {
                    if (sym > 285U) return false;
                    length = lengths[sym - 257U] + ac_bits_get(&bits, length_bits[sym - 257U]);
                    if (bits.failed || !ns_huffman_get(&bits, &dist, &sym) || sym >= 30U) return false;
                    distance = distances[sym] + ac_bits_get(&bits, distance_bits[sym]);
                    if (bits.failed || distance > w.total) return false;
                    while (length--)
                        if (!ns_window_put(&w, w.ring[(unsigned)((w.total - distance) & 32767U)])) return false;
                }
            }
        } else return false;
    } while (!final);
    if (bits.failed || (bits.bit + 7U) / 8U != packed || !ac_poll(b)) return false;
    count = (unsigned)(w.total & 32767U);
    if (dst && count && xx_io_write(dst, w.ring, count) != (ssize_t)count) return false;
    *total = w.total;
    return true;
}
static bool ns_inflate(ac_blob *b, const uint8_t *in, uint32_t packed, xx_io_device *dst, uint64_t *total)
{
    uint64_t decoded = 0;
    /* Preserve RFC1951 streams accepted by the old reader. Validate first
     * without writing, so failure cannot leave partial bytes in the store. */
    if (ns_inflate_variant(b, in, packed, NULL, &decoded, true)) {
        size_t consumed = 0;
        if (!xx_deflate_unpack_memory_to_device_ex(in, packed, dst, &consumed, false, b->pd) || consumed != packed) return false;
        *total = decoded;
        return true;
    }
    return ns_inflate_variant(b, in, packed, dst, total, false);
}
#endif
