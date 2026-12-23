/* SPDX-License-Identifier: MIT. Original early GEA parser and reader. */
#include "xx_gentee_gea.h"
#include "xx_gentee_ppm.h"
#include <string.h>
#ifdef XX_GENTEE_PPM_STANDALONE
#include <stdlib.h>
#define xx_mem_alloc malloc
#define xx_mem_free free
#else
#include "xxfclib/memory/xx_memory.h"
#endif
#define GEA_MAX_MEMBERS 100000U
#define GEA_MAX_INPUT 0x20000000U
#define GEA_MAX_MEMBER 0x20000000U
void xx_gea_release(void *memory)
{
    if (memory)
        xx_mem_free(memory);
}
static uint32_t ge_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static unsigned ge_u16(const uint8_t *p)
{
    return p[0] | ((unsigned)p[1] << 8);
}
static int ge_span(size_t p, size_t n, size_t size)
{
    return p <= size && n <= size - p;
}
static uint32_t ge_crc(const uint8_t *p, size_t n)
{
    uint32_t c = 0xffffffffU;
    unsigned k;
    size_t i;
    for (i = 0; i < n; ++i)
    {
        c ^= p[i];
        for (k = 0; k < 8; ++k)
            c = (c >> 1) ^ ((c & 1U) ? 0xedb88320U : 0U);
    }
    return c;
}
static int ge_trailer(const uint8_t *d, size_t size, size_t end, size_t pe)
{
    size_t opt = pe + 24, dir, cert, bytes, p, n, q, i;
    unsigned magic;
    if (end == size)
        return 1;
    if (end > size || !ge_span(opt, 2, size))
        return 0;
    magic = ge_u16(d + opt);
    if (magic != 0x10b && magic != 0x20b)
        return 0;
    dir = opt + (magic == 0x10b ? 96U : 112U);
    if (!ge_span(dir, 40, size) || dir + 40 > opt + ge_u16(d + pe + 20) || ge_u32(d + dir - 4) < 5)
        return 0;
    cert = ge_u32(d + dir + 32);
    bytes = ge_u32(d + dir + 36);
    if (cert != ((end + 7U) & ~(size_t)7U) || bytes < 8 || !ge_span(cert, bytes, size) || cert + bytes != size)
        return 0;
    for (i = end; i < cert; ++i)
        if (d[i])
            return 0;
    p = cert;
    while (p < size)
    {
        if (!ge_span(p, 8, size))
            return 0;
        n = ge_u32(d + p);
        if (n < 8 || !ge_span(p, n, size) || (ge_u16(d + p + 4) != 0x100 && ge_u16(d + p + 4) != 0x200) || ge_u16(d + p + 6) != 2)
            return 0;
        q = (p + n + 7U) & ~(size_t)7U;
        if (q > size)
            return 0;
        for (i = p + n; i < q; ++i)
            if (d[i])
                return 0;
        p = q;
    }
    return 1;
}
typedef struct ge_stream_s
{
    xx_gentee_ppm *ppm;
    unsigned mem, order, flags, count, blocks, stored;
    size_t limit, header;
} ge_stream;
static int ge_header(ge_stream *s, const uint8_t *p, size_t n)
{
    memset(s, 0, sizeof(*s));
    if (n < 4 || !p[0] || p[1] < 1 || p[1] > 16 || !p[2] || (p[3] & ~7U))
        return 0;
    s->mem = p[0];
    s->order = p[1];
    s->limit = (size_t)p[2] * 102400U + 16U;
    s->flags = p[3];
    s->header = 4;
    if (s->flags & 4U)
    {
        if (n < 5)
            return 0;
        s->header = 5;
        s->count = p[4];
    }
    if (s->flags & 2U)
        s->count = 1;
    s->ppm = xx_gentee_ppm_create();
    return s->ppm != NULL;
}
static int ge_block(ge_stream *s, const uint8_t *d, size_t n, size_t *p, uint8_t *out, size_t *decoded)
{
    uint32_t word;
    size_t packed, used = 0;
    unsigned order;
    if (!ge_span(*p, 4, n) || (s->count && s->blocks >= s->count))
        return 0;
    word = ge_u32(d + *p);
    packed = word & 0x7fffffffU;
    if (!ge_span(*p + 4, packed, n))
        return 0;
    if (s->blocks == 0 && !xx_gentee_ppm_start(s->ppm, s->mem))
        return 0;
    order = s->blocks && (s->flags & 1U) && !s->stored ? 1U : s->order;
    s->stored = (word >> 31);
    ++s->blocks;
    if (s->stored)
    {
        if (packed > s->limit)
            return 0;
        memcpy(out, d + *p + 4, packed);
        *decoded = packed;
    }
    else if (!xx_gentee_ppm_decode(s->ppm, d + *p + 4, packed, order, out, s->limit, decoded, &used) || used != packed)
        return 0;
    *p += 4 + packed;
    if (s->count && s->count == s->blocks)
        xx_gentee_ppm_stop(s->ppm);
    return 1;
}
void xx_gea_close(xx_gea_archive *a)
{
    size_t i;
    if (!a)
        return;
    for (i = 0; i < a->count; ++i)
        if (a->members[i].name)
            xx_mem_free(a->members[i].name);
    if (a->members)
        xx_mem_free(a->members);
    if (a->groups)
        xx_mem_free(a->groups);
    if (a->cache)
        xx_mem_free(a->cache);
    xx_mem_free(a);
}
static int ge_toc(xx_gea_archive *a, const uint8_t *t, size_t n)
{
    size_t p = 0, q, e, r, fend, z, off = 0, capacity = n / 6U + 1U, gcapacity = n / 13U + 1U, i;
    unsigned tag, gs, fs, count;
    xx_gea_group *g;
    xx_gea_member *m;
    if (capacity > GEA_MAX_MEMBERS)
        capacity = GEA_MAX_MEMBERS;
    if (gcapacity > GEA_MAX_MEMBERS)
        gcapacity = GEA_MAX_MEMBERS;
    a->members = (xx_gea_member *)xx_mem_alloc(capacity * sizeof(*a->members));
    a->groups = (xx_gea_group *)xx_mem_alloc(gcapacity * sizeof(*a->groups));
    if (!a->members || !a->groups)
        return 0;
    memset(a->members, 0, capacity * sizeof(*a->members));
    memset(a->groups, 0, gcapacity * sizeof(*a->groups));
    while (p < n)
    {
        if (!ge_span(p, 13, n) || a->group_count >= gcapacity)
            return 0;
        gs = ge_u16(t + p);
        if (gs < 13 || !ge_span(p, gs, n))
            return 0;
        e = p + gs;
        g = &a->groups[a->group_count];
        g->offset = (uint32_t)off;
        g->packed = ge_u32(t + p + 2);
        g->set_id = ge_u32(t + p + 6);
        count = ge_u16(t + p + 10);
        if (!count)
            return 0;
        g->first = a->count;
        g->count = count;
        q = p + 12;
        for (;;)
        {
            if (q >= e)
                return 0;
            tag = t[q++];
            if (tag == 255)
                break;
            if (tag == 1 || tag == 3)
            {
                if (!ge_span(q, 4, e))
                    return 0;
                if (tag == 1)
                    g->protected_group = 1;
                q += 4;
            }
            else if (tag == 2)
            {
                if (!ge_span(q, 1, e) || t[q] != 1)
                    return 0;
                ++q;
            }
            else
                return 0;
        }
        for (i = 0; i < count; ++i)
        {
            if (a->count >= capacity || !ge_span(q, 6, e))
                return 0;
            fs = ge_u16(t + q);
            if (fs < 6 || !ge_span(q, fs, e))
                return 0;
            fend = q + fs;
            m = &a->members[a->count++];
            m->size = ge_u32(t + q + 2);
            m->group = a->group_count;
            r = q + 6;
            if (m->size > GEA_MAX_MEMBER)
                return 0;
            while (r < fend)
            {
                tag = t[r++];
                if (tag == 1)
                {
                    if (!ge_span(r, 12, fend))
                        return 0;
                    m->attributes = ge_u32(t + r);
                    m->filetime = ge_u32(t + r + 4) | ((uint64_t)ge_u32(t + r + 8) << 32);
                    r += 12;
                }
                else if (tag == 2)
                {
                    z = 8U;
                    if (!ge_span(r, z, fend))
                        return 0;
                    r += z;
                }
                else if (tag == 4)
                {
                    z = r;
                    while (z < fend && t[z])
                        ++z;
                    if (z == fend || m->name || z - r > 1024U)
                        return 0;
                    m->name = (char *)xx_mem_alloc(z - r + 1);
                    if (!m->name)
                        return 0;
                    memcpy(m->name, t + r, z - r);
                    m->name[z - r] = 0;
                    r = z + 1;
                }
                else
                    return 0;
            }
            if (!m->name)
            {
                m->name = (char *)xx_mem_alloc(9);
                if (!m->name)
                    return 0;
                memcpy(m->name, "_unnamed", 9);
            }
            q = fend;
        }
        if (q != e || !ge_span(off, g->packed, a->data_size))
            return 0;
        off += g->packed;
        ++a->group_count;
        p = e;
    }
    return off == a->data_size;
}
xx_gea_archive *xx_gea_open(const uint8_t *d, size_t size)
{
    xx_gea_archive *a = NULL;
    size_t pe, tab, n, opt, i, s, overlay = 0, desc = 0, roff, rsize, g, p, outsize = 0;
    size_t runtime, script, hdr;
    ge_stream st;
    uint8_t *toc = NULL;
    int ok = 0;
    memset(&st, 0, sizeof(st));
    if (!d || size < 64 || size > GEA_MAX_INPUT || d[0] != 'M' || d[1] != 'Z')
        return NULL;
    pe = ge_u32(d + 60);
    if (pe < 64 || pe > 65536 || !ge_span(pe, 24, size) || memcmp(d + pe, "PE\0\0", 4))
        return NULL;
    n = ge_u16(d + pe + 6);
    opt = ge_u16(d + pe + 20);
    tab = pe + 24 + opt;
    if (n == 0 || n > 96 || opt < 64 || opt > 4096 || !ge_span(tab, n * 40, size))
        return NULL;
    for (i = 0; i < n; ++i)
    {
        s = tab + 40 * i;
        rsize = ge_u32(d + s + 16);
        roff = ge_u32(d + s + 20);
        if (rsize && (!ge_span(roff, rsize, size)))
            return NULL;
        if (rsize && roff + rsize > overlay)
            overlay = roff + rsize;
    }
    for (i = 0; i < n; ++i)
    {
        s = tab + 40 * i;
        rsize = ge_u32(d + s + 16);
        roff = ge_u32(d + s + 20);
        if (rsize < 20 || !ge_span(roff, 20, size))
            continue;
        g = ge_u32(d + roff);
        p = ge_u32(d + roff + 4);
        runtime = ge_u32(d + roff + 8);
        script = ge_u32(d + roff + 12);
        if (p >= overlay && p < g && g <= size && runtime <= g - p && script == g - p - runtime)
        {
            desc = roff;
            break;
        }
    }
    if (!desc)
        return NULL;
    g = ge_u32(d + desc);
    p = ge_u32(d + desc + 4);
    /* The header is 31 bytes, or (a setup built with a volume size) 31 plus
     * a byte and the NUL-terminated volume name pattern ("disk%i.pak");
     * the 31-byte form has no volume size (FFFFFFFF). Only the members held
     * in this file are read: data_size must still end at the header's end. */
    if (!ge_span(g, 39, size) || memcmp(d + g, "GEA\0", 4) || ge_u16(d + g + 6) != 1 || ge_u16(d + g + 17) != 1 || ge_u32(d + g + 8) != 0 ||
        d[g + 16] != 1 || ge_crc(d + p, g - p) != ge_u32(d + desc + 16))
        return NULL;
    hdr = ge_u16(d + g + 4);
    if (hdr == 31) {
        if (ge_u32(d + g + 27) != 0xffffffffU) return NULL;
    } else {
        if (hdr < 31 + 3 || hdr > 31 + 1 + 260 || !ge_span(g, hdr + 8U, size) || d[g + hdr - 1] != 0) return NULL;
        for (i = g + 32; i < g + hdr - 1; ++i)
            if (d[i] < 0x20 || d[i] == 0x7F) return NULL;
    }
    a = (xx_gea_archive *)xx_mem_alloc(sizeof(*a));
    if (!a)
        return NULL;
    memset(a, 0, sizeof(*a));
    a->data = d;
    a->length = size;
    a->gea = g;
    a->payload = p;
    a->data_size = ge_u32(d + g + 23);
    a->moved = ge_u32(d + g + 19);
    i = ge_u32(d + g + 12);
    if (i < 39 || !ge_span(g, i, size) || a->moved > a->data_size)
        goto done;
    a->end = g + i;
    if (!ge_trailer(d, size, a->end, pe))
        goto done;
    if (a->end - g < hdr || !ge_header(&st, d + g + hdr, a->end - g - hdr))
        goto done;
    toc = (uint8_t *)xx_mem_alloc(st.limit);
    if (!toc)
        goto done;
    p = g + hdr + st.header;
    if (!ge_block(&st, d, a->end, &p, toc, &outsize))
        goto done;
    a->data_start = p;
    if (!ge_span(p, a->data_size, a->end) || a->data_size != a->end - p || !ge_toc(a, toc, outsize))
        goto done;
    ok = 1;
done:
    if (toc)
        xx_mem_free(toc);
    xx_gentee_ppm_free(st.ppm);
    if (!ok)
    {
        xx_gea_close(a);
        return NULL;
    }
    return a;
}
int xx_gea_extract(xx_gea_archive *a, size_t member, uint8_t **output, size_t *size)
{
    xx_gea_group *g;
    xx_gea_member *m;
    uint8_t *data = NULL, *block = NULL, *target = NULL;
    ge_stream st;
    size_t start, k, p = 0, n = 0, index, remaining, written, part, total = 0, offset = 0, requested = 0;
    int ok = 0;
    memset(&st, 0, sizeof(st));
    if (output)
        *output = NULL;
    if (size)
        *size = 0;
    if (!a || !output || !size || member >= a->count)
        return 0;
    g = &a->groups[a->members[member].group];
    if (g->protected_group || !g->packed)
        return 0;
    for (index = 0; index < g->count; ++index)
    {
        if (g->first + index == member)
            requested = total;
        if (a->members[g->first + index].size > GEA_MAX_MEMBER - total)
            return 0;
        total += a->members[g->first + index].size;
    }
    if (a->cached_group == a->members[member].group + 1U)
    {
        ok = 1;
        goto done;
    }
    data = (uint8_t *)xx_mem_alloc(g->packed);
    if (!data)
        goto done;
    start = (size_t)g->offset + a->moved;
    if (start >= a->data_size)
        start -= a->data_size;
    k = g->packed;
    if (k > a->data_size - start)
        k = a->data_size - start;
    memcpy(data, a->data + a->data_start + start, k);
    if (k < g->packed)
        memcpy(data + k, a->data + a->data_start, g->packed - k);
    target = (uint8_t *)xx_mem_alloc(total + 1U);
    if (!target)
        goto done;
    if (data[0] == 0)
    {
        if (g->count != 1 || g->packed < 5 || ge_u32(data + 1) != a->members[member].size || (size_t)a->members[member].size != g->packed - 5U)
            goto done;
        memcpy(target, data + 5, g->packed - 5U);
        ok = 1;
        goto done;
    }
    if (!ge_header(&st, data, g->packed))
        goto done;
    p = st.header;
    block = (uint8_t *)xx_mem_alloc(st.limit);
    if (!block)
        goto done;
    for (index = 0; index < g->count; ++index)
    {
        m = &a->members[g->first + index];
        remaining = m->size;
        written = 0;
        /* The first file can occupy a chain; later files are one block in
         * this GEA revision, including a coded empty file. */
        if (index > 0)
        {
            if (!ge_block(&st, data, g->packed, &p, block, &n) || n != remaining)
                goto done;
            memcpy(target + offset, block, n);
        }
        else
            while (remaining)
            {
                if (!ge_block(&st, data, g->packed, &p, block, &part) || part == 0 || part > remaining)
                    goto done;
                memcpy(target + offset + written, block, part);
                remaining -= part;
                written += part;
            }
        offset += m->size;
    }
    if (p != g->packed && !(g->packed - p == 4 && ge_u32(data + p) == 0))
        goto done;
    ok = 1;
done:
    if (ok)
    {
        if (target)
        {
            if (a->cache)
                xx_mem_free(a->cache);
            a->cache = target;
            a->cached_group = a->members[member].group + 1U;
            target = NULL;
        }
        *output = (uint8_t *)xx_mem_alloc((size_t)a->members[member].size + 1U);
        if (!*output)
            ok = 0;
        else
        {
            *size = a->members[member].size;
            memcpy(*output, a->cache + requested, *size);
        }
    }
    if (target)
        xx_mem_free(target);
    if (data)
        xx_mem_free(data);
    if (block)
        xx_mem_free(block);
    xx_gentee_ppm_free(st.ppm);
    return ok;
}
