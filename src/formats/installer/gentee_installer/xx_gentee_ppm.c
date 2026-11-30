/* SPDX-License-Identifier: MIT. Original stub transcription; see spec.md. */
#include "xx_gentee_ppm.h"
#include <string.h>
#ifdef XX_GENTEE_PPM_STANDALONE
#include <stdlib.h>
#define xx_mem_alloc malloc
#define xx_mem_free free
#else
#include "xxfclib/memory/xx_memory.h"
#endif
static const int64_t I2U[38] = {1,  2,  3,  4,  6,  8,  10, 12, 15, 18, 21, 24,  28,  32,  36,  40,  44,  48,  52,
                                56, 60, 64, 68, 72, 76, 80, 84, 88, 92, 96, 100, 104, 108, 112, 116, 120, 124, 128};
static const int64_t U2I[128] = {0,  1,  2,  3,  4,  4,  5,  5,  6,  6,  7,  7,  8,  8,  8,  9,  9,  9,  10, 10, 10, 11, 11, 11, 12, 12,
                                 12, 12, 13, 13, 13, 13, 14, 14, 14, 14, 15, 15, 15, 15, 16, 16, 16, 16, 17, 17, 17, 17, 18, 18, 18, 18,
                                 19, 19, 19, 19, 20, 20, 20, 20, 21, 21, 21, 21, 22, 22, 22, 22, 23, 23, 23, 23, 24, 24, 24, 24, 25, 25,
                                 25, 25, 26, 26, 26, 26, 27, 27, 27, 27, 28, 28, 28, 28, 29, 29, 29, 29, 30, 30, 30, 30, 31, 31, 31, 31,
                                 32, 32, 32, 32, 33, 33, 33, 33, 34, 34, 34, 34, 35, 35, 35, 35, 36, 36, 36, 36, 37, 37, 37, 37};
static const int64_t NS2BS[256] = {
    0, 2, 4, 4, 4, 4, 4, 4, 4, 4, 4, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6,
    6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6,
    6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6,
    6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6,
    6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6};
static const int64_t TT[256] = {0,  1,  2,  3,  3,  4,  4,  4,  5,  5,  5,  5,  6,  6,  6,  6,  6,  7,  7,  7,  7,  7,  7,  8,  8,  8,  8,  8,  8,  8,  9,  9,
                                9,  9,  9,  9,  9,  9,  10, 10, 10, 10, 10, 10, 10, 10, 10, 11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 12, 12, 12, 12, 12, 12, 12,
                                12, 12, 12, 12, 13, 13, 13, 13, 13, 13, 13, 13, 13, 13, 13, 13, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 15, 15, 15,
                                15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 17, 17, 17, 17, 17, 17,
                                17, 17, 17, 17, 17, 17, 17, 17, 17, 17, 18, 18, 18, 18, 18, 18, 18, 18, 18, 18, 18, 18, 18, 18, 18, 18, 18, 19, 19, 19, 19, 19,
                                19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 20, 20, 20, 20, 20, 20, 20, 20, 20, 20, 20, 20, 20, 20, 20, 20, 20, 20, 20,
                                21, 21, 21, 21, 21, 21, 21, 21, 21, 21, 21, 21, 21, 21, 21, 21, 21, 21, 21, 21, 22, 22, 22, 22, 22, 22, 22, 22, 22, 22, 22, 22,
                                22, 22, 22, 22, 22, 22, 22, 22, 22, 23, 23, 23, 23, 23, 23, 23, 23, 23, 23, 23, 23, 23, 23, 23, 23, 23, 23, 23, 23, 23, 23, 24};
static const int64_t QT[197] = {0,  1,  2,  3,  4,  5,  6,  6,  7,  7,  7,  8,  8,  8,  8,  9,  9,  9,  9,  9,  10, 10, 10, 10, 10, 10, 11, 11, 11,
                                11, 11, 11, 11, 12, 12, 12, 12, 12, 12, 12, 12, 13, 13, 13, 13, 13, 13, 13, 13, 13, 14, 14, 14, 14, 14, 14, 14, 14,
                                14, 14, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 17, 17, 17, 17,
                                17, 17, 17, 17, 17, 17, 17, 17, 17, 18, 18, 18, 18, 18, 18, 18, 18, 18, 18, 18, 18, 18, 18, 19, 19, 19, 19, 19, 19,
                                19, 19, 19, 19, 19, 19, 19, 19, 19, 20, 20, 20, 20, 20, 20, 20, 20, 20, 20, 20, 20, 20, 20, 20, 20, 21, 21, 21, 21,
                                21, 21, 21, 21, 21, 21, 21, 21, 21, 21, 21, 21, 21, 22, 22, 22, 22, 22, 22, 22, 22, 22, 22, 22, 22, 22, 22, 22, 22,
                                22, 22, 23, 23, 23, 23, 23, 23, 23, 23, 23, 23, 23, 23, 23, 23, 23, 23, 23, 23, 23, 24, 25};
static const int64_t HB2[256] = {
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8,
    8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8,
    8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8,
    8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8};
static const int64_t INIT_BIN_ESC[8] = {15581, 7999, 22975, 18675, 25761, 23228, 26162, 24657};
static const int64_t EXP_ESCAPE[16] = {25, 14, 9, 7, 5, 5, 4, 4, 4, 3, 3, 3, 2, 2, 2, 2};
struct xx_gentee_ppm_s
{
    uint8_t *heap;
    int error;
    uint64_t fuel;
    size_t used;
    int64_t EscCount;
    int64_t FoundState;
    int64_t GlueCount;
    int64_t HiUnit;
    int64_t InitEsc;
    int64_t InitRL;
    int64_t LoUnit;
    int64_t MaxContext;
    int64_t MaxOrder;
    int64_t NumMasked;
    int64_t OrderFall;
    int64_t PrevSuccess;
    int64_t RunLength;
    int64_t UnitsStart;
    int64_t model;
    int64_t pText;
    int64_t restarts;
    int64_t size;
    int64_t FreeList[38];
    int64_t CharMask[256];
    int64_t BinSumm[1600];
    int64_t SeeSumm[768];
    int64_t SeeShift[768];
    int64_t SeeCount[768];
};

/* Accessors poison the model on any invalid address. Loops observe poison
 * before iterating again; the public API never publishes poisoned output. */
