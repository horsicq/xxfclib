/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT */
#include "xxfclib/formats/executable/dwarf/xx_query_ranges.h"
#include <string.h>

static bool ru(xx_query_ranges *c, unsigned n, uint64_t *v)
{
    if (n > 8 || c->position > c->end || n > c->end - c->position)
    {
        return false;
    }
    *v = xx_query_read_uint(c->data + c->position, n, c->big_endian);
    c->position += n;
    return true;
}

static bool leb(xx_query_ranges *c, uint64_t *v)
{
    unsigned s = 0;
    uint64_t b;
    *v = 0;
    do
    {
        if (!ru(c, 1, &b) || s > 63 || (s == 63 && (b & 126)))
        {
            return false;
        }
        *v |= (b & 127) << s;
        s += 7;
    } while (b & 128);
    return true;
}

static int contribution(const uint8_t *p, size_t n, bool be, size_t off, size_t *table, size_t *end, uint32_t *count, unsigned *width,
                        uint8_t *asz)
{
    uint64_t len;
    size_t h;
    if (!xx_query_span(n, off, 4))
    {
        return -1;
    }
    len = xx_query_read_uint(p + off, 4, be);
    h = off + 4;
    *width = 4;
    if (len == UINT32_MAX)
    {
        if (!xx_query_span(n, h, 8))
        {
            return -1;
        }
        len = xx_query_read_uint(p + h, 8, be);
        h += 8;
        *width = 8;
    }
    else if (len >= UINT32_C(0xfffffff0))
    {
        return -1;
    }
    if (!xx_query_span(n, h, len) || len < 8)
    {
        return -1;
    }
    *end = h + (size_t)len;
    if (xx_query_read_uint(p + h, 2, be) != 5 || p[h + 3] || !(p[h + 2] == 1 || p[h + 2] == 2 || p[h + 2] == 4 || p[h + 2] == 8))
    {
        return -1;
    }
    *asz = p[h + 2];
    *count = (uint32_t)xx_query_read_uint(p + h + 4, 4, be);
    *table = h + 8;
    if (*count > (*end - *table) / *width)
    {
        return -1;
    }
    return 0;
}

int xx_query_rnglist_offset(const void *data, size_t n, bool be, uint64_t base, uint64_t index, uint64_t *out)
{
    const uint8_t *p = data;
    size_t at = 0;
    size_t t;
    size_t e;
    uint32_t count;
    unsigned width;
    uint8_t asz;
    if (!p || !out)
    {
        return -1;
    }
    while (at < n)
    {
        uint64_t offset;
        if (contribution(p, n, be, at, &t, &e, &count, &width, &asz))
        {
            return -1;
        }
        if (t == base)
        {
            if (index >= count)
            {
                return -1;
            }
            offset = xx_query_read_uint(p + t + (size_t)index * width, width, be);
            if (offset > e - t || offset < (uint64_t)count * width)
            {
                return -1;
            }
            *out = t + offset;
            return *out < e ? 0 : -1;
        }
        at = e;
    }
    return -1;
}

int xx_query_ranges_init(xx_query_ranges *c, const void *data, size_t n, bool be, bool legacy, uint8_t asz, uint64_t offset, uint64_t base,
                         xx_query_address_fn fn, void *user)
{
    size_t at = 0;
    size_t t = 0;
    size_t e = 0;
    uint32_t count = 0;
    unsigned width = 0;
    uint8_t actual = 0;
    if (!c || !data || offset >= n || !(asz == 1 || asz == 2 || asz == 4 || asz == 8))
    {
        return -1;
    }
    memset(c, 0, sizeof(*c));
    c->data = data;
    c->size = n;
    c->position = (size_t)offset;
    c->end = n;
    c->big_endian = be;
    c->legacy = legacy;
    c->address_size = asz;
    c->base = base;
    c->address = fn;
    c->user = user;
    if (!legacy)
    {
        while (at < n)
        {
            if (contribution(data, n, be, at, &t, &e, &count, &width, &actual))
            {
                return -1;
            }
            if (offset >= t + (uint64_t)count * width && offset < e)
            {
                c->end = e;
                if (asz != actual)
                {
                    return -1;
                }
                return 0;
            }
            at = e;
        }
        return -1;
    }
    return 0;
}

static bool indexed(xx_query_ranges *c, uint64_t *v)
{
    uint64_t i;
    return leb(c, &i) && c->address && c->address(c->user, i, v);
}

int xx_query_ranges_next(xx_query_ranges *c, uint64_t *start, uint64_t *end)
{
    uint64_t a = 0;
    uint64_t b = 0;
    uint64_t k;
    if (!c || !start || !end)
    {
        return -1;
    }
    if (c->finished)
    {
        return 1;
    }
    while (c->position < c->end)
    {
        if (c->legacy)
        {
            uint64_t max = c->address_size == 8 ? UINT64_MAX : (UINT64_C(1) << (c->address_size * 8)) - 1;
            if (!ru(c, c->address_size, &a) || !ru(c, c->address_size, &b))
            {
                return -1;
            }
            if (!a && !b)
            {
                c->finished = true;
                return 1;
            }
            if (a == max)
            {
                c->base = b;
                continue;
            }
            if (a > UINT64_MAX - c->base || b > UINT64_MAX - c->base)
            {
                return -1;
            }
            a += c->base;
            b += c->base;
        }
        else
        {
            if (!ru(c, 1, &k))
            {
                return -1;
            }
            switch (k)
            {
            case 0:
                c->finished = true;
                return 1;
            case 1:
                if (!indexed(c, &c->base))
                {
                    return -1;
                }
                continue;
            case 2:
                if (!indexed(c, &a) || !indexed(c, &b))
                {
                    return -1;
                }
                break;
            case 3:
                if (!indexed(c, &a) || !leb(c, &b) || b > UINT64_MAX - a)
                {
                    return -1;
                }
                b += a;
                break;
            case 4:
                if (!leb(c, &a) || !leb(c, &b) || a > UINT64_MAX - c->base || b > UINT64_MAX - c->base)
                {
                    return -1;
                }
                a += c->base;
                b += c->base;
                break;
            case 5:
                if (!ru(c, c->address_size, &c->base))
                {
                    return -1;
                }
                continue;
            case 6:
                if (!ru(c, c->address_size, &a) || !ru(c, c->address_size, &b))
                {
                    return -1;
                }
                break;
            case 7:
                if (!ru(c, c->address_size, &a) || !leb(c, &b) || b > UINT64_MAX - a)
                {
                    return -1;
                }
                b += a;
                break;
            default:
                return -1;
            }
        }
        if (a > b || (c->address_size < 8 && b > (UINT64_C(1) << (c->address_size * 8)) - 1))
        {
            return -1;
        }
        if (a == b)
        {
            continue;
        }
        *start = a;
        *end = b;
        return 0;
    }
    return -1;
}
