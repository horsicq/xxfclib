/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Aron Strandberg (gea-unpack format reference).
 * Copyright (c) 2006-2009 The Gentee Group. All rights reserved.
 * See LICENSE.gea-unpack and LICENSE.GENTEE for MIT permission notices. */
#include "xx_gentee_lzge.h"
#include <string.h>
#ifdef XX_GENTEE_PPM_STANDALONE
#include <stdlib.h>
#define xx_mem_alloc malloc
#define xx_mem_free free
#else
#include "xxfclib/memory/xx_memory.h"
#endif
#define LZ_ALPHABET 1157
#define LZ_NODES (LZ_ALPHABET * 2 + 2)
typedef struct lz_bits_s { const uint8_t *p; size_t n, bit; int error; } lz_bits;
typedef struct lz_tree_s { int left[LZ_NODES], right[LZ_NODES], root; } lz_tree;
static const unsigned lz_range[50] = {
    0,0,0,1,1,2,2,2,3,3,4,4,5,5,6,6,7,7,8,8,9,9,10,10,11,11,12,12,13,13,14,14,15,15,16,16,
    17,17,17,17,17,17,17,17,17,17,17,17,17,17 };
static unsigned lz_number(lz_bits *b, unsigned n)
{
    unsigned v = 0, i;
    if (n > 32 || b->bit > b->n * 8 || n > b->n * 8 - b->bit) { b->error = 1; return 0; }
    for (i = 0; i < n; ++i, ++b->bit)
        v |= (unsigned)((b->p[b->bit >> 3] >> (7 - (b->bit & 7))) & 1) << i;
    return v;
}
static int lz_normalize(lz_tree *t, const unsigned *depth, unsigned count)
{
    unsigned depths[LZ_NODES], i, nodes = count, d, j;
    int pending[65], left;
    memset(pending, 0xff, sizeof(pending));
    memcpy(depths, depth, count * sizeof(*depth));
    for (i = 0; i < count; ++i) { t->left[i] = -1; t->right[i] = -1; }
    for (i = 0; i < nodes; ++i) {
        d = depths[i];
        if (!d) continue;
        if (d > 64) return 0;
        if (pending[d] < 0) pending[d] = (int)i;
        else {
            left = pending[d]; pending[d] = -1;
            if (nodes >= LZ_NODES) return 0;
            t->left[nodes] = left; t->right[nodes] = (int)i;
            if (d == 1) {
                for (j = 1; j <= 64; ++j) if (pending[j] >= 0) return 0;
                for (j = i + 1; j < nodes; ++j) if (depths[j]) return 0;
                t->root = (int)nodes;
                return 1;
            }
            depths[nodes++] = d - 1;
        }
        depths[i] = 0;
    }
    if (pending[1] < 0) return 0;
    for (j = 2; j <= 64; ++j) if (pending[j] >= 0) return 0;
    t->left[nodes] = pending[1]; t->right[nodes] = -1; t->root = (int)nodes;
    return 1;
}
static int lz_symbol(lz_bits *b, const lz_tree *t, unsigned count)
{
    int p = t->root;
    unsigned i;
    for (i = 0; i < 65; ++i) {
        if (p < 0 || p >= LZ_NODES || b->error) return -1;
        if ((unsigned)p < count) return p;
        p = lz_number(b, 1) ? t->right[p] : t->left[p];
    }
    return -1;
}
static int lz_tree_read(lz_bits *b, lz_tree *t, unsigned count, unsigned *previous, int fixed)
{
    unsigned width, minimum, maximum, values[LZ_ALPHABET], depths[LZ_ALPHABET], preold[20];
    unsigned i = 0, v, old, run, k;
    int c;
    lz_tree pre;
    if (count > LZ_ALPHABET) return 0;
    width = lz_number(b, count < 32 ? 2 : 3) + 1;
    minimum = lz_number(b, width); maximum = minimum + lz_number(b, width);
    if (b->error || maximum > 64) return 0;
    if (fixed) for (i = 0; i < count; ++i) values[i] = lz_number(b, width);
    else {
        memset(preold, 0, sizeof(preold));
        if (!lz_tree_read(b, &pre, 20, preold, 1)) return 0;
        while (i < count) {
            c = lz_symbol(b, &pre, 20);
            if (c < 0) return 0;
            if (c <= 15) values[i++] = (unsigned)c;
            else if (c == 19) values[i++] = lz_number(b, width);
            else {
                if (c > 18) return 0;
                run = lz_number(b, (unsigned)(c - 15) * 2) + (c == 16 ? 4 : c == 17 ? 8 : 24);
                if (run > count - i) return 0;
                for (k = 0; k < run; ++k) values[i++] = 0;
            }
            if (b->error) return 0;
        }
    }
    for (i = 0; i < count; ++i) {
        v = values[i]; old = previous[i]; previous[i] = 0;
        if (v <= 15) { v = (v + old) % 16; previous[i] = v; }
        depths[i] = v ? v + minimum - 1 : 0;
        if (depths[i] > maximum) return 0;
    }
    return !b->error && lz_normalize(t, depths, count);
}
int xx_gentee_lzge(const uint8_t *src, size_t packed, const uint8_t *history, size_t hs,
                   uint8_t *out, size_t size, size_t *used)
{
    lz_bits bits;
    lz_tree *tree = NULL;
    unsigned maxbit = 0, ranges[50] = {0,0,0}, nr = 3, end = 2, i, j, count;
    unsigned lb[19] = {0,0,0,0,0,0,1,1,2,2,3,3,4,4,5,5,6,6,0};
    unsigned lengths[19], previous[LZ_ALPHABET], recent[3] = {3,4,5};
    unsigned code, slot, footer, length, offset;
    size_t total, p = 0, q;
    int value, ok = 0;
    if (used) *used = 0;
    if (!src || !out || !used || !size || size > 0x1000000U || hs > 0x1000000U || packed > 0x2000000U || (hs && !history)) return 0;
    total = size + hs;
    for (q = total; q; q >>= 1) ++maxbit;
    if (maxbit > 21) maxbit = 21;
    for (i = 3; i < 50; ++i) {
        ranges[nr++] = end; end += 1U << lz_range[i];
        if (end - 1 >= (1U << maxbit) - 1) break;
    }
    count = 257 + 18 * nr;
    if (count > LZ_ALPHABET) return 0;
    lb[18] = maxbit; end = 2;
    for (i = 0; i < 19; ++i) { lengths[i] = end; end += 1U << lb[i]; }
    memset(previous, 0, sizeof(previous));
    bits.p = src; bits.n = packed; bits.bit = 0; bits.error = 0;
    tree = (lz_tree *)xx_mem_alloc(sizeof(*tree));
    if (!tree) return 0;
    while (p < size) {
        if (!lz_tree_read(&bits, tree, count, previous, 0)) goto done;
        for (i = 0; i < 10000 && p < size; ++i) {
            value = lz_symbol(&bits, tree, count);
            if (value < 0) goto done;
            if (value < 256) { out[p++] = (uint8_t)value; continue; }
            code = (unsigned)value - 256;
            if (code == 18 * nr) { slot = 18; footer = 0; }
            else { slot = code % 18; footer = code / 18; }
            if (footer >= nr) goto done;
            length = lengths[slot] + lz_number(&bits, lb[slot]);
            if (slot == 18) offset = lz_number(&bits, maxbit);
            else {
                offset = ranges[footer] + lz_number(&bits, lz_range[footer]);
                if (footer == 0) offset = recent[0];
                else if (footer == 1) { offset = recent[1]; recent[1] = recent[0]; recent[0] = offset; }
                else {
                    if (footer == 2) offset = recent[2];
                    recent[2] = recent[1]; recent[1] = recent[0]; recent[0] = offset;
                }
            }
            if (bits.error || !offset || offset > hs + p || length > size - p) goto done;
            for (j = 0; j < length; ++j) {
                q = hs + p - offset;
                out[p++] = q < hs ? history[q] : out[q - hs];
            }
        }
    }
    *used = (bits.bit + 7) / 8;
    ok = !bits.error;
done:
    xx_mem_free(tree);
    return ok;
}