static int64_t gp_index(xx_gentee_ppm *m, int64_t p, int64_t n)
{
    if (p < 0 || p >= n)
    {
        m->error = 1;
        return 0;
    }
    return p;
}
static int gp_span(xx_gentee_ppm *m, int64_t p, int64_t n)
{
    if (!m->heap || p < 0 || n < 0 || p > m->size || n > m->size - p)
    {
        m->error = 1;
        return 0;
    }
    return 1;
}
static int64_t gp_get8(xx_gentee_ppm *m, int64_t p)
{
    return gp_span(m, p, 1) ? m->heap[p] : 0;
}
static void gp_put8(xx_gentee_ppm *m, int64_t p, int64_t v)
{
    if (gp_span(m, p, 1))
        m->heap[p] = (uint8_t)v;
}
static int64_t gp_get32(xx_gentee_ppm *m, int64_t p)
{
    const uint8_t *b;
    if (!gp_span(m, p, 4))
        return 0;
    b = m->heap + p;
    return (int64_t)b[0] | ((int64_t)b[1] << 8) | ((int64_t)b[2] << 16) | ((int64_t)b[3] << 24);
}
static void gp_put32(xx_gentee_ppm *m, int64_t p, int64_t v)
{
    unsigned i;
    if (!gp_span(m, p, 4))
        return;
    for (i = 0; i < 4; ++i)
        m->heap[p + i] = (uint8_t)((uint64_t)v >> (8 * i));
}
static int64_t gp_src(xx_gentee_ppm *m, const uint8_t *src, int64_t n, int64_t p)
{
    if (p < 0 || p >= n)
    {
        m->error = 1;
        return 0;
    }
    return src[p];
}
static void gp_move(xx_gentee_ppm *m, int64_t dst, int64_t src, int64_t n)
{
    if (gp_span(m, dst, n) && gp_span(m, src, n))
        memmove(m->heap + dst, m->heap + src, (size_t)n);
}
static void gp_copyout(xx_gentee_ppm *m, uint8_t *dst, int64_t src, int64_t n)
{
    if (n < 0 || n > 6)
    {
        m->error = 1;
        return;
    }
    if (gp_span(m, src, n))
        memcpy(dst, m->heap + src, (size_t)n);
}
static void gp_copyin(xx_gentee_ppm *m, int64_t dst, const uint8_t *src, int64_t n)
{
    if (n < 0 || n > 6)
    {
        m->error = 1;
        return;
    }
    if (gp_span(m, dst, n))
        memcpy(m->heap + dst, src, (size_t)n);
}
static int64_t gp_div(xx_gentee_ppm *m, int64_t a, int64_t b)
{
    if (b <= 0 || a < 0)
    {
        m->error = __LINE__;
        return 0;
    }
    return a / b;
}
static void gp_fill(int64_t *a, size_t n, int64_t v)
{
    size_t i;
    for (i = 0; i < n; ++i)
        a[i] = v;
}
static int gp_tick(xx_gentee_ppm *m)
{
    if (m->error)
        return 0;
    if (m->fuel == 0)
    {
        m->error = __LINE__;
        return 0;
    }
    --m->fuel;
    return 1;
}
static int64_t gp_restart_model(xx_gentee_ppm *m);
static int64_t gp_start_model(xx_gentee_ppm *m, int64_t order);
static int64_t gp_split(xx_gentee_ppm *m, int64_t blk, int64_t oldi, int64_t newi);
static int64_t gp_alloc_rare(xx_gentee_ppm *m, int64_t indx);
static int64_t gp_alloc(xx_gentee_ppm *m, int64_t indx);
static int64_t gp_rescale(xx_gentee_ppm *m, int64_t mc);
static int64_t gp_create_successors(xx_gentee_ppm *m, int64_t skip, int64_t p1, int64_t pc);
static int64_t gp__restart(xx_gentee_ppm *m);
static int64_t gp_update_model(xx_gentee_ppm *m, int64_t mc);
static int64_t gp_decode(xx_gentee_ppm *m, const uint8_t *src, int64_t n, uint8_t *out, int64_t order, int64_t limit);
static int64_t gp_glue(xx_gentee_ppm *m);

/* Free nodes use the original 12-byte unit: stamp/u16 units/next/prev.
 * The sentinel is held separately so offset zero remains text storage. */
static void gp_unlink(xx_gentee_ppm *m, int64_t p, int64_t *head)
{
    int64_t next = gp_get32(m, p + 4), prev = gp_get32(m, p + 8);
    if (prev)
        gp_put32(m, prev + 4, next);
    else
        *head = next;
    if (next)
        gp_put32(m, next + 8, prev);
}
static int64_t gp_glue(xx_gentee_ppm *m)
{
    int64_t head = 0, p, q, n, n1, i, sz, c, k;
    if (m->LoUnit != m->HiUnit)
        gp_put8(m, m->LoUnit, 0);
    for (i = 0; i < 38; ++i)
    {
        p = m->FreeList[i];
        while (p)
        {
            if (!gp_tick(m))
                return 0;
            q = gp_get32(m, p);
            gp_put8(m, p, 255);
            gp_put8(m, p + 1, 255);
            gp_put8(m, p + 2, I2U[i]);
            gp_put8(m, p + 3, 0);
            gp_put32(m, p + 4, head);
            gp_put32(m, p + 8, 0);
            if (head)
                gp_put32(m, head + 8, p);
            head = p;
            p = q;
        }
        m->FreeList[i] = 0;
    }
    p = head;
    while (p)
    {
        if (!gp_tick(m))
            return 0;
        n = gp_get8(m, p + 2) + (gp_get8(m, p + 3) << 8);
        for (;;)
        {
            if (!gp_tick(m))
                return 0;
            q = p + n * 12;
            if (gp_get8(m, q) != 255 || gp_get8(m, q + 1) != 255)
                break;
            n1 = gp_get8(m, q + 2) + (gp_get8(m, q + 3) << 8);
            if (n1 <= 0 || n + n1 >= 65536)
                break;
            gp_unlink(m, q, &head);
            n += n1;
            gp_put8(m, p + 2, n);
            gp_put8(m, p + 3, n >> 8);
        }
        p = gp_get32(m, p + 4);
    }
    while (head)
    {
        if (!gp_tick(m))
            return 0;
        p = head;
        sz = gp_get8(m, p + 2) + (gp_get8(m, p + 3) << 8);
        gp_unlink(m, p, &head);
        if (sz > 128)
        {
            c = (sz - 1) >> 7;
            sz -= c << 7;
            while (c--)
            {
                if (!gp_tick(m))
                    return 0;
                gp_put32(m, p, m->FreeList[37]);
                m->FreeList[37] = p;
                p += 1536;
            }
        }
        i = U2I[gp_index(m, sz - 1, 128)];
        if (I2U[gp_index(m, i, 38)] != sz)
        {
            --i;
            k = sz - I2U[gp_index(m, i, 38)];
            q = p + (sz - k) * 12;
            gp_put32(m, q, m->FreeList[gp_index(m, k - 1, 38)]);
            m->FreeList[gp_index(m, k - 1, 38)] = q;
        }
        gp_put32(m, p, m->FreeList[gp_index(m, i, 38)]);
        m->FreeList[gp_index(m, i, 38)] = p;
    }
    return 0;
}

