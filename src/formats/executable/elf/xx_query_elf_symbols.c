/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT */
#include "xxfclib/formats/executable/elf/xx_query_elf_symbols.h"
#include <string.h>

uint64_t xx_query_read_uint(const uint8_t *p, unsigned n, bool be)
{
    uint64_t v = 0;
    unsigned j;
    for (j = 0; j < n; j++)
    {
        v = (v << 8) | p[be ? j : n - j - 1];
    }
    return v;
}

bool xx_query_span(size_t n, uint64_t p, uint64_t z)
{
    return p <= n && z <= n - p;
}

static int elf_section_raw(const xx_query_image *v, uint64_t i, xx_query_section *s, uint32_t *name)
{
    const uint8_t *p;
    bool w = v->address_size == 8;
    if (i >= v->section_count || i > (UINT64_MAX - v->section_offset) / v->section_stride)
    {
        return -1;
    }
    i = v->section_offset + i * v->section_stride;
    if (!xx_query_span(v->size, i, w ? 64 : 40))
    {
        return -1;
    }
    p = v->data + (size_t)i;
    memset(s, 0, sizeof(*s));
    *name = (uint32_t)xx_query_read_uint(p, 4, v->big_endian);
    s->type = (uint32_t)xx_query_read_uint(p + 4, 4, v->big_endian);
    s->flags = xx_query_read_uint(p + 8, w ? 8 : 4, v->big_endian);
    s->address = xx_query_read_uint(p + (w ? 16 : 12), w ? 8 : 4, v->big_endian);
    s->offset = xx_query_read_uint(p + (w ? 24 : 16), w ? 8 : 4, v->big_endian);
    s->size = xx_query_read_uint(p + (w ? 32 : 20), w ? 8 : 4, v->big_endian);
    s->link = xx_query_read_uint(p + (w ? 40 : 24), 4, v->big_endian);
    s->entry_size = xx_query_read_uint(p + (w ? 56 : 36), w ? 8 : 4, v->big_endian);
    if (s->type != 8 && !xx_query_span(v->size, s->offset, s->size))
    {
        return -1;
    }
    if (s->size > UINT64_MAX - s->address)
    {
        return -1;
    }
    return 0;
}

int xx_query_elf_section(const xx_query_image *v, uint64_t i, xx_query_section *s)
{
    xx_query_section strings;
    uint32_t n;
    uint32_t x;
    if (!v || !s || elf_section_raw(v, i, s, &n))
    {
        return -1;
    }
    s->name = "";
    if (v->names_index)
    {
        if (elf_section_raw(v, v->names_index, &strings, &x) || strings.type != 3 ||
            !xx_query_span(v->size, strings.offset, strings.size))
        {
            return -1;
        }
        if (n >= strings.size || !memchr(v->data + (size_t)strings.offset + n, 0, (size_t)(strings.size - n)))
        {
            return -1;
        }
        s->name = (const char *)v->data + (size_t)strings.offset + n;
    }
    return 0;
}

