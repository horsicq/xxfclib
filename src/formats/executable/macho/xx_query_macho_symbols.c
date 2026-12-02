/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT */
#include "xxfclib/formats/executable/macho/xx_query_macho_symbols.h"
#include <string.h>

int xx_query_macho_open(const void *data, size_t n, uint32_t slice, xx_query_image *v)
{
    const uint8_t *p = data;
    uint64_t magic;
    uint64_t off;
    uint64_t sz;
    uint64_t at;
    uint64_t end = 0;
    uint64_t base = UINT64_MAX;
    uint64_t text_base = UINT64_MAX;
    uint32_t i;
    uint32_t count;
    if (!p || !v)
    {
        return -1;
    }
    memset(v, 0, sizeof(*v));
    if (n < 4)
    {
        return 1;
    }
    magic = xx_query_read_uint(p, 4, false);
    if (magic == 0xbebafeca || magic == 0xbfbafeca || magic == 0xcafebabe || magic == 0xcafebabf)
    {
        bool be = magic == 0xbebafeca || magic == 0xbfbafeca, w = magic == 0xbfbafeca || magic == 0xcafebabf;
        size_t stride = w ? 32 : 20;
        if (n < 8)
        {
            return -1;
        }
        count = (uint32_t)xx_query_read_uint(p + 4, 4, be);
        if (slice >= count || count > (n - 8) / stride)
        {
            return -1;
        }
        at = 8 + (uint64_t)slice * stride;
        off = xx_query_read_uint(p + (size_t)at + 8, w ? 8 : 4, be);
        sz = xx_query_read_uint(p + (size_t)at + (w ? 16 : 12), w ? 8 : 4, be);
        if (!xx_query_span(n, off, sz))
        {
            return -1;
        }
        p += (size_t)off;
        n = (size_t)sz;
        if (n < 4)
        {
            return -1;
        }
        magic = xx_query_read_uint(p, 4, false);
    }
    if (magic != 0xfeedface && magic != 0xfeedfacf && magic != 0xcefaedfe && magic != 0xcffaedfe)
    {
        return 1;
    }
    v->address_size = (magic == 0xfeedfacf || magic == 0xcffaedfe) ? 8 : 4;
    v->big_endian = magic == 0xcefaedfe || magic == 0xcffaedfe;
    at = v->address_size == 8 ? 32 : 28;
    if (n < at)
    {
        return -1;
    }
    v->data = p;
    v->size = n;
    v->machine = (uint32_t)xx_query_read_uint(p + 4, 4, v->big_endian);
    v->file_type = (uint32_t)xx_query_read_uint(p + 12, 4, v->big_endian);
    count = (uint32_t)xx_query_read_uint(p + 16, 4, v->big_endian);
    sz = xx_query_read_uint(p + 20, 4, v->big_endian);
    if (!xx_query_span(n, at, sz) || count > sz / 8)
    {
        return -1;
    }
    v->section_offset = at;
    v->section_count = count;
    v->names_index = at + sz;
    for (i = 0; i < count; i++)
    {
        uint32_t cmd;
        uint64_t len;
        if (at > v->names_index || v->names_index - at < 8 || !xx_query_span(n, at, 8))
        {
            return -1;
        }
        cmd = (uint32_t)xx_query_read_uint(p + (size_t)at, 4, v->big_endian);
        len = xx_query_read_uint(p + (size_t)at + 4, 4, v->big_endian);
        if (len < 8 || len > v->names_index - at)
        {
            return -1;
        }
        if (cmd == 1 || cmd == 0x19)
        {
            bool w = cmd == 0x19;
            uint64_t a;
            uint64_t z;
            uint64_t file;
            if (len < (w ? 72u : 56u))
            {
                return -1;
            }
            a = xx_query_read_uint(p + (size_t)at + 24, w ? 8 : 4, v->big_endian);
            z = xx_query_read_uint(p + (size_t)at + (w ? 32 : 28), w ? 8 : 4, v->big_endian);
            file = xx_query_read_uint(p + (size_t)at + (w ? 48 : 36), w ? 8 : 4, v->big_endian);
            if (z > UINT64_MAX - a)
            {
                return -1;
            }
            if (!memcmp(p + (size_t)at + 8, "__TEXT\0", 7))
            {
                text_base = a;
            }
            /* Ignore __PAGEZERO; dSYM __TEXT can have zero file size. */
            if (file && a < base)
            {
                base = a;
            }
            if ((file || !memcmp(p + (size_t)at + 8, "__TEXT\0", 7)) && a + z > end)
            {
                end = a + z;
            }
        }
        at += len;
    }
    if (at != v->names_index)
    {
        return -1;
    }
    v->base = text_base != UINT64_MAX ? text_base : base == UINT64_MAX ? 0 : base;
    v->image_size = end >= v->base ? end - v->base : 0;
    return 0;
}