static int64_t gp_restart_model(xx_gentee_ppm *m)
{
    int64_t i = 0, k = 0, mo = 0, p = 0, r = 0, root = 0, size = 0, st = 0, table_row = 0, v = 0, val = 0;
    size = m->size;
    m->restarts = (m->restarts + 1LL);
    gp_fill(m->CharMask, 256, 0LL);
    mo = m->MaxOrder;
    m->InitRL = ((4294967295LL - ((mo < 12LL) ? mo : 12LL)) & 4294967295LL);
    m->RunLength = m->InitRL;
    gp_fill(m->FreeList, 38, 0LL);
    m->pText = 0LL;
    m->HiUnit = size;
    m->UnitsStart = (size - (84LL * gp_div(m, gp_div(m, size, 8LL), 12LL)));
    m->LoUnit = (size - (84LL * gp_div(m, gp_div(m, size, 8LL), 12LL)));
    m->GlueCount = 0LL;
    m->HiUnit = (m->HiUnit - 12LL);
    root = m->HiUnit;
    m->MaxContext = root;
    gp_put32(m, (root + 8LL), 0LL);
    m->OrderFall = mo;
    gp_put8(m, root, 255LL);
    gp_put8(m, (root + 2LL), 1LL);
    gp_put8(m, (root + 3LL), 1LL);
    st = m->LoUnit;
    gp_put32(m, (root + 4LL), st);
    m->FoundState = st;
    m->LoUnit = (m->LoUnit + 1536LL);
    m->PrevSuccess = 0LL;
    for (i = 0; i < 256LL; ++i)
    {
        if (!gp_tick(m))
            return 0;
        p = (st + (6LL * i));
        gp_put8(m, p, i);
        gp_put8(m, (p + 1LL), 1LL);
        gp_put8(m, (p + 2LL), 0LL);
        gp_put8(m, (p + 3LL), 0LL);
        gp_put8(m, (p + 4LL), 0LL);
        gp_put8(m, (p + 5LL), 0LL);
    }
    i = 0LL;
    for (table_row = 0; table_row < 25LL; ++table_row)
    {
        if (!gp_tick(m))
            return 0;
        while ((QT[gp_index(m, i, 197)] == table_row))
        {
            if (!gp_tick(m))
                return 0;
            i = (i + 1LL);
        }
        for (k = 0; k < 8LL; ++k)
        {
            if (!gp_tick(m))
                return 0;
            val = ((16384LL - gp_div(m, INIT_BIN_ESC[gp_index(m, k, 8)], (i + 1LL))) & 65535LL);
            for (r = 0; r < 8LL; ++r)
            {
                if (!gp_tick(m))
                    return 0;
                m->BinSumm[gp_index(m, (((table_row * 64LL) + k) + (8LL * r)), 1600)] = val;
            }
        }
    }
    i = 0LL;
    for (table_row = 0; table_row < 24LL; ++table_row)
    {
        if (!gp_tick(m))
            return 0;
        while ((TT[gp_index(m, i, 256)] == table_row))
        {
            if (!gp_tick(m))
                return 0;
            i = (i + 1LL);
        }
        v = (((i << 4LL) + 40LL) & 65535LL);
        for (k = 0; k < 32LL; ++k)
        {
            if (!gp_tick(m))
                return 0;
            m->SeeSumm[gp_index(m, ((table_row * 32LL) + k), 768)] = v;
        }
    }
    gp_fill(m->SeeShift, 768, 3LL);
    gp_fill(m->SeeCount, 768, 7LL);
    m->model = 1;
    return 0;
}

static int64_t gp_start_model(xx_gentee_ppm *m, int64_t order)
{
    int64_t of = 0, pc = 0, s = 0;
    m->EscCount = 1LL;
    if ((order < 2LL))
    {
        if ((!m->model))
        {
            m->error = __LINE__;
            return 0;
        }
        gp_fill(m->CharMask, 256, 0LL);
        of = m->MaxOrder;
        pc = m->MaxContext;
        while (1)
        {
            if (!gp_tick(m))
                return 0;
            s = gp_get32(m, (pc + 8LL));
            if ((!s))
            {
                break;
            }
            pc = s;
            of = (of - 1LL);
        }
        m->OrderFall = of;
        m->FoundState = gp_get32(m, (pc + 4LL));
    }
    else
    {
        m->MaxOrder = order;
        gp_restart_model(m);
    }
    return 0;
}

static int64_t gp_split(xx_gentee_ppm *m, int64_t blk, int64_t oldi, int64_t newi)
{
    int64_t k = 0, nd = 0, p = 0;
    nd = (I2U[gp_index(m, oldi, 38)] - I2U[gp_index(m, newi, 38)]);
    p = (blk + (I2U[gp_index(m, newi, 38)] * 12LL));
    k = U2I[gp_index(m, (nd - 1LL), 128)];
    if ((I2U[gp_index(m, k, 38)] != nd))
    {
        k = (k - 1LL);
        gp_put32(m, p, m->FreeList[gp_index(m, k, 38)]);
        m->FreeList[gp_index(m, k, 38)] = p;
        p = (p + (I2U[gp_index(m, k, 38)] * 12LL));
        nd = (nd - I2U[gp_index(m, k, 38)]);
    }
    k = U2I[gp_index(m, (nd - 1LL), 128)];
    gp_put32(m, p, m->FreeList[gp_index(m, k, 38)]);
    m->FreeList[gp_index(m, k, 38)] = p;
    return 0;
}

static int64_t gp_alloc_rare(xx_gentee_ppm *m, int64_t indx)
{
    int64_t blk = 0, i = 0, n = 0, p = 0;
    if ((m->GlueCount == 0LL))
    {
        m->GlueCount = 255LL;
        gp_glue(m);
        p = m->FreeList[gp_index(m, indx, 38)];
        if (p)
        {
            m->FreeList[gp_index(m, indx, 38)] = gp_get32(m, p);
            return p;
        }
    }
    i = indx;
    while (1)
    {
        if (!gp_tick(m))
            return 0;
        i = (i + 1LL);
        if ((i == 38LL))
        {
            m->GlueCount = ((m->GlueCount - 1LL) & 255LL);
            n = (I2U[gp_index(m, indx, 38)] * 12LL);
            if (((m->UnitsStart - m->pText) > n))
            {
                m->UnitsStart = (m->UnitsStart - n);
                return m->UnitsStart;
            }
            return 0LL;
        }
        if (m->FreeList[gp_index(m, i, 38)])
        {
            break;
        }
    }
    blk = m->FreeList[gp_index(m, i, 38)];
    m->FreeList[gp_index(m, i, 38)] = gp_get32(m, blk);
    gp_split(m, blk, i, indx);
    return blk;
    return 0;
}

