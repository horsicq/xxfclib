/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * ANDpakk2 stage-2 context-mixing decoder, transcribed instruction for
 * instruction from the stage-2 blob (0x1001000..0x1001dd5 of the published
 * blob, which the packer's aPLib stage 1 produces) and validated against the
 * unpacked ANDpakk2 0.06 clear32.exe reference image: the decoded image is
 * identical except the twenty IAT slots the reference had resolved at load
 * time, and a PE rebuilt around the output boots the original application.
 *
 * The model state uses the exact absolute layout of the original blob, which
 * is part of the format: three 2 MiB context-model blocks (a 9 x 0x204 state
 * map, a hash table of 64-byte buckets with seven 16-bit tags and seven
 * 7-byte state entries each), a 0x104438-byte two-layer mixer object with
 * four sub-mixers (0x410 rows of 0x200 signed 16-bit weights), an 8-input
 * final mixer and a 4096-entry stretch/squash probability map.
 */
#include "xxfclib/algo/andpakk_cm/xx_andpakk_cm.h"

#include "xxfclib/data/xx_data.h"

#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define XX_ANDPAKK_CM_MEMORY ((size_t)UINT32_C(0x1920000))
#define XX_ANDPAKK_CM_MAX_OUTPUT ((size_t)UINT32_C(0x40000000))
#define XX_ANDPAKK_CM_HEADER 12u
/* The packer ends a stream with one byte of its range coder and puts 0xFF
 * bytes behind it; the decoder holds four bytes, so it reads up to three of
 * them. */
#define XX_ANDPAKK_CM_MAX_PAST_END 3u

/* addresses inside the emulated blob's address space */
#define CM_A_OBJ  UINT32_C(0x100a408)
#define CM_B_OBJ  UINT32_C(0x110e840)
#define CM_M1     UINT32_C(0x1413f38)
#define CM_M2     UINT32_C(0x1212c78)
#define CM_M3     UINT32_C(0x16151f0)

#define CM_C4        UINT32_C(0x18164ec)
#define CM_LASTBIT   UINT32_C(0x18164e8)
#define CM_BITPOS    UINT32_C(0x18164f0)
#define CM_MATCHCNT  UINT32_C(0x18164f4)
#define CM_MATCHLAST UINT32_C(0x18164f8)
#define CM_PROB      UINT32_C(0x18164fc)
#define CM_X1        UINT32_C(0x1816500)
#define CM_X2        UINT32_C(0x1816504)
#define CM_CODE      UINT32_C(0x1816508)
#define CM_BC        UINT32_C(0x100a000)
#define CM_C0        UINT32_C(0x100a004)
#define CM_HIST      UINT32_C(0x100a008)
#define CM_STRETCH   UINT32_C(0x1002000)
#define CM_SQUASH    UINT32_C(0x1006000)
#define CM_CTX       UINT32_C(0x18164a8)

typedef struct xx_andpakk_input_s {
    const uint8_t *data;
    size_t size;
    size_t pos;
    uint32_t past_end; /* bytes taken from behind the end */
} xx_andpakk_input;

static uint8_t cm_next_byte(xx_andpakk_input *in)
{
    if (in->pos < in->size) return in->data[in->pos++];
    in->past_end++;
    return 0xff;
}

typedef struct xx_andpakk_cm_s {
    uint8_t *mem; /* 16 and 32-bit cells are little-endian, as in the blob */
    xx_andpakk_input in;
} xx_andpakk_cm;

static uint8_t cm_u8(const xx_andpakk_cm *c, uint32_t a) { return c->mem[a]; }
static void cm_set8(xx_andpakk_cm *c, uint32_t a, uint32_t v) { c->mem[a] = (uint8_t)v; }
static uint16_t cm_r16(const xx_andpakk_cm *c, uint32_t a) { return xx_data_get_le16(c->mem + a); }
static int16_t cm_s16(const xx_andpakk_cm *c, uint32_t a) { return (int16_t)xx_data_get_le16(c->mem + a); }
static void cm_w16(xx_andpakk_cm *c, uint32_t a, uint32_t v) { xx_data_set_le16(c->mem + a, (uint16_t)v); }
static uint32_t cm_r32(const xx_andpakk_cm *c, uint32_t a) { return xx_data_get_le32(c->mem + a); }
static void cm_w32(xx_andpakk_cm *c, uint32_t a, uint32_t v) { xx_data_set_le32(c->mem + a, v); }
static int32_t cm_sar32(int32_t v, int n) { return v >> n; }
static int32_t cm_s32(uint32_t v) { return (int32_t)v; }

static void cm_init_obj(xx_andpakk_cm *c, uint32_t obj, uint32_t a0, uint32_t a1, int a2, uint32_t a3)
{
    uint32_t i;
    cm_w32(c, obj, a0);
    cm_w32(c, obj + 4, a1);
    cm_w32(c, obj + 0x104418, 0);
    cm_w32(c, obj + 0x10441c, 0);
    cm_w32(c, obj + 0x104420, 0);
    cm_w32(c, obj + 0x104434, 0);
    if (a2 > 0)
        for (i = 0; i < (uint32_t)a2; ++i) cm_w32(c, obj + 0x104424 + 4 * i, 0x800);
    for (i = 0; i < a0 * a1; ++i) cm_w16(c, obj + 0x408 + 2 * i, a3);
    if (a2 > 1) cm_w32(c, obj + 0x104434, CM_B_OBJ);
}

static void cm_init_model(xx_andpakk_cm *c, uint32_t m)
{
    uint32_t i, k;
    cm_w32(c, m + 0x2012b4, 0);
    for (i = 0; i < 9; ++i) {
        uint32_t edx = m + 0x200000 + i * 4;
        uint32_t esi = m + 0x200090 + i * 0x204;
        uint32_t ebx = m + 0xf;
        cm_w32(c, edx, ebx);
        cm_w32(c, edx + 0x24, ebx);
        cm_w32(c, edx + 0x6c, ebx + 3);
        cm_w32(c, esi, 0);
        for (k = 0; k < 0x200; ++k) c->mem[esi + 4 + k] = 0x80;
    }
}

static void cm_hash_push(xx_andpakk_cm *c, uint32_t m, uint32_t x)
{
    uint32_t idx = cm_r32(c, m + 0x2012b4);
    uint32_t e;
    cm_w32(c, m + 0x2012b4, idx + 1);
    e = x * UINT32_C(0x3ade68b3) + idx;
    e = (e >> 16) | (e << 16);
    e = e * UINT32_C(0x75bcd17) + idx;
    cm_w32(c, m + 0x200048 + idx * 4, e);
}

static uint32_t cm_lookup(xx_andpakk_cm *c, uint32_t bucket, uint32_t tag)
{
    uint32_t b1 = cm_u8(c, bucket + 0xe);
    uint32_t slot0 = b1 & 0xf;
    uint32_t i, best = 0, bestpri = 0xffff;
    tag &= 0xffff;
    if (cm_r16(c, bucket + slot0 * 2) == tag)
        return bucket + 0xf + slot0 * 7;
    for (i = 0; i < 7; ++i) {
        if (cm_r16(c, bucket + 2 * i) == tag) {
            cm_set8(c, bucket + 0xe, ((b1 << 4) & 0xff) | i);
            return bucket + 0xf + i * 7;
        }
        if (i == slot0) continue;
        if (i == (b1 >> 4)) continue;
        {
            uint32_t pri = cm_u8(c, bucket + 0xf + i * 7);
            if (pri < bestpri) { bestpri = pri; best = i; }
        }
    }
    cm_set8(c, bucket + 0xe, 0xf0 | best);
    cm_w16(c, bucket + best * 2, tag);
    {
        uint32_t base = bucket + 0xf + best * 7;
        memset(c->mem + base, 0, 7);
        return base;
    }
}

static int32_t cm_dot(const xx_andpakk_cm *c, uint32_t pin, uint32_t pw, uint32_t count)
{
    int32_t res = 0;
    uint32_t n, i;
    if (cm_s32(count) <= 0) return 0;
    n = (count + 1) >> 1;
    for (i = 0; i < n; ++i) {
        int32_t a1 = (int32_t)cm_s16(c, pin + 2 + 4 * i) * (int32_t)cm_s16(c, pw + 2 + 4 * i);
        int32_t a0 = (int32_t)cm_s16(c, pin + 4 * i) * (int32_t)cm_s16(c, pw + 4 * i);
        res += cm_sar32(a1 + a0, 8);
    }
    return res;
}

static void cm_train_w(xx_andpakk_cm *c, uint32_t pin, uint32_t pw, uint32_t count, int32_t err)
{
    uint32_t i;
    if (cm_s32(count) <= 0) return;
    for (i = 0; i < count; ++i) {
        int32_t a = (int32_t)cm_s16(c, pin + 2 * i);
        int32_t b;
        a = a * err;
        b = (int32_t)cm_s16(c, pw + 2 * i);
        a = cm_sar32((int32_t)((uint32_t)a << 1), 16); /* a may be negative */
        a = cm_sar32(a + 1, 1);
        a = a + b;
        if (a < -0x8000) a = -0x8000;
        if (a > 0x7fff) a = 0x7fff;
        cm_w16(c, pw + 2 * i, (uint32_t)a);
    }
}

static void cm_train_obj(xx_andpakk_cm *c, uint32_t obj)
{
    uint32_t cnt = cm_r32(c, obj + 0x104418);
    uint32_t i;
    if (cnt > 0) {
        uint32_t inp = obj + 8;
        uint32_t lastbit = cm_r32(c, CM_LASTBIT);
        uint32_t a0 = cm_r32(c, obj);
        for (i = 0; i < cnt; ++i) {
            uint32_t row = cm_r32(c, obj + 0x104408 + i * 4);
            uint32_t pred = cm_r32(c, obj + 0x104424 + i * 4);
            int32_t err = (int32_t)((lastbit << 12) - pred);
            err = err * 7;
            cm_train_w(c, inp, obj + 0x408 + row * a0 * 2, cm_r32(c, obj + 0x104420), err);
        }
    }
    cm_w32(c, obj + 0x104418, 0);
    cm_w32(c, obj + 0x10441c, 0);
    cm_w32(c, obj + 0x104420, 0);
}

static uint32_t cm_squash(const xx_andpakk_cm *c, int32_t x)
{
    if (x > 0x7ff) return 0xfff;
    if (x < -0x7ff) return 0;
    return cm_r32(c, CM_SQUASH + (uint32_t)(x + 0x7ff) * 4);
}

/* nearbyint() in the default rounding mode (half to even), without the CRT:
 * the no-CRT build has no nearbyint. |v| < 2^31 here, so v - floor is exact. */
static int32_t cm_round_half_even(double v)
{
    int32_t r = (int32_t)v; /* truncates toward zero */
    double d;
    if ((double)r > v) --r; /* floor for negative v */
    d = v - (double)r;
    if (d > 0.5 || (d == 0.5 && (r & 1))) ++r;
    return r;
}

static void cm_build_tables(xx_andpakk_cm *c)
{
    uint32_t ebx = 0, i;
    for (i = 0; i < 4096; ++i) {
        int32_t f;
        if (i == 0) f = -0x7ff;
        else {
            double p = (double)i / 4096.0;
            double v = 255.0 * log(p / (1.0 - p));
            f = cm_round_half_even(v);
            if (f > 0x7ff) f = 0x7ff;
            if (f < -0x7ff) f = -0x7ff;
        }
        cm_w32(c, CM_STRETCH + i * 4, (uint32_t)f);
        {
            int32_t top = f + 0x7ff;
            if ((int32_t)ebx <= top) {
                uint32_t cnt = (uint32_t)(top - (int32_t)ebx + 1);
                uint32_t k;
                for (k = 0; k < cnt; ++k) cm_w32(c, CM_SQUASH + (ebx + k) * 4, i);
                ebx += cnt;
            }
        }
    }
    for (i = ebx; i < 4096; ++i) cm_w32(c, CM_SQUASH + i * 4, 4095);
}

static uint32_t cm_mix_layers(xx_andpakk_cm *c)
{
    uint32_t cnt;
    if (cm_r32(c, CM_A_OBJ + 0x104434) != 0) {
        uint32_t a0, i;
        cm_train_obj(c, CM_B_OBJ);
        cnt = cm_r32(c, CM_A_OBJ + 0x104418);
        a0 = cm_r32(c, CM_A_OBJ);
        if (cm_s32(cnt) > 0) {
            for (i = 0; i < cnt; ++i) {
                uint32_t row = cm_r32(c, CM_A_OBJ + 0x104408 + i * 4);
                int32_t d = cm_dot(c, CM_A_OBJ + 8, CM_A_OBJ + 0x408 + row * a0 * 2, cm_r32(c, CM_A_OBJ + 0x104420));
                uint32_t p = cm_squash(c, cm_sar32(d, 5));
                uint32_t st, bc;
                cm_w32(c, CM_A_OBJ + 0x104424 + i * 4, p);
                st = cm_r32(c, CM_STRETCH + p * 4) & 0xffff;
                bc = cm_r32(c, CM_B_OBJ + 0x104420);
                cm_w16(c, CM_B_OBJ + 8 + bc * 2, st);
                cm_w32(c, CM_B_OBJ + 0x104420, bc + 1);
            }
        }
        {
            uint32_t edx = cm_r32(c, CM_B_OBJ + 0x104418);
            uint32_t edi = cm_r32(c, CM_B_OBJ + 0x10441c);
            cm_w32(c, CM_B_OBJ + 0x104408 + edx * 4, edi);
            cm_w32(c, CM_B_OBJ + 0x104418, edx + 1);
            cm_w32(c, CM_B_OBJ + 0x10441c, edi + 1);
        }
    }
    {
        int32_t d = cm_dot(c, CM_B_OBJ + 8, CM_B_OBJ + 0x408, cm_r32(c, CM_B_OBJ + 0x104420));
        uint32_t p = cm_squash(c, cm_sar32(d, 8));
        cm_w32(c, CM_B_OBJ + 0x104424, p);
        return p;
    }
}

static int32_t cm_ctx_predict(xx_andpakk_cm *c, uint32_t ms, uint32_t c0, uint32_t bitpos, uint32_t prevbyte, uint32_t lastbit)
{
    uint32_t nctx = cm_r32(c, ms + 0x2012b4);
    int32_t acc = 0;
    uint32_t i = 0;
    int32_t d_8bitpos = 8 - (int32_t)bitpos;
    if ((int32_t)nctx <= 0) {
        if (bitpos == 7) cm_w32(c, ms + 0x2012b4, 0);
        return 0;
    }
    while (1) {
        uint32_t slot = ms + 0x200090 + i * 0x204;
        uint32_t edi = ms + 0x20006c + i * 4;
        uint32_t p0 = cm_r32(c, edi - 0x6c);
        int skip_switch = 0;
        if (p0 != 0) {
            uint32_t al = cm_u8(c, p0);
            uint32_t dl = (al << 1) & 0xff;
            al = (dl + 3) & 0xff;
            al = (al * lastbit) & 0xff;
            al = (al + dl + 1) & 0xff;
            cm_set8(c, p0, al);
        }
        if (bitpos > 1) {
            uint32_t ecx = cm_r32(c, edi);
            if (cm_u8(c, ecx) == 0) {
                cm_w32(c, edi - 0x6c, 0);
                skip_switch = 1;
            }
        }
        if (!skip_switch) {
            if (bitpos == 1 || bitpos == 3 || bitpos == 6) {
                cm_w32(c, edi - 0x6c, cm_r32(c, edi - 0x48) + (c0 & 1) + 1);
            } else if (bitpos == 4 || bitpos == 7) {
                cm_w32(c, edi - 0x6c, cm_r32(c, edi - 0x48) + (c0 & 3) + 3);
            } else {
                uint32_t h = cm_r32(c, edi - 0x24);
                uint32_t tag = (h >> 16) & 0xffff;
                uint32_t bucket = ms + ((c0 + h) & 0x7fff) * 64;
                uint32_t e = cm_lookup(c, bucket, tag);
                cm_w32(c, edi - 0x6c, e);
                cm_w32(c, edi - 0x48, e);
                if (bitpos == 0) {
                    if (cm_u8(c, e + 3) == 2) {
                        uint32_t ebx = cm_u8(c, e + 4) + 0x100;
                        uint32_t e2, e3;
                        tag = (h >> 16) & 0xffff;
                        e2 = cm_lookup(c, ms + ((h + (ebx >> 6)) & 0x7fff) * 64, tag);
                        cm_set8(c, e2 + 0, ((ebx >> 5) & 1) + 1);
                        cm_set8(c, e2 + 1 + ((ebx >> 5) & 1), ((ebx >> 4) & 1) + 1);
                        cm_set8(c, e2 + 3 + ((ebx >> 4) & 3), ((ebx >> 3) & 1) + 1);
                        e3 = cm_lookup(c, ms + ((h + (ebx >> 3)) & 0x7fff) * 64, tag);
                        cm_set8(c, e3 + 0, ((ebx >> 2) & 1) + 1);
                        cm_set8(c, e3 + 1 + ((ebx >> 2) & 1), ((ebx >> 1) & 1) + 1);
                        cm_set8(c, e3 + 3 + ((ebx >> 1) & 3), (ebx & 1) + 1);
                        cm_set8(c, cm_r32(c, edi - 0x48) + 6, 0);
                    }
                    {
                        uint32_t e2 = cm_r32(c, edi);
                        uint32_t cl = cm_u8(c, e2);
                        if (cl == 0) {
                            cm_set8(c, e2, 2);
                            cm_set8(c, e2 + 1, prevbyte & 0xff);
                        } else if (cm_u8(c, e2 + 1) != (prevbyte & 0xffffffffu)) {
                            cm_set8(c, e2, 1);
                            cm_set8(c, e2 + 1, prevbyte & 0xff);
                        } else if (cl < 0xfe) {
                            cm_set8(c, e2, (cl + 2) & 0xff);
                        }
                    }
                    cm_w32(c, edi, cm_r32(c, edi - 0x48) + 3);
                }
            }
        }
        /* L156d */
        {
            uint32_t e = cm_r32(c, edi);
            uint32_t edx = cm_u8(c, e);
            uint32_t al = cm_u8(c, e + 1);
            uint32_t eax = (al + 0x100);
            eax = (uint32_t)cm_sar32((int32_t)eax, d_8bitpos);
            if (eax != (c0 & 0xffffffffu)) {
                cm_w16(c, CM_A_OBJ + 8 + cm_r32(c, CM_A_OBJ + 0x104420) * 2, 0);
            } else {
                int32_t x = 0xe6 - (int32_t)edx;
                int32_t q;
                uint32_t v;
                x = x * x;
                q = x / 0xb4;
                v = 0x200 - (uint32_t)q;
                v = v << ((~edx) & 1);
                {
                    uint32_t clb = (7 - bitpos) & 0xff;
                    uint32_t bitv = (al >> clb) & 1;
                    int32_t sv = (int32_t)v * (int32_t)(bitv * 2 - 1);
                    cm_w16(c, CM_A_OBJ + 8 + cm_r32(c, CM_A_OBJ + 0x104420) * 2, (uint32_t)sv & 0xffff);
                }
            }
        }
        /* L15e0 */
        {
            uint32_t p0b = cm_r32(c, edi - 0x6c);
            uint32_t st;
            uint32_t idx, old, edx, eax, bcnt;
            cm_w32(c, CM_A_OBJ + 0x104420, cm_r32(c, CM_A_OBJ + 0x104420) + 1);
            st = p0b ? cm_u8(c, p0b) : 0;
            idx = cm_r32(c, slot);
            old = cm_r16(c, slot + 4 + idx * 2);
            edx = (lastbit << 16);
            edx = edx - old;
            edx = edx + 0x100;
            edx = (uint32_t)cm_sar32((int32_t)edx, 8);
            edx = edx + old;
            cm_w16(c, slot + 4 + idx * 2, edx);
            cm_w32(c, slot, st);
            eax = cm_r16(c, slot + 4 + st * 2) >> 4;
            edx = cm_r32(c, CM_STRETCH + eax * 4);
            bcnt = cm_r32(c, CM_A_OBJ + 0x104420);
            cm_w16(c, CM_A_OBJ + 8 + bcnt * 2, edx);
            cm_w32(c, CM_A_OBJ + 0x104420, bcnt + 1);
            eax = ((eax >> 3) - 0xff) & 0xffffffffu;
            bcnt = cm_r32(c, CM_A_OBJ + 0x104420);
            cm_w16(c, CM_A_OBJ + 8 + bcnt * 2, eax);
            cm_w32(c, CM_A_OBJ + 0x104420, bcnt + 1);
            if (cm_s32(st) > 0) acc += 1;
        }
        i += 1;
        if (i >= nctx) break;
    }
    if (bitpos == 7) cm_w32(c, ms + 0x2012b4, 0);
    return acc;
}

static void cm_mix2(xx_andpakk_cm *c, uint32_t c0, uint32_t bitpos, uint32_t prevbyte, uint32_t lastbit)
{
    if (bitpos == 0) {
        uint32_t c4 = cm_r32(c, CM_C4);
        uint32_t arr[8];
        uint32_t cnt = cm_r32(c, CM_BC);
        uint32_t i;
        for (i = 0; i < 8; ++i) {
            uint32_t eax = (cnt - i - 1) & 0x3ff;
            eax = cm_u8(c, CM_HIST + eax);
            arr[i] = eax;
            cm_hash_push(c, CM_M2, eax);
        }
        cm_hash_push(c, CM_M1, c4 & 0xff00ff);
        cm_hash_push(c, CM_M1, c4 & 0xff0000ff);
        cm_hash_push(c, CM_M1, (arr[4] << 8) | arr[0]);
        cm_hash_push(c, CM_M1, (arr[5] << 8) | arr[0]);
        cm_hash_push(c, CM_M1, c4 & 0xffff00);
        cm_hash_push(c, CM_M1, c4 & 0xff00ff00);
        cm_hash_push(c, CM_M1, (arr[5] << 8) | arr[2]);
        cm_hash_push(c, CM_M1, (arr[7] << 8) | arr[3]);
    }
    cm_ctx_predict(c, CM_M1, c0, bitpos, prevbyte, lastbit);
    cm_ctx_predict(c, CM_M2, c0, bitpos, prevbyte, lastbit);
}

static uint32_t cm_predict(xx_andpakk_cm *c)
{
    uint32_t bitpos, c0, bc, prevbyte, lastbit;
    int32_t ebp;
    uint32_t eax, edx, ecx;
    cm_train_obj(c, CM_A_OBJ);
    {
        uint32_t n = cm_r32(c, CM_A_OBJ + 0x104420);
        cm_w16(c, CM_A_OBJ + 8 + n * 2, 0x100);
        cm_w32(c, CM_A_OBJ + 0x104420, n + 1);
    }
    bitpos = cm_r32(c, CM_BITPOS);
    if (bitpos == 0) {
        eax = cm_r32(c, CM_BC);
        eax = (eax - 1) & 0x3ff;
        eax = cm_u8(c, CM_HIST + eax);
        if (cm_r32(c, CM_MATCHLAST) == eax && eax == 0) {
            cm_w32(c, CM_MATCHCNT, cm_r32(c, CM_MATCHCNT) + 1);
        } else {
            cm_w32(c, CM_MATCHCNT, 0);
            cm_w32(c, CM_MATCHLAST, eax);
        }
    }
    if (cm_s32(cm_r32(c, CM_MATCHCNT)) > 0x100) return 0;
    if (bitpos == 0) {
        uint32_t i;
        edx = cm_r32(c, CM_C4) & 0xff;
        eax = 0x18164e4;
        while (1) {
            uint32_t edi = cm_r32(c, eax - 4);
            uint32_t prev = eax - 4;
            edi = edi * 0x101 + edx + 1;
            cm_w32(c, eax, edi);
            eax = prev;
            if (eax <= 0x18164a8) break;
        }
        for (i = 0; i < 8; ++i) cm_hash_push(c, CM_M3, cm_r32(c, CM_CTX + i * 4));
        cm_hash_push(c, CM_M3, cm_r32(c, 0x18164e0));
    }
    c0 = cm_r32(c, CM_C0);
    bc = cm_r32(c, CM_BC);
    prevbyte = cm_u8(c, CM_HIST + ((bc - 1) & 0x3ff));
    lastbit = cm_r32(c, CM_LASTBIT);
    ebp = cm_ctx_predict(c, CM_M3, c0, bitpos, prevbyte, lastbit);
    cm_mix2(c, c0, bitpos, prevbyte, lastbit);
    /* build the four list entries */
    eax = cm_r32(c, CM_BC);
    edx = cm_r32(c, CM_A_OBJ + 0x104418);
    ecx = (eax - 1) & 0x3ff;
    eax = (eax - 2) & 0x3ff;
    ecx = cm_u8(c, CM_HIST + ecx);
    ecx = ecx + cm_r32(c, CM_A_OBJ + 0x10441c);
    eax = cm_u8(c, CM_HIST + eax);
    cm_w32(c, CM_A_OBJ + 0x104408 + edx * 4, ecx);
    cm_w32(c, CM_A_OBJ + 0x10441c, cm_r32(c, CM_A_OBJ + 0x10441c) + 0x100);
    ecx = cm_r32(c, CM_C0);
    edx = cm_r32(c, CM_A_OBJ + 0x10441c);
    cm_w32(c, CM_A_OBJ + 0x104418, cm_r32(c, CM_A_OBJ + 0x104418) + 1);
    edx = edx + ecx;
    ecx = cm_r32(c, CM_A_OBJ + 0x104418);
    cm_w32(c, CM_A_OBJ + 0x104408 + ecx * 4, edx);
    cm_w32(c, CM_A_OBJ + 0x10441c, cm_r32(c, CM_A_OBJ + 0x10441c) + 0x100);
    cm_w32(c, CM_A_OBJ + 0x104418, cm_r32(c, CM_A_OBJ + 0x104418) + 1);
    ecx = cm_r32(c, CM_A_OBJ + 0x10441c);
    edx = cm_r32(c, CM_A_OBJ + 0x104418);
    ecx = ecx + (uint32_t)ebp;
    cm_w32(c, CM_A_OBJ + 0x104408 + edx * 4, ecx);
    cm_w32(c, CM_A_OBJ + 0x104418, cm_r32(c, CM_A_OBJ + 0x104418) + 1);
    cm_w32(c, CM_A_OBJ + 0x10441c, cm_r32(c, CM_A_OBJ + 0x10441c) + 0x100);
    eax = eax + cm_r32(c, CM_A_OBJ + 0x10441c);
    ecx = cm_r32(c, CM_A_OBJ + 0x104418);
    cm_w32(c, CM_A_OBJ + 0x104408 + ecx * 4, eax);
    cm_w32(c, CM_A_OBJ + 0x104418, cm_r32(c, CM_A_OBJ + 0x104418) + 1);
    cm_w32(c, CM_A_OBJ + 0x10441c, cm_r32(c, CM_A_OBJ + 0x10441c) + 0x100);
    return cm_mix_layers(c);
}

static uint32_t cm_getbit(xx_andpakk_cm *c)
{
    uint32_t eax = cm_r32(c, CM_X2);
    uint32_t ecx = cm_r32(c, CM_X1);
    uint32_t edx = cm_r32(c, CM_PROB);
    uint32_t esi, bit, code;
    eax = eax - ecx;
    esi = (eax & 0xfff) * edx;
    eax = (eax >> 12) * edx;
    esi >>= 12;
    ecx = ecx + esi;
    eax = eax + ecx;
    code = cm_r32(c, CM_CODE);
    if (eax < code) {
        bit = 0;
        cm_w32(c, CM_X1, eax + 1);
    } else {
        bit = 1;
        cm_w32(c, CM_X2, eax);
    }
    cm_w32(c, CM_LASTBIT, bit);
    eax = bit + cm_r32(c, CM_C0) * 2;
    cm_w32(c, CM_C0, eax);
    if (eax >= 0x100) {
        uint32_t bc = cm_r32(c, CM_BC);
        uint32_t c4;
        cm_w32(c, CM_BC, bc + 1);
        bc &= 0x3ff;
        cm_w32(c, CM_C0, 1);
        cm_set8(c, CM_HIST + bc, eax);
        c4 = cm_r32(c, CM_C4);
        c4 = (c4 - 1) << 8;
        c4 = c4 + eax;
        cm_w32(c, CM_C4, c4);
    }
    {
        uint32_t bp = (cm_r32(c, CM_BITPOS) + 1) & 7;
        cm_w32(c, CM_BITPOS, bp);
    }
    cm_w32(c, CM_PROB, cm_predict(c));
    /* normalize */
    eax = cm_r32(c, CM_X2);
    edx = eax ^ cm_r32(c, CM_X1);
    if ((edx & 0xff000000u) != 0) return bit;
    while (1) {
        uint32_t x1 = cm_r32(c, CM_X1) << 8;
        uint32_t cc;
        uint32_t b;
        cm_w32(c, CM_X1, x1);
        eax <<= 8;
        cc = cm_r32(c, CM_CODE) << 8;
        b = cm_next_byte(&c->in);
        eax += 0xff;
        cc += b;
        cm_w32(c, CM_CODE, cc);
        edx = eax ^ x1;
        if (c->in.past_end > XX_ANDPAKK_CM_MAX_PAST_END) break;
        if ((edx & 0xff000000u) != 0) break;
    }
    cm_w32(c, CM_X2, eax);
    return bit;
}

XXFC_API bool xx_andpakk_cm_decompress(const uint8_t *input, size_t input_size, uint8_t *output, size_t output_capacity, size_t *written)
{
    xx_andpakk_cm ctx;
    uint32_t size, code;
    uint32_t i;
    int k;
    if (written) *written = 0;
    if (!input || !output || input_size < XX_ANDPAKK_CM_HEADER || !output_capacity || output_capacity > XX_ANDPAKK_CM_MAX_OUTPUT) return false;
    size = xx_data_get_le32(input);
    code = xx_data_get_le32(input + 8);
    if (!size || (size_t)size > output_capacity) return false;
    memset(&ctx, 0, sizeof(ctx));
    ctx.mem = (uint8_t *)calloc(1, XX_ANDPAKK_CM_MEMORY);
    if (!ctx.mem) return false;
    ctx.in.data = input;
    ctx.in.size = input_size;
    ctx.in.pos = XX_ANDPAKK_CM_HEADER;
    cm_init_obj(&ctx, CM_A_OBJ, 0x200, 0x410, 8, 0x80);
    cm_init_obj(&ctx, CM_B_OBJ, 8, 1, 1, 0x7fff);
    cm_init_model(&ctx, CM_M1);
    cm_init_model(&ctx, CM_M2);
    cm_init_model(&ctx, CM_M3);
    cm_build_tables(&ctx);
    cm_w32(&ctx, CM_CODE, code);
    cm_w32(&ctx, CM_X2, 0xffffffffu);
    cm_w32(&ctx, CM_C0, 1);
    cm_w32(&ctx, CM_BC, 0);
    for (i = 0; i < size; ++i) {
        uint32_t bl = 0;
        for (k = 0; k < 8; ++k) bl = (bl << 1) | cm_getbit(&ctx);
        if (ctx.in.past_end > XX_ANDPAKK_CM_MAX_PAST_END) {
            free(ctx.mem);
            return false;
        }
        output[i] = (uint8_t)bl;
    }
    /* E8/E9 post-filter (blob 0x1001d87..0x1001dcc) */
    if ((int32_t)(size - 5) > 0) {
        uint32_t i2;
        for (i2 = 0; i2 < size - 5; ++i2) {
            uint8_t cc = output[i2];
            if (cc == 0xe8 || cc == 0xe9) {
                uint8_t c4 = output[i2 + 4];
                if (c4 == 0 || c4 == 0xff) {
                    uint32_t v = xx_data_get_le32(output + i2 + 1);
                    v = v - i2;
                    v = (v << 7) - 0x80;
                    v = (uint32_t)cm_sar32((int32_t)v, 7);
                    xx_data_set_le32(output + i2 + 1, v);
                }
            }
        }
    }
    free(ctx.mem);
    if (written) *written = (size_t)size;
    return true;
}


/* ANDpakk2 0.18 stage-2 context-mixing decoder.
 * Transcribed from the stage-2 blob produced by the packer's aPLib stage 1.
 * The blob keeps its range coder, 25 context models, two mixer layers and
 * MMX-equivalent dot/training loops in a 0xE944B0-byte state arena. */
typedef struct cm18_ctx {
    uint8_t *mem; /* little-endian, and partly read byte by byte */
    xx_andpakk_input in;
} cm18_ctx;
#define CM18_MEMSIZE 0xE944B0u
static uint8_t cr8(const cm18_ctx *c, uint32_t a){ return c->mem[a]; }
static uint16_t cr16(const cm18_ctx *c, uint32_t a){ return xx_data_get_le16(c->mem+a); }
static uint32_t cr32(const cm18_ctx *c, uint32_t a){ return xx_data_get_le32(c->mem+a); }
static void cw8(cm18_ctx *c, uint32_t a, uint8_t v){ c->mem[a]=v; }
static void cw16(cm18_ctx *c, uint32_t a, uint16_t v){ xx_data_set_le16(c->mem+a, v); }
static void cw32(cm18_ctx *c, uint32_t a, uint32_t v){ xx_data_set_le32(c->mem+a, v); }
static int32_t cm18_s32(uint32_t v){ return (int32_t)v; }
static uint32_t cm18_sar32(uint32_t v, int n){ return (uint32_t)((int32_t)v >> n); }
static void init_mem(cm18_ctx *c) {
    uint32_t i,j;
    memset(c->mem, 0, CM18_MEMSIZE);
    cw32(c, 0x04, 0xffffffffu);
    cw32(c, 0x10, 1);
    cw32(c, 0x4ac, 0x01010101u); cw32(c, 0x4b0, 0x04030202u); cw32(c, 0x4b4, 0x06050403u); cw32(c, 0x4b8, 0x08060403u);
    cw32(c, 0x88bc, 0x03020100u); cw32(c, 0x88c0, 0x120c0905u); cw32(c, 0x88c4, 0x1fu);
    uint32_t cum = 0;
    for (uint32_t outer = 0; outer < 256; ++outer) {
        for (uint32_t inner = 0; inner <= outer; ++inner) {
            uint32_t diff = outer - inner;
            uint32_t td = diff, tc = inner;
            if (td < tc) { uint32_t t = td; td = tc; tc = t; }
            uint32_t cv = 0;
            if (td < 0x3f) {
                if (tc < 3) {
                    uint8_t bl = (uint8_t)(0x40u >> (tc & 0x1f));
                    if (td < bl) {
                        cv++;
                        td += tc;
                        if (td < 8) { if (tc > 0) cv++; }
                    }
                }
            }
            if (cv) {
                uint32_t idx = (diff << 6) + inner;
                cw8(c, 0x68bc + idx, (uint8_t)cum);
                cw8(c, 0x68bc + (idx | 0x1000u), (uint8_t)cv);
                cum += cv;
            }
        }
    }
    uint32_t esi = 0x64bc;
    for (uint32_t outer = 0; outer < 0x40; ++outer) {
        for (uint32_t inner = 0; inner <= outer; ++inner) {
            uint32_t diff = outer - inner;
            uint32_t idx = (diff << 6) + inner;
            uint8_t count = cr8(c, 0x68bc + idx + 0x1000);
            for (uint32_t rep = 0; rep < count; ++rep) {
                cw8(c, esi + 2, (uint8_t)diff);
                cw8(c, esi + 3, (uint8_t)inner);
                uint32_t eax4 = 0;
                for (uint32_t pass = 0; pass < 2; ++pass) {
                    uint32_t lx = diff, ly = inner;
                    int p_edx = 0, p_ecx = 1;
                    uint32_t bl2 = pass;
                    if (!(lx >= ly)) { int t=p_edx; p_edx=p_ecx; p_ecx=t; bl2 ^= 1; }
                    int target_ptr;
                    if (bl2 != 0) {
                        if (p_ecx == 0) lx++; else ly++;
                        target_ptr = p_edx;
                    } else {
                        if (p_edx == 0) lx++; else ly++;
                        target_ptr = p_ecx;
                    }
                    uint32_t val = target_ptr == 0 ? lx : ly;
                    if (val > 2) {
                        uint32_t eax2 = val - 0x40;
                        eax2 = 0u - eax2;
                        uint8_t al = (uint8_t)eax2;
                        uint16_t ax = (uint16_t)((uint32_t)al * (uint32_t)al);
                        eax2 = (eax2 & 0xffff0000u) | ax;
                        uint16_t dx = (ax & 0x8000u) ? 0xffffu : 0u;
                        uint32_t dividend = ((uint32_t)dx << 16) | ax;
                        uint16_t q = (uint16_t)(dividend / 0x4e);
                        eax2 = (eax2 & 0xffff0000u) | q;
                        eax2 = eax2 - 0x40;
                        eax2 = 0u - eax2;
                        eax2 >>= 4;
                        eax2++;
                        if (target_ptr == 0) lx = eax2; else ly = eax2;
                    }
                    uint32_t v_edx = p_edx == 0 ? lx : ly;
                    uint32_t v_ecx = p_ecx == 0 ? lx : ly;
                    uint32_t eax3 = (v_edx << 6) + v_ecx;
                    if (cr8(c, 0x68bc + eax3 + 0x1000) == 0) {
                        uint32_t ecxv = p_ecx == 0 ? lx : ly;
                        if (ecxv != 0) {
                            if (p_ecx == 0) lx--; else ly--;
                        } else {
                            if (p_edx == 0) lx--; else ly--;
                        }
                    }
                    eax4 = (lx << 6) + ly;
                    cw8(c, esi + pass, cr8(c, 0x68bc + eax4));
                }
                if (cr8(c, 0x68bc + eax4 + 0x1000) > 1)
                    cw8(c, esi + 1, (uint8_t)(cr8(c, esi + 1) + 1));
                esi += 4;
            }
        }
    }
    uint32_t cur = 0xff00;
    for (int idx = 0x7ff; idx >= 0; --idx) {
        uint64_t prod = (uint64_t)cur * 0x100eaull;
        uint32_t low = (uint32_t)prod, high = (uint32_t)(prod >> 32);
        uint32_t val = ((low >> 16) | (high << 16)) - 0x4bu;
        uint32_t q = 0x7ff0000u / val;
        if (q > 0x7ff) q = 0x7ff;
        cw32(c, 0x4bc + (uint32_t)idx * 4, q);
        cw32(c, 0x4bc + (uint32_t)(0xfff - idx) * 4, 0xfff - q);
        cur = val;
    }
    uint32_t sp = 0;
    for (int ebx = -0x7ff; ebx <= 0x7ff; ++ebx) {
        uint32_t prob = cr32(c, 0x24bc + (uint32_t)ebx * 4);
        if (!(cm18_s32(sp) > cm18_s32(prob))) {
            uint32_t n = prob - sp + 1;
            uint16_t ax = (uint16_t)ebx;
            uint32_t word = ((uint32_t)ax << 16) | ax;
            uint32_t p = 0x44bc + sp * 2;
            uint32_t cnt = n >> 1;
            for (uint32_t k = 0; k < cnt; ++k) cw32(c, p + k * 4, word);
            if (n & 1) cw16(c, p + cnt * 4, ax);
            sp = prob + 1;
        }
    }
    cw16(c, 0x64ba, 0x7ff);
    for (i = 0; i < 25; ++i) {
        uint32_t ecx = 0x211128u + i * 0x80210u;
        uint8_t al = (i >= 2 && i < 0x11) ? 0 : 1;
        cw32(c, ecx - 8, 0); cw32(c, ecx + 4, 0); cw8(c, ecx, al);
        cw32(c, ecx - 4, ecx + 0x208u);
        uint32_t dest = ecx + 8;
        uint32_t rp = 0x64bf;
        for (j = 0; j < 256; ++j) {
            uint32_t eax = cr8(c, rp);
            uint32_t edx = cr8(c, rp - 1);
            rp += 4;
            uint32_t ebx = edx + eax + 2;
            eax = (eax + 1) << 16;
            cw16(c, dest, (uint16_t)(eax / ebx));
            dest += 2;
        }
    }
}

static void h92(cm18_ctx *c, uint32_t ecx, uint32_t edx) {
    uint32_t idx = cr32(c, ecx + 0x18);
    cw16(c, ecx + 0x2c + idx * 2, (uint16_t)edx);
    cw32(c, ecx + 0x18, idx + 1);
}
static uint32_t h83(cm18_ctx *c, uint32_t B, uint32_t edx) {
    uint32_t idx = (cr32(c, B + 0x24) - edx) & 0x3ff;
    return cr8(c, B + 0x28 + idx);
}
static void h9e(cm18_ctx *c, uint32_t ecx, uint32_t edx) {
    if (cr8(c, ecx + 8) != 0) edx = (edx << 8) & 0xff00u;
    cw32(c, ecx, edx);
}
static uint32_t h62(cm18_ctx *c, uint32_t B, uint32_t edx) {
    int32_t v = (int32_t)edx;
    if (v > 0x7ff) return 0xfff;
    if (v < -0x7ff) return 0;
    return cr32(c, B + 0x24bc + (uint32_t)v * 4);
}
static void hb0(cm18_ctx *c, uint32_t ecx, uint32_t edx, uint32_t step) {
    edx += cr32(c, ecx + 0x14);
    uint32_t idx = cr32(c, ecx + 0x10);
    cw32(c, ecx + idx * 4, edx);
    cw32(c, ecx + 0x10, idx + 1);
    cw32(c, ecx + 0x14, cr32(c, ecx + 0x14) + step);
}
static uint32_t dot19(cm18_ctx *c, uint32_t pin, uint32_t pw, uint32_t count) {
    uint32_t acc0 = 0, acc1 = 0;
    uint32_t iters = (count + 3) / 4;
    for (uint32_t it = 0; it < iters; ++it) {
        int32_t a[4], b[4];
        for (int k = 0; k < 4; ++k) {
            a[k] = (int16_t)cr16(c, pin + (it * 4 + k) * 2);
            b[k] = (int16_t)cr16(c, pw + (it * 4 + k) * 2);
        }
        uint32_t p0 = (uint32_t)(a[0] * b[0]) + (uint32_t)(a[1] * b[1]);
        uint32_t p1 = (uint32_t)(a[2] * b[2]) + (uint32_t)(a[3] * b[3]);
        p0 = cm18_sar32(p0, 8);
        p1 = cm18_sar32(p1, 8);
        acc0 += p0;
        acc1 += p1;
    }
    return acc0 + acc1;
}
static int16_t cm18_sat16(int32_t v) {
    if (v > 32767) return 32767;
    if (v < -32768) return -32768;
    return (int16_t)v;
}
static void train_obj(cm18_ctx *c, uint32_t B, uint32_t O) {
    int32_t cnt = (int32_t)cr32(c, O + 0x10);
    if (cnt > 0) {
        uint32_t nwords = cr32(c, O + 0x18);
        uint32_t iters = (nwords + 3) / 4;
        for (int32_t i = 0; i < cnt; ++i) {
            uint32_t row = cr32(c, O + i * 4);
            uint32_t pred = cr32(c, O + 0x1c + i * 4);
            int32_t err = (int32_t)((cr32(c, B + 0xc) << 12) - pred);
            err *= 7;
            int16_t e16 = (int16_t)err;
            uint32_t inp = O + 0x2c;
            uint32_t pw = O + 0x42c + (row << 7);
            uint32_t off = 0;
            for (uint32_t it = 0; it < iters; ++it) {
                for (int k = 0; k < 4; ++k) {
                    int16_t inw = (int16_t)cr16(c, inp + off);
                    int16_t ww = (int16_t)cr16(c, pw + off);
                    int16_t doubled = cm18_sat16((int32_t)inw * 2);
                    int32_t prod = (int32_t)doubled * (int32_t)e16;
                    int16_t hi = (int16_t)(int32_t)cm18_sar32((uint32_t)prod, 16);
                    hi = cm18_sat16((int32_t)hi + 1);
                    int16_t delta = (int16_t)(int32_t)cm18_sar32((uint32_t)(int32_t)hi, 1);
                    ww = cm18_sat16((int32_t)ww + (int32_t)delta);
                    cw16(c, pw + off, (uint16_t)ww);
                    off += 2;
                }
            }
        }
    }
    cw32(c, O+0x10,0); cw32(c, O+0x14,0); cw32(c, O+0x18,0);
}

static uint32_t getbit(cm18_ctx *c, uint32_t B) {
    train_obj(c, B, B + 0x88c8);
    train_obj(c, B, B + 0x10ccf4);
    h92(c, B + 0x10ccf4, 0x100);
    if (cr32(c, B + 0x18) == 0) {
        uint32_t ecx = cr8(c, B + 0x14);
        uint32_t eax = B + 0x4a8;
        uint32_t edi = ecx * 2;
        int count = 0x1f;
        do {
            uint32_t edx = eax - 4;
            uint32_t esi = edi + cr32(c, edx);
            esi *= 0x103;
            count--;
            esi = esi + ecx + 3;
            cw32(c, eax, esi);
            eax = edx;
        } while (count != 0);
        uint32_t ptr = B + 0xa93430;
        for (uint32_t es = 0; es < 9; ++es) {
            uint32_t eax2 = cr8(c, B + 0x88bc + es);
            uint32_t edip = B + 0x88bc + es;
            uint32_t edx2 = cr32(c, B + 0x42c + eax2 * 4);
            h9e(c, ptr - 0x882310u, edx2);
            if (es < 8) {
                uint32_t edx3 = cr8(c, edip);
                uint32_t al = h83(c, B, edx3) & 0xff;
                h9e(c, ptr, al);
                edx3 = cr8(c, B + 0x4b4 + es);
                al = h83(c, B, edx3) & 0xff;
                edx3 = cr8(c, B + 0x4ac + es);
                uint32_t edi2 = al;
                al = h83(c, B, edx3) & 0xff;
                edi2 *= 0x2fb010fu;
                edx3 = (al * 0x1c9d8f3u) + edi2;
                h9e(c, ptr - 0x401080u, edx3);
            }
            ptr += 0x80210;
        }
    }
    uint32_t acc = 0;
    uint32_t B0 = B + 0x21112c;
    for (uint32_t mi = 0; mi < 25; ++mi) {
        uint32_t esi = B0 + mi * 0x80210u;
        uint32_t P = cr32(c, esi - 8);
        uint32_t lastbit = cr32(c, B + 0xc);
        uint32_t stbyte = cr8(c, P);
        uint8_t newst = cr8(c, B + 0x64bc + stbyte * 4 + lastbit);
        cw8(c, P, newst);
        if (cr8(c, esi - 4) == 0) {
            uint32_t ecx2 = cr32(c, B + 0x18) & 3;
            if (ecx2 != 0) {
                ecx2--;
                uint32_t tmp = lastbit + 1;
                tmp <<= ecx2;
                P = P + tmp;
                cw32(c, esi - 8, P);
            } else {
                uint32_t eax2 = cr32(c, B + 0x10);
                eax2 += cr32(c, esi - 0xc);
                uint32_t ecx3 = eax2;
                uint32_t edi2 = eax2;
                ecx3 = cm18_sar32(ecx3, 24);
                ecx3 ^= eax2;
                eax2 &= 0x7fffu;
                edi2 = cm18_sar32(edi2, 12);
                eax2 += 0x21;
                ecx3 &= 0xff;
                edi2 &= 0xff;
                uint32_t mbase = esi - 0xc;
                eax2 <<= 4;
                eax2 += mbase;
                ecx3 ^= edi2;
                uint32_t bp = eax2;
                if (cr8(c, bp) != ecx3) {
                    for (int k = 0; k < 4; ++k) cw32(c, bp + k * 4, 0);
                    cw8(c, bp, (uint8_t)ecx3);
                }
                bp++;
                P = bp;
                cw32(c, esi - 8, P);
            }
        } else {
            uint32_t eax2 = cr32(c, B + 0x10);
            eax2 += cr32(c, esi - 0xc);
            eax2 = eax2 + esi + 0x204;
            P = eax2;
            cw32(c, esi - 8, P);
        }
        /* 0x640: note asm reloads eax=[esi-8] */
        P = cr32(c, esi - 8);
        uint32_t edi2 = cr32(c, B + 0xc) << 16;
        uint32_t ecx2 = cr8(c, P);
        uint32_t stidx = cr32(c, esi);
        uint32_t saddr = esi + stidx * 2 + 4;
        uint32_t oldval = cr16(c, saddr);
        edi2 = edi2 - oldval;
        uint32_t oldval2 = cr16(c, saddr);
        edi2 += 0x80;
        edi2 = cm18_sar32(edi2, 8);
        edi2 += oldval2;
        cw16(c, saddr, (uint16_t)edi2);
        cw32(c, esi, ecx2);
        uint32_t stval = cr16(c, esi + ecx2 * 2 + 4) >> 4;
        uint16_t stretch = cr16(c, B + stval * 2 + 0x44bc);
        h92(c, B + 0x10ccf4, (uint32_t)(int32_t)(int16_t)stretch);
        h92(c, B + 0x10ccf4, (uint32_t)((int32_t)stval >> 3) - 0xffu);
        if (mi < 9) {
            if ((int32_t)ecx2 > 0) acc++;
        }
    }
    hb0(c, B + 0x10ccf4, acc, 0x100);
    hb0(c, B + 0x10ccf4, cr32(c, B + 0x10), 0x100);
    hb0(c, B + 0x10ccf4, cr32(c, B + 0x14) & 0xff, 0x100);
    hb0(c, B + 0x10ccf4, cr8(c, B + 0x15), 0x100);
    uint32_t O1 = B + 0x10ccf4;
    uint32_t cnt1 = cr32(c, O1 + 0x10);
    if ((int32_t)cnt1 > 0) {
        for (uint32_t i = 0; i < cnt1; ++i) {
            uint32_t rowval = cr32(c, O1 + i * 4);
            uint32_t d = dot19(c, O1 + 0x2c, O1 + 0x42c + (rowval << 7), cr32(c, O1 + 0x18));
            uint32_t prob = h62(c, B, cm18_sar32(d, 5));
            cw32(c, O1 + 0x1c + i * 4, prob);
            int16_t st = (int16_t)cr16(c, B + prob * 2 + 0x44bc);
            h92(c, B + 0x88c8, (uint32_t)(int32_t)st);
        }
    }
    uint32_t O0 = B + 0x88c8;
    hb0(c, O0, 0, 1);
    uint32_t d0 = dot19(c, O0 + 0x2c, O0 + 0x42c, cr32(c, O0 + 0x18));
    uint32_t p = h62(c, B, cm18_sar32(d0, 8));
    cw32(c, O0 + 0x1c, p);
    uint32_t x1 = cr32(c, B);
    uint32_t prob = p;
    if ((int32_t)prob < 0x800) prob++;
    uint32_t x2 = cr32(c, B + 4);
    uint32_t diff = x2 - x1;
    uint32_t lo = (diff & 0xfff) * prob;
    uint32_t hi = (diff >> 12) * prob;
    lo >>= 12;
    uint32_t x1n = x1 + lo;
    uint32_t mid = hi + x1n;
    uint32_t code = cr32(c, B + 8);
    uint32_t bit;
    if (mid < code) {
        bit = 0;
        cw32(c, B, mid + 1);
    } else {
        bit = 1;
        cw32(c, B + 4, mid);
    }
    cw32(c, B + 0xc, bit);
    uint32_t c0 = cr32(c, B + 0x10);
    c0 = bit + c0 * 2;
    cw32(c, B + 0x10, c0);
    if (c0 >= 0x100) {
        uint32_t hpos = cr32(c, B + 0x24);
        cw32(c, B + 0x24, hpos + 1);
        cw8(c, B + 0x28 + (hpos & 0x3ff), (uint8_t)c0);
        uint32_t c4 = cr32(c, B + 0x14);
        c4 = (c4 + 0x00ffffffu) << 8;
        c4 += c0;
        cw32(c, B + 0x10, 1);
        cw32(c, B + 0x14, c4);
    }
    uint32_t bitpos = cr32(c, B + 0x18);
    bitpos = (bitpos + 1) & 7;
    cw32(c, B + 0x18, bitpos);
    uint32_t xd = cr32(c, B + 4) ^ cr32(c, B);
    if ((xd & 0xff000000u) != 0) return bit;
    for (;;) {
        uint32_t x2v = cr32(c, B + 4);
        uint32_t sp = cr32(c, B + 0x428);
        uint32_t x1v = cr32(c, B) << 8;
        cw32(c, B, x1v);
        uint8_t dl = cm_next_byte(&c->in);
        x2v = (x2v << 8) + 0xff;
        sp++;
        cw32(c, B + 0x428, sp);
        uint32_t codev = (cr32(c, B + 8) << 8) + dl;
        cw32(c, B + 4, x2v);
        cw32(c, B + 8, codev);
        if (c->in.past_end > XX_ANDPAKK_CM_MAX_PAST_END) break;
        if (((x2v ^ x1v) & 0xff000000u) != 0) break;
    }
    return bit;
}


XXFC_API bool xx_andpakk18_cm_decompress(const uint8_t *input, size_t input_size, uint8_t *output, size_t output_capacity, size_t *written)
{
    cm18_ctx c;
    uint32_t size = 0, code = 0;
    if (written) *written = 0;
    if (!input || !output || input_size < 12 || !output_capacity || output_capacity > XX_ANDPAKK_CM_MAX_OUTPUT) return false;
    size = xx_data_get_le32(input);
    code = xx_data_get_le32(input + 8);
    if (!size || (size_t)size > output_capacity) return false;
    memset(&c, 0, sizeof(c));
    c.in.data = input;
    c.in.size = input_size;
    c.in.pos = XX_ANDPAKK_CM_HEADER;
    c.mem = (uint8_t *)calloc(1, CM18_MEMSIZE);
    if (!c.mem) return false;
    init_mem(&c);
    cw32(&c, 8, code);
    for (uint32_t i = 0; i < size; ++i) {
        uint32_t bl = 0;
        for (int k = 0; k < 8; ++k) {
            uint32_t bit = getbit(&c, 0);
            bl = bit + bl * 2;
        }
        if (c.in.past_end > XX_ANDPAKK_CM_MAX_PAST_END) { free(c.mem); return false; }
        output[i] = (uint8_t)bl;
    }
    free(c.mem);
    if (written) *written = size;
    return true;
}