static int section_bounds(const xx_query_image *v, uint32_t ordinal, uint64_t *lo, uint64_t *hi, uint8_t *type)
{
    uint64_t at = v->section_offset;
    uint64_t i;
    uint32_t current = 1;
    for (i = 0; i < v->section_count; i++)
    {
        const uint8_t *p = v->data + (size_t)at;
        uint32_t cmd = (uint32_t)xx_query_read_uint(p, 4, v->big_endian);
        uint64_t len = xx_query_read_uint(p + 4, 4, v->big_endian);
        if (cmd == 1 || cmd == 0x19)
        {
            bool w = cmd == 0x19;
            size_t h = w ? 72 : 56;
            size_t stride = w ? 80 : 68;
            uint32_t count = (uint32_t)xx_query_read_uint(p + (w ? 64 : 48), 4, v->big_endian);
            if (count > (len - h) / stride)
            {
                return -1;
            }
            if (ordinal >= current && ordinal - current < count)
            {
                const uint8_t *s = p + h + (ordinal - current) * stride;
                *lo = xx_query_read_uint(s + 32, w ? 8 : 4, v->big_endian);
                *hi = xx_query_read_uint(s + (w ? 40 : 36), w ? 8 : 4, v->big_endian);
                if (*hi > UINT64_MAX - *lo)
                {
                    return -1;
                }
                *hi += *lo;
                *type = (xx_query_read_uint(s + (w ? 64 : 56), 4, v->big_endian) & UINT64_C(0x80000400)) ? 2 : 1;
                return 0;
            }
            current += count;
        }
        at += len;
    }
    return -1;
}

int xx_query_macho_symbols(const xx_query_image *v, size_t budget, xx_query_symbol_fn fn, void *user)
{
    uint64_t at;
    uint64_t i;
    uint64_t j;
    size_t used = 0;
    bool w;
    if (!v || !fn)
    {
        return -1;
    }
    w = v->address_size == 8;
    at = v->section_offset;
    for (i = 0; i < v->section_count; i++)
    {
        const uint8_t *p = v->data + (size_t)at;
        uint64_t len = xx_query_read_uint(p + 4, 4, v->big_endian);
        if (xx_query_read_uint(p, 4, v->big_endian) == 2)
        {
            uint64_t so;
            uint64_t count;
            uint64_t strings;
            uint64_t ss;
            if (len < 24)
            {
                return -1;
            }
            so = xx_query_read_uint(p + 8, 4, v->big_endian);
            count = xx_query_read_uint(p + 12, 4, v->big_endian);
            strings = xx_query_read_uint(p + 16, 4, v->big_endian);
            ss = xx_query_read_uint(p + 20, 4, v->big_endian);
            if (!xx_query_span(v->size, so, count * (w ? 16u : 12u)) || !xx_query_span(v->size, strings, ss))
            {
                return -1;
            }
            for (j = 0; j < count; j++)
            {
                const uint8_t *s = v->data + (size_t)(so + j * (w ? 16 : 12));
                xx_query_symbol x;
                uint64_t n;
                int r;
                if (used++ >= budget)
                {
                    return -2;
                }
                if ((s[4] & 0xe0) || ((s[4] & 14) != 14 && (s[4] & 14) != 2))
                {
                    continue;
                }
                memset(&x, 0, sizeof(x));
                n = xx_query_read_uint(s, 4, v->big_endian);
                if (n >= ss || !memchr(v->data + (size_t)(strings + n), 0, (size_t)(ss - n)))
                {
                    return -1;
                }
                x.name = (const char *)v->data + (size_t)(strings + n);
                if (!*x.name)
                {
                    continue;
                }
                x.value = xx_query_read_uint(s + 8, w ? 8 : 4, v->big_endian);
                x.section = s[5];
                x.absolute = (s[4] & 14) == 2;
                x.binding = s[4] & 1;
                x.index = j;
                if (!x.absolute && section_bounds(v, x.section, &x.section_start, &x.section_end, &x.type))
                {
                    return -1;
                }
                r = fn(user, &x);
                if (r)
                {
                    return r;
                }
            }
        }
        at += len;
    }
    return 0;
}