int xx_query_elf_open(const void *data, size_t size, xx_query_image *v)
{
    const uint8_t *p = (const uint8_t *)data;
    bool w;
    uint64_t i;
    uint64_t end = 0;
    uint64_t base = UINT64_MAX;
    uint64_t phoff;
    uint64_t phnum;
    uint64_t phsize;
    if (!v || !p)
    {
        return -1;
    }
    memset(v, 0, sizeof(*v));
    if (size < 4 || memcmp(p, "\177ELF", 4))
    {
        return 1;
    }
    if (size < 16 || (p[4] != 1 && p[4] != 2) || (p[5] != 1 && p[5] != 2))
    {
        return -1;
    }
    w = p[4] == 2;
    if (size < (w ? 64u : 52u))
    {
        return -1;
    }
    v->data = p;
    v->size = size;
    v->address_size = w ? 8 : 4;
    v->big_endian = p[5] == 2;
    v->machine = (uint32_t)xx_query_read_uint(p + 18, 2, v->big_endian);
    v->file_type = (uint32_t)xx_query_read_uint(p + 16, 2, v->big_endian);
    v->section_offset = xx_query_read_uint(p + (w ? 40 : 32), w ? 8 : 4, v->big_endian);
    v->section_stride = (uint16_t)xx_query_read_uint(p + (w ? 58 : 46), 2, v->big_endian);
    v->section_count = xx_query_read_uint(p + (w ? 60 : 48), 2, v->big_endian);
    v->names_index = xx_query_read_uint(p + (w ? 62 : 50), 2, v->big_endian);
    if (v->section_offset)
    {
        xx_query_section z;
        uint32_t n;
        if (v->section_stride < (w ? 64 : 40))
        {
            return -1;
        }
        if (!v->section_count || v->names_index == 0xffff)
        {
            uint64_t count = v->section_count;
            v->section_count = 1;
            if (elf_section_raw(v, 0, &z, &n))
            {
                return -1;
            }
            v->section_count = count ? count : z.size;
            if (v->names_index == 0xffff)
            {
                v->names_index = z.link;
            }
        }
        if (v->section_count > (size - v->section_offset) / v->section_stride)
        {
            return -1;
        }
    }
    else if (v->section_count)
    {
        return -1;
    }
    phoff = xx_query_read_uint(p + (w ? 32 : 28), w ? 8 : 4, v->big_endian);
    phsize = xx_query_read_uint(p + (w ? 54 : 42), 2, v->big_endian);
    phnum = xx_query_read_uint(p + (w ? 56 : 44), 2, v->big_endian);
    if (phnum && (phsize < (w ? 56u : 32u) || !xx_query_span(size, phoff, phnum * phsize)))
    {
        return -1;
    }
    for (i = 0; i < phnum; i++)
    {
        const uint8_t *h = p + (size_t)(phoff + i * phsize);
        uint64_t a;
        uint64_t z;
        if (xx_query_read_uint(h, 4, v->big_endian) != 1)
        {
            continue;
        }
        a = xx_query_read_uint(h + (w ? 16 : 8), w ? 8 : 4, v->big_endian);
        z = xx_query_read_uint(h + (w ? 40 : 20), w ? 8 : 4, v->big_endian);
        if (z > UINT64_MAX - a)
        {
            return -1;
        }
        if (a < base)
        {
            base = a;
        }
        if (a + z > end)
        {
            end = a + z;
        }
    }
    for (i = 0; i < v->section_count; i++)
    {
        xx_query_section s;
        if (xx_query_elf_section(v, i, &s))
        {
            return -1;
        }
        if ((s.flags & 2) && s.address + s.size > end)
        {
            end = s.address + s.size;
        }
    }
    v->base = base == UINT64_MAX ? 0 : base;
    v->image_size = end >= v->base ? end - v->base : 0;
    return 0;
}