static int64_t gp_alloc(xx_gentee_ppm *m, int64_t indx)
{
    int64_t nl = 0, p = 0;
    p = m->FreeList[gp_index(m, indx, 38)];
    if (p)
    {
        m->FreeList[gp_index(m, indx, 38)] = gp_get32(m, p);
        return p;
    }
    p = m->LoUnit;
    nl = (p + (I2U[gp_index(m, indx, 38)] * 12LL));
    if ((nl <= m->HiUnit))
    {
        m->LoUnit = nl;
        return p;
    }
    return gp_alloc_rare(m, indx);
    return 0;
}

static int64_t gp_rescale(xx_gentee_ppm *m, int64_t mc)
{
    int64_t _ = 0, adder = 0, esc = 0, f = 0, fl = 0, i = 0, i0 = 0, i1 = 0, k = 0, n = 0, n0 = 0, n1 = 0, ns = 0, old_ns = 0, p = 0, p1 = 0, q = 0, stats = 0,
            summ = 0, sym = 0, t = 0;
    uint8_t tbuf[6];
    uint8_t succ[4];
    old_ns = gp_get8(m, mc);
    i = old_ns;
    stats = gp_get32(m, (mc + 4LL));
    p = m->FoundState;
    while ((p != stats))
    {
        if (!gp_tick(m))
            return 0;
        gp_copyout(m, tbuf, p, (p + 6LL) - p);
        gp_move(m, p, (p - 6LL), ((p + 6LL) - p));
        gp_copyin(m, (p - 6LL), tbuf, (p - (p - 6LL)));
        p = (p - 6LL);
    }
    f = ((gp_get8(m, (p + 1LL)) + 4LL) & 255LL);
    gp_put8(m, (p + 1LL), f);
    summ = (((gp_get8(m, (mc + 2LL)) | (gp_get8(m, (mc + 3LL)) << 8LL)) + 4LL) & 65535LL);
    esc = (summ - f);
    adder = ((m->OrderFall != 0LL) ? 1LL : 0LL);
    f = ((f + adder) >> 1LL);
    gp_put8(m, (p + 1LL), f);
    summ = f;
    while (1)
    {
        if (!gp_tick(m))
            return 0;
        p = (p + 6LL);
        f = gp_get8(m, (p + 1LL));
        esc = (esc - f);
        f = ((f + adder) >> 1LL);
        gp_put8(m, (p + 1LL), f);
        summ = (summ + f);
        if ((gp_get8(m, (p - 5LL)) < f))
        {
            gp_copyout(m, tbuf, p, (p + 6LL) - p);
            p1 = p;
            while (1)
            {
                if (!gp_tick(m))
                    return 0;
                gp_move(m, p1, (p1 - 6LL), ((p1 + 6LL) - p1));
                p1 = (p1 - 6LL);
                if (((p1 == stats) || (gp_get8(m, (p1 - 5LL)) >= f)))
                {
                    break;
                }
            }
            gp_copyin(m, p1, tbuf, ((p1 + 6LL) - p1));
        }
        i = (i - 1LL);
        if ((i == 0LL))
        {
            break;
        }
    }
    summ = (summ & 65535LL);
    if ((gp_get8(m, (p + 1LL)) == 0LL))
    {
        i = 0LL;
        while (1)
        {
            if (!gp_tick(m))
                return 0;
            i = (i + 1LL);
            p = (p - 6LL);
            if ((gp_get8(m, (p + 1LL)) != 0LL))
            {
                break;
            }
        }
        esc = (esc + i);
        ns = ((old_ns - i) & 255LL);
        gp_put8(m, mc, ns);
        if ((ns == 0LL))
        {
            sym = gp_get8(m, stats);
            f = gp_get8(m, (stats + 1LL));
            gp_copyout(m, succ, (stats + 2LL), (stats + 6LL) - (stats + 2LL));
            f = (gp_div(m, (((2LL * f) + esc) - 1LL), esc) & 255LL);
            if ((f > 41LL))
            {
                f = 41LL;
            }
            k = U2I[gp_index(m, (old_ns >> 1LL), 128)];
            gp_put32(m, stats, m->FreeList[gp_index(m, k, 38)]);
            m->FreeList[gp_index(m, k, 38)] = stats;
            m->FoundState = (mc + 2LL);
            gp_put8(m, (mc + 2LL), sym);
            gp_put8(m, (mc + 3LL), f);
            gp_copyin(m, (mc + 4LL), succ, ((mc + 8LL) - (mc + 4LL)));
            gp_put8(m, (mc + 1LL), (((gp_get8(m, (mc + 1LL)) & 16LL) + HB2[gp_index(m, sym, 256)]) & 255LL));
            return 0;
        }
        gp_put8(m, (mc + 2LL), (summ & 255LL));
        gp_put8(m, (mc + 3LL), (summ >> 8LL));
        n0 = ((old_ns + 2LL) >> 1LL);
        n1 = ((ns + 2LL) >> 1LL);
        if ((n0 != n1))
        {
            i0 = U2I[gp_index(m, (n0 - 1LL), 128)];
            i1 = U2I[gp_index(m, (n1 - 1LL), 128)];
            if ((i0 != i1))
            {
                q = m->FreeList[gp_index(m, i1, 38)];
                if (q)
                {
                    m->FreeList[gp_index(m, i1, 38)] = gp_get32(m, q);
                    n = (I2U[gp_index(m, i1, 38)] * 12LL);
                    gp_move(m, q, stats, ((q + n) - q));
                    gp_put32(m, stats, m->FreeList[gp_index(m, i0, 38)]);
                    m->FreeList[gp_index(m, i0, 38)] = stats;
                    stats = q;
                    gp_put32(m, (mc + 4LL), stats);
                }
                else
                {
                    gp_split(m, stats, i0, i1);
                }
            }
        }
        fl = (gp_get8(m, (mc + 1LL)) & 247LL);
        p = (stats + (6LL * ns));
        for (_ = 0; _ < (ns + 1LL); ++_)
        {
            if (!gp_tick(m))
                return 0;
            fl = (fl | HB2[gp_index(m, gp_get8(m, p), 256)]);
            p = (p - 6LL);
        }
        gp_put8(m, (mc + 1LL), fl);
    }
    summ = (((summ + esc) - (esc >> 1LL)) & 65535LL);
    gp_put8(m, (mc + 2LL), (summ & 255LL));
    gp_put8(m, (mc + 3LL), (summ >> 8LL));
    gp_put8(m, (mc + 1LL), (gp_get8(m, (mc + 1LL)) | 4LL));
    m->FoundState = gp_get32(m, (mc + 4LL));
    return 0;
}

