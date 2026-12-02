/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT */
#include "xxfclib/formats/executable/elf/xx_query_debuglink.h"
#include <string.h>

int xx_query_elf_debuglink(const xx_query_image *v, xx_query_debuglink *out)
{
    uint64_t i;
    if (!v || !out)
    {
        return -1;
    }
    memset(out, 0, sizeof(*out));
    for (i = 0; i < v->section_count; i++)
    {
        xx_query_section s;
        const uint8_t *p;
        const uint8_t *end;
        size_t n;
        if (xx_query_elf_section(v, i, &s))
        {
            return -1;
        }
        if (strcmp(s.name, ".gnu_debuglink"))
        {
            continue;
        }
        if (s.type != 1 || !xx_query_span(v->size, s.offset, s.size))
        {
            return -1;
        }
        p = v->data + (size_t)s.offset;
        end = memchr(p, 0, (size_t)s.size);
        if (!end || end == p)
        {
            return -1;
        }
        n = ((size_t)(end - p) + 4) & ~(size_t)3;
        if (n > s.size || s.size - n < 4)
        {
            return -1;
        }
        out->name = (const char *)p;
        out->crc = (uint32_t)xx_query_read_uint(p + n, 4, v->big_endian);
        return 0;
    }
    return 1;
}

uint32_t xx_query_debuglink_crc(const void *data, size_t n)
{
    const uint8_t *p = data;
    uint32_t c = UINT32_MAX;
    size_t i;
    unsigned j;
    for (i = 0; i < n; i++)
    {
        c ^= p[i];
        for (j = 0; j < 8; j++)
        {
            c = (c >> 1) ^ ((0u - (c & 1u)) & UINT32_C(0xedb88320));
        }
    }
    return ~c;
}