int xx_query_elf_symbols(const xx_query_image *v, size_t budget, xx_query_symbol_fn fn, void *user)
{
    uint64_t i;
    uint64_t j;
    size_t used = 0;
    bool w;
    bool has_tls = false;
    uint64_t tls_base = 0;
    uint64_t tls_size = 0;
    if (!v || !fn)
    {
        return -1;
    }
    w = v->address_size == 8;
    if (v->file_type != 1)
    {
        uint64_t phoff = xx_query_read_uint(v->data + (w ? 32 : 28), w ? 8 : 4, v->big_endian);
        uint64_t phsize = xx_query_read_uint(v->data + (w ? 54 : 42), 2, v->big_endian);
        uint64_t phnum = xx_query_read_uint(v->data + (w ? 56 : 44), 2, v->big_endian);
        for (i = 0; i < phnum; i++)
        {
            const uint8_t *header = v->data + (size_t)(phoff + i * phsize);
            if (xx_query_read_uint(header, 4, v->big_endian) == 7)
            {
                tls_base = xx_query_read_uint(header + (w ? 16 : 8), w ? 8 : 4, v->big_endian);
                tls_size = xx_query_read_uint(header + (w ? 40 : 20), w ? 8 : 4, v->big_endian);
                if (tls_size > UINT64_MAX - tls_base)
                {
                    return -1;
                }
                has_tls = true;
                break;
            }
        }
    }
    for (i = 0; i < v->section_count; i++)
    {
        xx_query_section s;
        xx_query_section t;
        if (xx_query_elf_section(v, i, &s))
        {
            return -1;
        }
        if (s.type != 2 && s.type != 11)
        {
            continue;
        }
        if (s.entry_size < (w ? 24u : 16u) || s.size % s.entry_size || xx_query_elf_section(v, s.link, &t) || t.type != 3)
        {
            return -1;
        }
        for (j = 0; j < s.size / s.entry_size; j++)
        {
            const uint8_t *p = v->data + (size_t)(s.offset + j * s.entry_size);
            xx_query_symbol x;
            uint64_t n;
            int r;
            if (used++ >= budget)
            {
                return -2;
            }
            memset(&x, 0, sizeof(x));
            n = xx_query_read_uint(p, 4, v->big_endian);
            if (n >= t.size || !memchr(v->data + (size_t)(t.offset + n), 0, (size_t)(t.size - n)))
            {
                return -1;
            }
            x.name = (const char *)v->data + (size_t)(t.offset + n);
            x.value = xx_query_read_uint(p + (w ? 8 : 4), w ? 8 : 4, v->big_endian);
            x.size = xx_query_read_uint(p + (w ? 16 : 8), w ? 8 : 4, v->big_endian);
            x.binding = p[w ? 4 : 12] >> 4;
            x.type = p[w ? 4 : 12] & 15;
            x.section = (uint32_t)xx_query_read_uint(p + (w ? 6 : 14), 2, v->big_endian);
            x.dynamic = s.type == 11;
            x.index = (i << 32) | j;
            x.absolute = x.section == 0xfff1;
            if (!x.section || x.section == 0xfff2 || !*x.name || x.type == 3 || x.type == 4)
            {
                continue;
            }
            if (x.section == 0xffff)
            {
                uint64_t k;
                bool found = false;
                for (k = 0; k < v->section_count; k++)
                {
                    xx_query_section e;
                    if (xx_query_elf_section(v, k, &e))
                    {
                        return -1;
                    }
                    if (e.type == 18 && e.link == i && j < e.size / 4)
                    {
                        x.section = (uint32_t)xx_query_read_uint(v->data + (size_t)(e.offset + j * 4), 4, v->big_endian);
                        found = true;
                        break;
                    }
                }
                if (!found)
                {
                    return -1;
                }
            }
            if (!x.absolute)
            {
                xx_query_section e;
                if (xx_query_elf_section(v, x.section, &e))
                {
                    return -1;
                }
                if (!(e.flags & 2))
                {
                    continue;
                }
                if (v->machine == 40 && (x.type == 2 || x.type == 10))
                {
                    x.value &= ~UINT64_C(1);
                }
                x.section_start = e.address;
                x.section_end = e.address + e.size;
                if (v->file_type == 1)
                {
                    if (x.value > UINT64_MAX - e.address)
                    {
                        return -1;
                    }
                    x.value += e.address;
                }
                else if (x.type == 6)
                {
                    /* In linked ELF, st_value is a TLS-block offset, not a VA.
                     * Expose the image template address and retain its block
                     * base so the query provider can preserve the TLS offset. */
                    if (!has_tls || x.value > tls_size || x.size > tls_size - x.value)
                    {
                        return -1;
                    }
                    x.value += tls_base;
                    x.section_start = tls_base;
                    x.section_end = tls_base + tls_size;
                }
            }
            r = fn(user, &x);
            if (r)
            {
                return r;
            }
        }
    }
    return 0;
}

/* A COFF object uses the same nonowning symbol view as ELF and Mach-O.
 * Section-relative addresses remain overlapping RVAs until an object is linked. */