static int64_t gp_create_successors(xx_gentee_ppm *m, int64_t skip, int64_t p1, int64_t pc)
{
    int64_t c = 0, cf = 0, first = 0, flags = 0, fs = 0, fsym = 0, noloop = 0, ns = 0, p = 0, s = 0, s0 = 0, uf = 0, up = 0, usucc = 0, usym = 0;
    int64_t ps[256], ps_count = 0, list_i = 0;
    fs = m->FoundState;
    up = gp_get32(m, (fs + 2LL));
    fsym = gp_get8(m, fs);
    ps_count = 0;
    noloop = 0;
    if ((!skip))
    {
        ps[gp_index(m, ps_count++, 256)] = fs;
        if ((!gp_get32(m, (pc + 8LL))))
        {
            noloop = 1;
        }
    }
    if ((!noloop))
    {
        first = 1;
        while (1)
        {
            if (!gp_tick(m))
                return 0;
            if ((first && p1))
            {
                p = p1;
                pc = gp_get32(m, (pc + 8LL));
            }
            else
            {
                pc = gp_get32(m, (pc + 8LL));
                if (gp_get8(m, pc))
                {
                    p = gp_get32(m, (pc + 4LL));
                    while ((gp_get8(m, p) != fsym))
                    {
                        if (!gp_tick(m))
                            return 0;
                        p = (p + 6LL);
                    }
                }
                else
                {
                    p = (pc + 2LL);
                }
            }
            first = 0;
            s = gp_get32(m, (p + 2LL));
            if ((s != up))
            {
                pc = s;
                break;
            }
            ps[gp_index(m, ps_count++, 256)] = p;
            if ((!gp_get32(m, (pc + 8LL))))
            {
                break;
            }
        }
    }
    if ((!ps_count))
    {
        return pc;
    }
    usym = gp_get8(m, up);
    usucc = (up + 1LL);
    ns = gp_get8(m, pc);
    if (ns)
    {
        p = gp_get32(m, (pc + 4LL));
        while ((gp_get8(m, p) != usym))
        {
            if (!gp_tick(m))
                return 0;
            p = (p + 6LL);
        }
        cf = (gp_get8(m, (p + 1LL)) - 1LL);
        s0 = (((gp_get8(m, (pc + 2LL)) | (gp_get8(m, (pc + 3LL)) << 8LL)) - ns) - cf);
        if (((2LL * cf) <= s0))
        {
            uf = (((5LL * cf) > s0) ? 1LL : 0LL);
        }
        else
        {
            uf = gp_div(m, (((cf + (2LL * s0)) - 3LL) & 4294967295LL), s0);
        }
        uf = ((uf + 1LL) & 255LL);
    }
    else
    {
        uf = gp_get8(m, (pc + 3LL));
    }
    flags = (((2LL * HB2[gp_index(m, fsym, 256)]) + HB2[gp_index(m, usym, 256)]) & 255LL);
    while (ps_count)
    {
        if (!gp_tick(m))
            return 0;
        if ((m->HiUnit != m->LoUnit))
        {
            m->HiUnit = (m->HiUnit - 12LL);
            c = m->HiUnit;
        }
        else
        {
            if (m->FreeList[gp_index(m, 0LL, 38)])
            {
                c = m->FreeList[gp_index(m, 0LL, 38)];
                m->FreeList[gp_index(m, 0LL, 38)] = gp_get32(m, c);
            }
            else
            {
                c = gp_alloc_rare(m, 0LL);
                if ((!c))
                {
                    return 0LL;
                }
            }
        }
        gp_put8(m, c, 0LL);
        gp_put8(m, (c + 1LL), flags);
        gp_put8(m, (c + 2LL), usym);
        gp_put8(m, (c + 3LL), uf);
        gp_put32(m, (c + 4LL), usucc);
        gp_put32(m, (c + 8LL), pc);
        gp_put32(m, (ps[gp_index(m, --ps_count, 256)] + 2LL), c);
        pc = c;
    }
    return pc;
    return 0;
}

static int64_t gp__restart(xx_gentee_ppm *m)
{
    gp_restart_model(m);
    m->EscCount = 0LL;
    return 0;
}

static int64_t gp_update_model(xx_gentee_ppm *m, int64_t mc)
{
    int64_t cf = 0, cs = 0, f = 0, ffreq = 0, flag = 0, fs = 0, fsucc = 0, fsym = 0, i0 = 0, i1 = 0, n = 0, ns = 0, ns1 = 0, p = 0, pc = 0, q = 0, s = 0,
            s0 = 0, sf = 0, st = 0, succ = 0, t = 0;
    uint8_t tbuf[6];
    fs = m->FoundState;
    fsym = gp_get8(m, fs);
    ffreq = gp_get8(m, (fs + 1LL));
    fsucc = gp_get32(m, (fs + 2LL));
    p = 0LL;
    if ((ffreq < 31LL))
    {
        pc = gp_get32(m, (mc + 8LL));
        if (pc)
        {
            if (gp_get8(m, pc))
            {
                p = gp_get32(m, (pc + 4LL));
                if ((gp_get8(m, p) != fsym))
                {
                    p = (p + 6LL);
                    while ((gp_get8(m, p) != fsym))
                    {
                        if (!gp_tick(m))
                            return 0;
                        p = (p + 6LL);
                    }
                    if ((gp_get8(m, (p - 5LL)) <= gp_get8(m, (p + 1LL))))
                    {
                        gp_copyout(m, tbuf, p, (p + 6LL) - p);
                        gp_move(m, p, (p - 6LL), ((p + 6LL) - p));
                        gp_copyin(m, (p - 6LL), tbuf, (p - (p - 6LL)));
                        p = (p - 6LL);
                    }
                }
                f = gp_get8(m, (p + 1LL));
                if ((f < 115LL))
                {
                    gp_put8(m, (p + 1LL), (f + 2LL));
                    s = (((gp_get8(m, (pc + 2LL)) | (gp_get8(m, (pc + 3LL)) << 8LL)) + 2LL) & 65535LL);
                    gp_put8(m, (pc + 2LL), (s & 255LL));
                    gp_put8(m, (pc + 3LL), (s >> 8LL));
                }
            }
            else
            {
                p = (pc + 2LL);
                f = gp_get8(m, (p + 1LL));
                if ((f < 32LL))
                {
                    gp_put8(m, (p + 1LL), (f + 1LL));
                }
            }
        }
    }
    if ((m->OrderFall == 0LL))
    {
        cs = gp_create_successors(m, 1LL, p, mc);
        gp_put32(m, (m->FoundState + 2LL), cs);
        m->MaxContext = cs;
        if ((!cs))
        {
            gp__restart(m);
        }
        return 0;
    }
    gp_put8(m, m->pText, fsym);
    m->pText = (m->pText + 1LL);
    succ = m->pText;
    if ((succ >= m->UnitsStart))
    {
        gp__restart(m);
        return 0;
    }
    if (fsucc)
    {
        if ((succ >= fsucc))
        {
            fsucc = gp_create_successors(m, 0LL, p, mc);
            if ((!fsucc))
            {
                gp__restart(m);
                return 0;
            }
        }
        m->OrderFall = (m->OrderFall - 1LL);
        if ((m->OrderFall == 0LL))
        {
            succ = fsucc;
            if ((m->MaxContext != mc))
            {
                m->pText = (m->pText - 1LL);
            }
        }
    }
    else
    {
        gp_put32(m, (m->FoundState + 2LL), succ);
        fsucc = mc;
    }
    ns = gp_get8(m, mc);
    flag = HB2[gp_index(m, fsym, 256)];
    s0 = (((gp_get8(m, (mc + 2LL)) | (gp_get8(m, (mc + 3LL)) << 8LL)) - ffreq) - ns);
    pc = m->MaxContext;
    while ((pc != mc))
    {
        if (!gp_tick(m))
            return 0;
        ns1 = gp_get8(m, pc);
        if (ns1)
        {
            if ((ns1 & 1LL))
            {
                n = ((ns1 + 1LL) >> 1LL);
                i0 = U2I[gp_index(m, (n - 1LL), 128)];
                i1 = U2I[gp_index(m, n, 128)];
                if ((i0 != i1))
                {
                    q = gp_alloc(m, i1);
                    if ((!q))
                    {
                        gp__restart(m);
                        return 0;
                    }
                    st = gp_get32(m, (pc + 4LL));
                    gp_move(m, q, st, ((q + (n * 12LL)) - q));
                    gp_put32(m, st, m->FreeList[gp_index(m, i0, 38)]);
                    m->FreeList[gp_index(m, i0, 38)] = st;
                    gp_put32(m, (pc + 4LL), q);
                }
            }
            sf = ((gp_get8(m, (pc + 2LL)) | (gp_get8(m, (pc + 3LL)) << 8LL)) + ((((3LL * ns1) + 1LL) < ns) ? 1LL : 0LL));
        }
        else
        {
            q = gp_alloc(m, 0LL);
            if ((!q))
            {
                gp__restart(m);
                return 0;
            }
            gp_move(m, q, (pc + 2LL), ((q + 6LL) - q));
            gp_put32(m, (pc + 4LL), q);
            f = gp_get8(m, (q + 1LL));
            f = ((f < 30LL) ? (2LL * f) : 120LL);
            gp_put8(m, (q + 1LL), f);
            sf = ((f + m->InitEsc) + ((ns > 2LL) ? 1LL : 0LL));
        }
        sf = (sf & 65535LL);
        cf = ((2LL * ffreq) * (sf + 6LL));
        t = ((s0 + sf) & 4294967295LL);
        if ((cf < (6LL * t)))
        {
            cf = ((1LL + (cf > t)) + (cf >= (4LL * t)));
            sf = (sf + 4LL);
        }
        else
        {
            cf = (((4LL + (cf > (9LL * t))) + (cf > (12LL * t))) + (cf > (15LL * t)));
            sf = (sf + cf);
        }
        sf = (sf & 65535LL);
        gp_put8(m, (pc + 2LL), (sf & 255LL));
        gp_put8(m, (pc + 3LL), (sf >> 8LL));
        ns1 = ((ns1 + 1LL) & 255LL);
        gp_put8(m, pc, ns1);
        st = (gp_get32(m, (pc + 4LL)) + (6LL * ns1));
        gp_put8(m, st, fsym);
        gp_put8(m, (st + 1LL), cf);
        gp_put32(m, (st + 2LL), succ);
        gp_put8(m, (pc + 1LL), (gp_get8(m, (pc + 1LL)) | flag));
        pc = gp_get32(m, (pc + 8LL));
    }
    m->MaxContext = fsucc;
    return 0;
}