int xx_query_coff_open(const void *data, size_t size, xx_query_image *image)
{
    const uint8_t *bytes = data;
    uint32_t machine;
    uint64_t i;
    if (!bytes || !image)
    {
        return -1;
    }
    memset(image, 0, sizeof(*image));
    if (size < 2)
    {
        return 1;
    }
    machine = (uint32_t)xx_query_read_uint(bytes, 2, false);
    if (machine != 0x14c && machine != 0x8664 && machine != 0x1c0 && machine != 0x1c4 && machine != 0xaa64)
    {
        return 1;
    }
    if (size < 20)
    {
        return -1;
    }
    image->data = bytes;
    image->size = size;
    image->machine = machine;
    image->address_size = machine == 0x8664 || machine == 0xaa64 ? 8 : 4;
    image->section_count = xx_query_read_uint(bytes + 2, 2, false);
    image->section_offset = 20 + xx_query_read_uint(bytes + 16, 2, false);
    image->section_stride = 40;
    if (!image->section_count || !xx_query_span(size, image->section_offset, image->section_count * 40))
    {
        return -1;
    }
    for (i = 0; i < image->section_count; i++)
    {
        const uint8_t *section = bytes + (size_t)(image->section_offset + i * 40);
        uint64_t address = xx_query_read_uint(section + 12, 4, false);
        uint64_t length = xx_query_read_uint(section + 16, 4, false);
        uint64_t offset = xx_query_read_uint(section + 20, 4, false);
        uint64_t flags = xx_query_read_uint(section + 36, 4, false);
        if (!(flags & 0x80) && length && !xx_query_span(size, offset, length))
        {
            return -1;
        }
        if ((flags & 0xe0) && address + length > image->image_size)
        {
            image->image_size = address + length;
        }
    }
    return 0;
}

int xx_query_coff_symbols(const xx_query_image *image, size_t budget, xx_query_symbol_fn callback, void *user)
{
    uint64_t table;
    uint64_t count;
    uint64_t strings;
    uint64_t string_size;
    uint64_t i;
    if (!image || !callback)
    {
        return -1;
    }
    table = xx_query_read_uint(image->data + 8, 4, false);
    count = xx_query_read_uint(image->data + 12, 4, false);
    if (!count)
    {
        return 0;
    }
    strings = table + count * 18;
    if (!xx_query_span(image->size, table, count * 18) || !xx_query_span(image->size, strings, 4))
    {
        return -1;
    }
    string_size = xx_query_read_uint(image->data + (size_t)strings, 4, false);
    if (string_size < 4 || !xx_query_span(image->size, strings, string_size))
    {
        return -1;
    }
    for (i = 0; i < count; i++)
    {
        const uint8_t *record = image->data + (size_t)(table + i * 18);
        int16_t section_index = (int16_t)xx_query_read_uint(record + 12, 2, false);
        uint8_t auxiliaries = record[17];
        xx_query_symbol symbol = {0};
        char name[9];
        int status;
        if (i >= budget)
        {
            return -2;
        }
        if (auxiliaries >= count - i)
        {
            return -1;
        }
        symbol.index = i;
        i += auxiliaries;
        if (section_index <= 0 || (uint16_t)section_index > image->section_count)
        {
            continue;
        }
        if (!xx_query_read_uint(record, 4, false))
        {
            uint64_t offset = xx_query_read_uint(record + 4, 4, false);
            if (offset >= string_size || !memchr(image->data + (size_t)(strings + offset), 0, (size_t)(string_size - offset)))
            {
                return -1;
            }
            symbol.name = (const char *)image->data + (size_t)(strings + offset);
        }
        else
        {
            memcpy(name, record, 8);
            name[8] = 0;
            symbol.name = name;
        }
        {
            const uint8_t *section = image->data + (size_t)(image->section_offset + ((uint16_t)section_index - 1) * 40);
            uint64_t flags = xx_query_read_uint(section + 36, 4, false);
            if (!(flags & 0xe0) || (flags & 0x02000000))
            {
                continue;
            }
            symbol.section_start = xx_query_read_uint(section + 12, 4, false);
            symbol.section_end = symbol.section_start + xx_query_read_uint(section + 16, 4, false);
            symbol.section = (uint16_t)section_index;
            symbol.value = symbol.section_start + xx_query_read_uint(record + 8, 4, false);
            symbol.type = xx_query_read_uint(record + 14, 2, false) & 0x20 ? 2 : 1;
            if (symbol.type == 2 && auxiliaries)
            {
                symbol.size = xx_query_read_uint(record + 18 + 4, 4, false);
            }
        }
        status = callback(user, &symbol);
        if (status)
        {
            return status;
        }
    }
    return 0;
}