static int64_t gp_decode(xx_gentee_ppm *m, const uint8_t *src, int64_t n, uint8_t *out, int64_t order, int64_t limit)
{
    int64_t _ = 0, bs = 0, c = 0, code = 0, count = 0, e = 0, esc = 0, f = 0, fs = 0, hi = 0, hicnt = 0, i = 0, idx = 0, lo = 0, low = 0, mc = 0, nm = 0,
            ns = 0, outlen = 0, p = 0, pos = 0, ps = 0, r = 0, rng = 0, rs = 0, s = 0, scale = 0, see = 0, sfx = 0, sh = 0, succ = 0, summ = 0, t = 0;
    uint8_t tbuf[6];
    int64_t pps[256], pps_count = 0, list_i = 0;
    if (!m->heap || n < 4 || order < 1 || order > 16 || limit < 0)
    {
        m->error = 1;
        return 0;
    }
    code = ((int64_t)src[0] << 24) | ((int64_t)src[1] << 16) | ((int64_t)src[2] << 8) | src[3];
    pos = 4LL;
    low = 0LL;
    rng = 4294967295LL;
    gp_start_model(m, order);
    outlen = 0;
    while (1)
    {
        if (!gp_tick(m))
            return 0;
        mc = m->MaxContext;
        ns = gp_get8(m, mc);
        if (ns)
        {
            p = gp_get32(m, (mc + 4LL));
            summ = (gp_get8(m, (mc + 2LL)) | (gp_get8(m, (mc + 3LL)) << 8LL));
            rng = gp_div(m, rng, summ);
            if ((rng == 0LL))
            {
                m->error = __LINE__;
                return 0;
            }
            count = gp_div(m, ((code - low) & 4294967295LL), rng);
            f = gp_get8(m, (p + 1LL));
            if ((count < f))
            {
                ps = (((2LL * f) > summ) ? 1LL : 0LL);
                m->PrevSuccess = ps;
                m->RunLength = ((m->RunLength + ps) & 4294967295LL);
                lo = 0LL;
                hi = f;
                fs = p;
                m->FoundState = p;
                f = (f + 4LL);
                gp_put8(m, (p + 1LL), f);
                summ = ((summ + 4LL) & 65535LL);
                gp_put8(m, (mc + 2LL), (summ & 255LL));
                gp_put8(m, (mc + 3LL), (summ >> 8LL));
                if ((f > 124LL))
                {
                    gp_rescale(m, mc);
                }
            }
            else
            {
                m->PrevSuccess = 0LL;
                hi = f;
                i = ns;
                fs = 0LL;
                while (1)
                {
                    if (!gp_tick(m))
                        return 0;
                    p = (p + 6LL);
                    f = gp_get8(m, (p + 1LL));
                    hi = (hi + f);
                    if ((hi > count))
                    {
                        fs = p;
                        break;
                    }
                    i = (i - 1LL);
                    if ((i == 0LL))
                    {
                        break;
                    }
                }
                if (fs)
                {
                    lo = (hi - f);
                    f = (f + 4LL);
                    gp_put8(m, (p + 1LL), f);
                    summ = ((summ + 4LL) & 65535LL);
                    gp_put8(m, (mc + 2LL), (summ & 255LL));
                    gp_put8(m, (mc + 3LL), (summ >> 8LL));
                    if ((gp_get8(m, (p - 5LL)) < f))
                    {
                        gp_copyout(m, tbuf, p, (p + 6LL) - p);
                        gp_move(m, p, (p - 6LL), ((p + 6LL) - p));
                        gp_copyin(m, (p - 6LL), tbuf, (p - (p - 6LL)));
                        fs = (p - 6LL);
                        m->FoundState = fs;
                        if ((f > 124LL))
                        {
                            gp_rescale(m, mc);
                        }
                    }
                    else
                    {
                        m->FoundState = fs;
                    }
                }
                else
                {
                    lo = hi;
                    hi = summ;
                    e = m->EscCount;
                    for (_ = 0; _ < (ns + 1LL); ++_)
                    {
                        if (!gp_tick(m))
                            return 0;
                        m->CharMask[gp_index(m, gp_get8(m, p), 256)] = e;
                        p = (p - 6LL);
                    }
                    m->NumMasked = ns;
                    m->FoundState = 0LL;
                    if ((hi <= lo))
                    {
                        m->error = __LINE__;
                        return 0;
                    }
                }
            }
            low = ((low + (lo * rng)) & 4294967295LL);
            rng = ((rng * (hi - lo)) & 4294967295LL);
        }
        else
        {
            rs = (mc + 2LL);
            f = gp_get8(m, (rs + 1LL));
            sfx = gp_get32(m, (mc + 8LL));
            idx = ((((QT[gp_index(m, (f - 1LL), 197)] * 64LL) + NS2BS[gp_index(m, gp_get8(m, sfx), 256)]) + gp_get8(m, (mc + 1LL))) + m->PrevSuccess);
            if ((m->RunLength & 2147483648LL))
            {
                idx = (idx + 32LL);
            }
            bs = m->BinSumm[gp_index(m, idx, 1600)];
            rng = (rng >> 14LL);
            if ((rng == 0LL))
            {
                m->error = __LINE__;
                return 0;
            }
            count = gp_div(m, ((code - low) & 4294967295LL), rng);
            if ((count < bs))
            {
                fs = rs;
                m->FoundState = rs;
                if ((f < 196LL))
                {
                    gp_put8(m, (rs + 1LL), (f + 1LL));
                }
                m->BinSumm[gp_index(m, idx, 1600)] = (((bs - ((bs + 32LL) >> 7LL)) + 128LL) & 65535LL);
                m->PrevSuccess = 1LL;
                m->RunLength = ((m->RunLength + 1LL) & 4294967295LL);
                rng = ((rng * bs) & 4294967295LL);
            }
            else
            {
                low = ((low + (bs * rng)) & 4294967295LL);
                rng = ((rng * (16384LL - bs)) & 4294967295LL);
                bs = ((bs - ((bs + 32LL) >> 7LL)) & 65535LL);
                m->BinSumm[gp_index(m, idx, 1600)] = bs;
                m->InitEsc = EXP_ESCAPE[gp_index(m, (bs >> 10LL), 16)];
                m->CharMask[gp_index(m, gp_get8(m, rs), 256)] = m->EscCount;
                m->PrevSuccess = 0LL;
                m->NumMasked = 0LL;
                fs = 0LL;
                m->FoundState = 0LL;
            }
        }
        while ((!fs))
        {
            if (!gp_tick(m))
                return 0;
            while (1)
            {
                if (!gp_tick(m))
                    return 0;
                if ((((low ^ (low + rng)) & 4294967295LL) >= 16777216LL))
                {
                    if ((rng >= 32768LL))
                    {
                        break;
                    }
                    rng = ((-low) & 32767LL);
                }
                if ((pos >= n))
                {
                    m->error = __LINE__;
                    return 0;
                }
                code = (((code << 8LL) | gp_src(m, src, n, pos)) & 4294967295LL);
                pos = (pos + 1LL);
                low = ((low << 8LL) & 4294967295LL);
                rng = ((rng << 8LL) & 4294967295LL);
            }
            nm = m->NumMasked;
            while (1)
            {
                if (!gp_tick(m))
                    return 0;
                m->OrderFall = (m->OrderFall + 1LL);
                mc = gp_get32(m, (mc + 8LL));
                if ((!mc))
                {
                    m->used = (size_t)pos;
                    return outlen;
                }
                if ((gp_get8(m, mc) != nm))
                {
                    break;
                }
            }
            ns = gp_get8(m, mc);
            if ((ns != 255LL))
            {
                sfx = gp_get32(m, (mc + 8LL));
                summ = (gp_get8(m, (mc + 2LL)) | (gp_get8(m, (mc + 3LL)) << 8LL));
                see = ((((32LL * TT[gp_index(m, (ns - 1LL), 256)]) + (((gp_get8(m, sfx) + nm) > (2LL * ns)) ? 2LL : 0LL)) +
                        ((summ > (11LL * (ns + 1LL))) ? 1LL : 0LL)) +
                       gp_get8(m, (mc + 1LL)));
                s = m->SeeSumm[gp_index(m, see, 768)];
                r = (s >> m->SeeShift[gp_index(m, see, 768)]);
                m->SeeSumm[gp_index(m, see, 768)] = ((s - r) & 65535LL);
                esc = (r + ((r == 0LL) ? 1LL : 0LL));
            }
            else
            {
                see = (-1LL);
                esc = 1LL;
            }
            i = (ns - nm);
            if ((i <= 0LL))
            {
                m->error = __LINE__;
                return 0;
            }
            p = (gp_get32(m, (mc + 4LL)) - 6LL);
            e = m->EscCount;
            hicnt = 0LL;
            pps_count = 0;
            while (i)
            {
                if (!gp_tick(m))
                    return 0;
                p = (p + 6LL);
                while ((m->CharMask[gp_index(m, gp_get8(m, p), 256)] == e))
                {
                    if (!gp_tick(m))
                        return 0;
                    p = (p + 6LL);
                }
                hicnt = (hicnt + gp_get8(m, (p + 1LL)));
                pps[gp_index(m, pps_count++, 256)] = p;
                i = (i - 1LL);
            }
            scale = (esc + hicnt);
            rng = gp_div(m, rng, scale);
            if ((rng == 0LL))
            {
                m->error = __LINE__;
                return 0;
            }
            count = gp_div(m, ((code - low) & 4294967295LL), rng);
            if ((count < hicnt))
            {
                hi = 0LL;
                for (list_i = 0; list_i < pps_count; ++list_i)
                {
                    p = pps[list_i];
                    if (!gp_tick(m))
                        return 0;
                    hi = (hi + gp_get8(m, (p + 1LL)));
                    if ((hi > count))
                    {
                        break;
                    }
                }
                f = gp_get8(m, (p + 1LL));
                lo = (hi - f);
                fs = p;
                m->FoundState = p;
                f = (f + 4LL);
                gp_put8(m, (p + 1LL), f);
                summ = (((gp_get8(m, (mc + 2LL)) | (gp_get8(m, (mc + 3LL)) << 8LL)) + 4LL) & 65535LL);
                gp_put8(m, (mc + 2LL), (summ & 255LL));
                gp_put8(m, (mc + 3LL), (summ >> 8LL));
                if ((f > 124LL))
                {
                    gp_rescale(m, mc);
                }
                m->EscCount = ((e + 1LL) & 255LL);
                m->RunLength = m->InitRL;
                if ((see >= 0LL))
                {
                    sh = m->SeeShift[gp_index(m, see, 768)];
                    if ((sh < 7LL))
                    {
                        c = ((m->SeeCount[gp_index(m, see, 768)] - 1LL) & 255LL);
                        if ((c == 0LL))
                        {
                            m->SeeSumm[gp_index(m, see, 768)] = ((m->SeeSumm[gp_index(m, see, 768)] * 2LL) & 65535LL);
                            c = ((3LL << sh) & 255LL);
                            m->SeeShift[gp_index(m, see, 768)] = (sh + 1LL);
                        }
                        m->SeeCount[gp_index(m, see, 768)] = c;
                    }
                }
            }
            else
            {
                lo = hicnt;
                hi = scale;
                for (list_i = 0; list_i < pps_count; ++list_i)
                {
                    p = pps[list_i];
                    if (!gp_tick(m))
                        return 0;
                    m->CharMask[gp_index(m, gp_get8(m, p), 256)] = e;
                }
                if ((see >= 0LL))
                {
                    m->SeeSumm[gp_index(m, see, 768)] = ((m->SeeSumm[gp_index(m, see, 768)] + scale) & 65535LL);
                }
                m->NumMasked = ns;
            }
            low = ((low + (lo * rng)) & 4294967295LL);
            rng = ((rng * (hi - lo)) & 4294967295LL);
        }
        fs = m->FoundState;
        if ((outlen >= limit))
        {
            m->error = __LINE__;
            return 0;
        }
        out[gp_index(m, outlen++, limit)] = (uint8_t)gp_get8(m, fs);
        if ((m->OrderFall == 0LL))
        {
            succ = gp_get32(m, (fs + 2LL));
            if ((succ > m->pText))
            {
                m->MaxContext = succ;
                succ = (-1LL);
            }
        }
        else
        {
            succ = 0LL;
        }
        if ((succ != (-1LL)))
        {
            gp_update_model(m, mc);
            if ((m->EscCount == 0LL))
            {
                gp_fill(m->CharMask, 256, 0LL);
                m->EscCount = 1LL;
            }
        }
        while (1)
        {
            if (!gp_tick(m))
                return 0;
            if ((((low ^ (low + rng)) & 4294967295LL) >= 16777216LL))
            {
                if ((rng >= 32768LL))
                {
                    break;
                }
                rng = ((-low) & 32767LL);
            }
            if ((pos >= n))
            {
                m->error = __LINE__;
                return 0;
            }
            code = (((code << 8LL) | gp_src(m, src, n, pos)) & 4294967295LL);
            pos = (pos + 1LL);
            low = ((low << 8LL) & 4294967295LL);
            rng = ((rng << 8LL) & 4294967295LL);
        }
    }
    return 0;
}

xx_gentee_ppm *xx_gentee_ppm_create(void)
{
    xx_gentee_ppm *m = (xx_gentee_ppm *)xx_mem_alloc(sizeof(*m));
    if (m)
        memset(m, 0, sizeof(*m));
    return m;
}
void xx_gentee_ppm_stop(xx_gentee_ppm *m)
{
    if (!m)
        return;
    if (m->heap)
        xx_mem_free(m->heap);
    m->heap = NULL;
    m->size = 0;
    m->model = 0;
}
void xx_gentee_ppm_free(xx_gentee_ppm *m)
{
    if (m)
    {
        xx_gentee_ppm_stop(m);
        xx_mem_free(m);
    }
}
int xx_gentee_ppm_start(xx_gentee_ppm *m, unsigned mem_mb)
{
    size_t size;
    if (!m || mem_mb == 0 || mem_mb > 255)
        return 0;
    size = (size_t)mem_mb << 20;
    if (m->heap && (size_t)m->size == size)
        return !m->error;
    xx_gentee_ppm_stop(m);
    m->error = 0;
    m->heap = (uint8_t *)xx_mem_alloc(size);
    if (!m->heap)
        return 0;
    memset(m->heap, 0, size);
    m->size = (int64_t)size;
    return 1;
}
int xx_gentee_ppm_decode(xx_gentee_ppm *m, const uint8_t *src, size_t packed, unsigned order, uint8_t *out, size_t capacity, size_t *decoded, size_t *used)
{
    int64_t n;
    if (decoded)
        *decoded = 0;
    if (used)
        *used = 0;
    if (!m || m->error || !m->heap || !src || !out || capacity == 0 || capacity > 0x2000000U || packed > 0x80000000U)
        return 0;
    m->fuel = (uint64_t)capacity * 4096U + 1000000U;
    m->used = 0;
    n = gp_decode(m, src, (int64_t)packed, out, (int64_t)order, (int64_t)capacity);
    if (m->error || n < 0 || (uint64_t)n > capacity || m->used != packed)
    {
        if (!m->error)
            m->error = __LINE__;
        return 0;
    }
    if (decoded)
        *decoded = (size_t)n;
    if (used)
        *used = m->used;
    return 1;
}
int xx_gentee_ppm_error(const xx_gentee_ppm *m)
{
    return m ? m->error : -1;
}
