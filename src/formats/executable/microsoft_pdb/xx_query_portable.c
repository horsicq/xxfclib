/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT */
#include "xxfclib/formats/executable/microsoft_pdb/xx_query_portable.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/algo/deflate/xx_deflate.h"
#include <string.h>
#include <limits.h>

/* Scalar alignment also works with MSVC's C headers, which omit max_align_t. */
typedef union qp_block {
    union qp_block *next;
    long double alignment;
    void *pointer_alignment;
} qp_block;
typedef struct qp_state
{
    qp_block *blocks;
    size_t bytes, max_bytes, records, max_records;
    xx_qp_status status;
    xx_qp_blob blobs, strings, guids, tables;
    const uint8_t *table[8];
    uint32_t rows[64], widths[8];
    unsigned b, s, g, method_width, import_width, custom_width;
} qp_state;
static uint16_t u16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | (uint16_t)p[1] << 8);
}
static uint32_t u32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}
static uint64_t u64(const uint8_t *p)
{
    return u32(p) | (uint64_t)u32(p + 4) << 32;
}
static bool fits(size_t n, size_t o, size_t z)
{
    return o <= n && z <= n - o;
}
static unsigned width(uint32_t n)
{
    return n < 65536 ? 2u : 4u;
}
static uint32_t index_at(const uint8_t **p, unsigned w)
{
    uint32_t n = w == 2 ? u16(*p) : u32(*p);
    *p += w;
    return n;
}
xx_qp_status xx_qp_uint(xx_qp_blob b, size_t *o, uint32_t *v)
{
    unsigned n;
    uint32_t x;
    size_t k;
    if (!o || !v || !b.data || *o >= b.size)
    {
        return XX_QP_BAD;
    }
    k = *o;
    x = b.data[k];
    if (x < 0x80)
    {
        n = 1;
    }
    else if (x < 0xc0)
    {
        n = 2;
        x &= 0x3f;
    }
    else if (x < 0xe0)
    {
        n = 4;
        x &= 0x1f;
    }
    else
    {
        return XX_QP_BAD;
    }
    if (!fits(b.size, k, n))
    {
        return XX_QP_BAD;
    }
    for (unsigned i = 1; i < n; ++i)
    {
        x = (x << 8) | b.data[k + i];
    }
    *v = x;
    *o = k + n;
    return XX_QP_OK;
}
xx_qp_status xx_qp_int(xx_qp_blob b, size_t *o, int32_t *v)
{
    size_t start;
    uint32_t x;
    unsigned bits;
    xx_qp_status r;
    if (!o || !v)
    {
        return XX_QP_BAD;
    }
    start = *o;
    r = xx_qp_uint(b, o, &x);
    if (r != XX_QP_OK)
    {
        return r;
    }
    bits = *o - start == 1 ? 6u : *o - start == 2 ? 13u : 28u;
    *v = (int32_t)(x >> 1);
    if (x & 1u)
    {
        *v -= (int32_t)(UINT32_C(1) << bits);
    }
    return XX_QP_OK;
}
static void *alloc_items(qp_state *s, size_t n, size_t z, bool records)
{
    qp_block *p;
    size_t bytes;
    if (!n)
    {
        return NULL;
    }
    if (s->status != XX_QP_OK)
    {
        return NULL;
    }
    if (records && n > s->max_records - s->records)
    {
        s->status = XX_QP_LIMIT;
        return NULL;
    }
    if (z && n > (SIZE_MAX - sizeof(*p)) / z)
    {
        s->status = XX_QP_LIMIT;
        return NULL;
    }
    bytes = n * z + sizeof(*p);
    if (bytes > s->max_bytes - s->bytes)
    {
        s->status = XX_QP_LIMIT;
        return NULL;
    }
    p = (qp_block *)xx_mem_calloc(1, bytes);
    if (!p)
    {
        s->status = XX_QP_MEMORY;
        return NULL;
    }
    p->next = s->blocks;
    s->blocks = p;
    s->bytes += bytes;
    if (records)
    {
        s->records += n;
    }
    return p + 1;
}
static bool blob_at(qp_state *s, uint32_t idx, xx_qp_blob *b)
{
    size_t o = idx;
    uint32_t n;
    if (!idx)
    {
        b->data = s->blobs.data ? s->blobs.data : (const uint8_t *)"";
        b->size = 0;
        return true;
    }
    if (xx_qp_uint(s->blobs, &o, &n) != XX_QP_OK || !fits(s->blobs.size, o, n))
    {
        return false;
    }
    b->data = s->blobs.data + o;
    b->size = n;
    return true;
}
static bool string_at(qp_state *s, uint32_t idx, const char **out)
{
    if (!idx && !s->strings.size)
    {
        *out = "";
        return true;
    }
    if (idx >= s->strings.size || !memchr(s->strings.data + idx, 0, s->strings.size - idx))
    {
        return false;
    }
    *out = (const char *)s->strings.data + idx;
    return true;
}
static bool guid_at(qp_state *s, uint32_t idx, uint8_t out[16])
{
    if (!idx)
    {
        memset(out, 0, 16);
        return true;
    }
    if (idx > s->guids.size / 16)
    {
        return false;
    }
    memcpy(out, s->guids.data + ((size_t)idx - 1) * 16, 16);
    return true;
}
static bool get_stream(const void *data, size_t size, const xx_ms_pdb_portable_details *d, const char *name, xx_qp_blob *b)
{
    const xx_ms_pdb_portable_stream *p = xx_ms_pdb_portable_get_stream(d, name);
    if (!p || !fits(size, p->offset, p->size))
    {
        return false;
    }
    b->data = (const uint8_t *)data + p->offset;
    b->size = p->size;
    return true;
}
static bool document_name(qp_state *s, uint32_t idx, const char **out)
{
    xx_qp_blob b, part;
    size_t o = 1, n = 0, k = 0;
    uint32_t v;
    char *name;
    bool first = true;
    if (!blob_at(s, idx, &b) || !b.size)
    {
        return false;
    }
    while (o < b.size)
    {
        if (xx_qp_uint(b, &o, &v) != XX_QP_OK || !blob_at(s, v, &part))
        {
            return false;
        }
        if (n >= s->max_bytes || part.size > s->max_bytes - n - 1)
        {
            s->status = XX_QP_LIMIT;
            return false;
        }
        n += part.size + 1;
    }
    if (n == SIZE_MAX)
    {
        s->status = XX_QP_LIMIT;
        return false;
    }
    name = (char *)alloc_items(s, n + 1, 1, false);
    if (!name)
    {
        return false;
    }
    o = 1;
    while (o < b.size)
    {
        if (xx_qp_uint(b, &o, &v) != XX_QP_OK || !blob_at(s, v, &part))
        {
            return false;
        }
        if (!first && b.data[0])
        {
            name[k++] = (char)b.data[0];
        }
        if (memchr(part.data, 0, part.size))
        {
            return false;
        }
        memcpy(name + k, part.data, part.size);
        k += part.size;
        first = false;
    }
    name[k] = 0;
    *out = name;
    return true;
}
static bool add_signed(uint32_t a, int32_t b, uint32_t *out)
{
    int64_t n = (int64_t)a + b;
    if (n < 0 || n > UINT32_MAX)
    {
        return false;
    }
    *out = (uint32_t)n;
    return true;
}
/* Two passes avoid overallocating hostile sequence-point blobs. Document
 * records do not reset the previous visible line/column or IL offset. */
static bool sequences(qp_state *s, xx_qp_blob b, uint32_t document, xx_qp_point *points, size_t *count, uint32_t *signature)
{
    size_t o = 0, n = 0;
    uint32_t v, offset = 0, dl, dc, line = 0, column = 0;
    int32_t delta, end_delta;
    bool first = true, visible = false;
    *count = 0;
    if (!b.size)
    {
        *signature = 0;
        return true;
    }
    if (xx_qp_uint(b, &o, signature) != XX_QP_OK || *signature > s->rows[0x11])
    {
        return false;
    }
    if (!document && (xx_qp_uint(b, &o, &document) != XX_QP_OK || !document || document > s->rows[48]))
    {
        return false;
    }
    if (document > s->rows[48])
    {
        return false;
    }
    while (o < b.size)
    {
        xx_qp_point p;
        memset(&p, 0, sizeof(p));
        if (xx_qp_uint(b, &o, &v) != XX_QP_OK)
        {
            return false;
        }
        if (!first && !v)
        {
            if (xx_qp_uint(b, &o, &document) != XX_QP_OK || !document || document > s->rows[48])
            {
                return false;
            }
            continue;
        }
        if (!first && v > UINT32_MAX - offset)
        {
            return false;
        }
        offset = first ? v : offset + v;
        first = false;
        p.offset = offset;
        p.document = document;
        if (xx_qp_uint(b, &o, &dl) != XX_QP_OK)
        {
            return false;
        }
        if (!dl)
        {
            if (xx_qp_uint(b, &o, &dc) != XX_QP_OK || dc > INT32_MAX)
            {
                return false;
            }
            delta = (int32_t)dc;
        }
        else if (xx_qp_int(b, &o, &delta) != XX_QP_OK)
        {
            return false;
        }
        end_delta = delta;
        if (!dl && !delta)
        {
            p.hidden = true;
            p.line = 0xfeefee;
            p.end_line = 0xfeefee;
        }
        else
        {
            if (!visible)
            {
                if (xx_qp_uint(b, &o, &line) != XX_QP_OK || xx_qp_uint(b, &o, &column) != XX_QP_OK)
                {
                    return false;
                }
                visible = true;
            }
            else
            {
                if (xx_qp_int(b, &o, &delta) != XX_QP_OK || !add_signed(line, delta, &line) || xx_qp_int(b, &o, &delta) != XX_QP_OK ||
                    !add_signed(column, delta, &column))
                {
                    return false;
                }
            }
            p.line = line;
            p.column = column;
            if (dl > UINT32_MAX - line)
            {
                return false;
            }
            p.end_line = line + dl;
            if (!add_signed(column, end_delta, &p.end_column))
            {
                return false;
            }
        }
        if (n >= s->max_records)
        {
            s->status = XX_QP_LIMIT;
            return false;
        }
        if (points)
        {
            points[n] = p;
        }
        ++n;
    }
    *count = n;
    return true;
}
static bool type_token(qp_state *s, xx_qp_blob b, size_t *o)
{
    uint32_t token, tag, row;
    if (xx_qp_uint(b, o, &token) != XX_QP_OK)
    {
        return false;
    }
    tag = token & 3u;
    row = token >> 2;
    return tag != 3 && row && row <= s->rows[tag == 0 ? 2 : tag == 1 ? 1 : 27];
}
/* Type signatures can describe null reference/pointer/generic constants.
 * Bound nesting and every count by the remaining blob before walking it. */
static bool signature_type(qp_state *s, xx_qp_blob b, size_t *o, unsigned depth)
{
    uint32_t count, value;
    uint8_t type;
    if (depth >= 64 || *o >= b.size)
    {
        return false;
    }
    type = b.data[(*o)++];
    while (type == 0x1f || type == 0x20)
    {
        if (!type_token(s, b, o) || *o >= b.size)
        {
            return false;
        }
        type = b.data[(*o)++];
    }
    switch (type)
    {
    case 0x01:
    case 0x02:
    case 0x03:
    case 0x04:
    case 0x05:
    case 0x06:
    case 0x07:
    case 0x08:
    case 0x09:
    case 0x0a:
    case 0x0b:
    case 0x0c:
    case 0x0d:
    case 0x0e:
    case 0x16:
    case 0x18:
    case 0x19:
    case 0x1c:
        return true;
    case 0x11:
    case 0x12:
        return type_token(s, b, o);
    case 0x0f:
    case 0x10:
    case 0x1d:
        return signature_type(s, b, o, depth + 1);
    case 0x13:
    case 0x1e:
        return xx_qp_uint(b, o, &value) == XX_QP_OK;
    case 0x14:
        if (!signature_type(s, b, o, depth + 1) || xx_qp_uint(b, o, &value) != XX_QP_OK || !value)
        {
            return false;
        }
        if (xx_qp_uint(b, o, &count) != XX_QP_OK || count > value || count > b.size - *o)
        {
            return false;
        }
        for (uint32_t i = 0; i < count; ++i)
        {
            uint32_t size;
            if (xx_qp_uint(b, o, &size) != XX_QP_OK)
            {
                return false;
            }
        }
        if (xx_qp_uint(b, o, &count) != XX_QP_OK || count > value || count > b.size - *o)
        {
            return false;
        }
        for (uint32_t i = 0; i < count; ++i)
        {
            int32_t lower;
            if (xx_qp_int(b, o, &lower) != XX_QP_OK)
            {
                return false;
            }
        }
        return true;
    case 0x15:
        if (*o >= b.size || (b.data[*o] != 0x11 && b.data[*o] != 0x12))
        {
            return false;
        }
        ++*o;
        if (!type_token(s, b, o) || xx_qp_uint(b, o, &count) != XX_QP_OK || count > b.size - *o)
        {
            return false;
        }
        for (uint32_t i = 0; i < count; ++i)
        {
            if (!signature_type(s, b, o, depth + 1))
            {
                return false;
            }
        }
        return true;
    case 0x1b:
        if (*o >= b.size)
        {
            return false;
        }
        value = b.data[(*o)++];
        if ((value & 0x0fu) > 5 || (value & 0x80u))
        {
            return false;
        }
        if ((value & 0x10u) && xx_qp_uint(b, o, &count) != XX_QP_OK)
        {
            return false;
        }
        if (xx_qp_uint(b, o, &count) != XX_QP_OK || count > b.size - *o || !signature_type(s, b, o, depth + 1))
        {
            return false;
        }
        for (uint32_t i = 0; i < count; ++i)
        {
            if (*o < b.size && b.data[*o] == 0x41)
            {
                ++*o;
            }
            if (!signature_type(s, b, o, depth + 1))
            {
                return false;
            }
        }
        return true;
    default:
        return false;
    }
}
static bool constant_value(qp_state *s, xx_qp_blob b, xx_qp_local *v)
{
    size_t o = 0, n = 0, type_start;
    uint8_t t;
    if (!b.size)
    {
        return false;
    }
    while (o < b.size && (b.data[o] == 0x1f || b.data[o] == 0x20))
    {
        ++o;
        if (!type_token(s, b, &o))
        {
            return false;
        }
    }
    if (o == b.size)
    {
        return false;
    }
    type_start = o;
    t = b.data[o++];
    v->value_type = t;
    switch (t)
    {
    case 0x02:
    case 0x04:
    case 0x05:
        n = 1;
        break;
    case 0x03:
    case 0x06:
    case 0x07:
        n = 2;
        break;
    case 0x08:
    case 0x09:
    case 0x0c:
        n = 4;
        break;
    case 0x0a:
    case 0x0b:
    case 0x0d:
        n = 8;
        break;
    case 0x0e:
        n = b.size - o;
        if ((n & 1) && !(n == 1 && b.data[o] == 0xff))
        {
            return false;
        }
        break;
    case 0x12:
    case 0x11:
        if (!type_token(s, b, &o))
        {
            return false;
        }
        n = b.size - o;
        break;
    case 0x1c:
        n = b.size - o;
        break;
    default:
        o = type_start;
        if (!signature_type(s, b, &o, 0))
        {
            return false;
        }
        n = b.size - o;
        break;
    }
    if (!fits(b.size, o, n))
    {
        return false;
    }
    v->value.data = b.data + o;
    v->value.size = n;
    /* Integral enums append a type token after the primitive value. */
    o += n;
    if (o < b.size && (t < 0x02 || t > 0x0b || !type_token(s, b, &o) || o != b.size))
    {
        return false;
    }
    return true;
}
static bool import_blob(qp_state *s, xx_qp_blob b, xx_qp_import *items, size_t *count)
{
    size_t o = 0, n = 0;
    uint32_t k, v;
    while (o < b.size)
    {
        xx_qp_import x;
        memset(&x, 0, sizeof(x));
        if (xx_qp_uint(b, &o, &k) != XX_QP_OK || k < 1 || k > 9)
        {
            return false;
        }
        x.kind = k;
        if (k >= 4)
        {
            if (xx_qp_uint(b, &o, &v) != XX_QP_OK || !blob_at(s, v, &x.alias))
            {
                return false;
            }
        }
        if (k == 2 || k == 6 || k == 8)
        {
            if (xx_qp_uint(b, &o, &x.assembly) != XX_QP_OK || !x.assembly || x.assembly > s->rows[0x23])
            {
                return false;
            }
        }
        if (k == 1 || k == 2 || k == 4 || k == 7 || k == 8)
        {
            if (xx_qp_uint(b, &o, &v) != XX_QP_OK || !blob_at(s, v, &x.target))
            {
                return false;
            }
        }
        if (k == 3 || k == 9)
        {
            if (xx_qp_uint(b, &o, &x.type) != XX_QP_OK)
            {
                return false;
            }
            v = x.type & 3u;
            if (v == 3 || !(x.type >> 2) || (x.type >> 2) > s->rows[v == 0 ? 2 : v == 1 ? 1 : 27])
            {
                return false;
            }
        }
        if (n >= s->max_records)
        {
            s->status = XX_QP_LIMIT;
            return false;
        }
        if (items)
        {
            items[n] = x;
        }
        ++n;
    }
    *count = n;
    return true;
}
static const uint8_t async_guid[16] = {0xc5, 0x2a, 0xfd, 0x54, 0x25, 0xe9, 0x1a, 0x40, 0x9c, 0x2a, 0xf9, 0x4f, 0x17, 0x10, 0x72, 0xf8};
static const uint8_t hoisted_guid[16] = {0x1e, 0xa6, 0xa9, 0x6d, 0xc7, 0xf8, 0x74, 0x48, 0xbe, 0x62, 0x68, 0xbc, 0x56, 0x30, 0xdf, 0x71};
static const uint8_t embedded_guid[16] = {0x1b, 0x57, 0x8a, 0x0e, 0x26, 0x69, 0x6e, 0x46, 0xb4, 0xad, 0x8a, 0xb0, 0x46, 0x11, 0xf5, 0xfe};
static const uint8_t sourcelink_guid[16] = {0x56, 0x05, 0x11, 0xcc, 0x91, 0xa0, 0x38, 0x4d, 0x9f, 0xec, 0x25, 0xab, 0x9a, 0x35, 0x1a, 0x6a};
static const uint8_t custom_parents[27] = {6,  4,  1,  2,  8,  9,  10, 0,  14, 23, 20, 17, 26, 27,
                                           32, 35, 38, 39, 40, 42, 44, 43, 48, 50, 51, 52, 53};
static bool custom_records(qp_state *s, xx_qp_file *f)
{
    xx_qp_custom *custom = (xx_qp_custom *)alloc_items(s, s->rows[55], sizeof(*custom), true);
    if (s->rows[55] && !custom)
    {
        return false;
    }
    f->custom = custom;
    f->custom_count = s->rows[55];
    for (uint32_t i = 0; i < s->rows[55]; ++i)
    {
        const uint8_t *p = s->table[7] + (size_t)i * s->widths[7];
        uint32_t parent = index_at(&p, s->custom_width), g = index_at(&p, s->g), b = index_at(&p, s->b);
        uint32_t tag = parent & 31u, rid = parent >> 5;
        xx_qp_blob v;
        if (tag >= 27 || !rid || rid > s->rows[custom_parents[tag]] || !g || !guid_at(s, g, custom[i].kind) || !blob_at(s, b, &v))
        {
            return false;
        }
        custom[i].parent_table = custom_parents[tag];
        custom[i].parent_row = rid;
        custom[i].value = v;
        if (tag == 0 && !memcmp(custom[i].kind, async_guid, 16))
        {
            xx_qp_method *m = (xx_qp_method *)f->methods + rid - 1;
            size_t o = 4, n = 0;
            uint32_t method;
            xx_qp_async_step *steps;
            if (v.size < 4 || m->has_async)
            {
                return false;
            }
            m->has_async = true;
            m->has_catch_handler = u32(v.data) != 0;
            m->catch_handler = u32(v.data) - 1;
            while (o < v.size)
            {
                if (!fits(v.size, o, 8))
                {
                    return false;
                }
                o += 8;
                if (xx_qp_uint(v, &o, &method) != XX_QP_OK || !method || method > f->method_def_count)
                {
                    return false;
                }
                ++n;
            }
            steps = (xx_qp_async_step *)alloc_items(s, n, sizeof(*steps), true);
            if (n && !steps)
            {
                return false;
            }
            o = 4;
            for (size_t j = 0; j < n; ++j)
            {
                steps[j].yield_offset = u32(v.data + o);
                steps[j].resume_offset = u32(v.data + o + 4);
                o += 8;
                if (xx_qp_uint(v, &o, &steps[j].resume_method) != XX_QP_OK)
                {
                    return false;
                }
                steps[j].resume_method |= 0x06000000;
            }
            m->async_steps = steps;
            m->async_count = n;
        }
        else if (tag == 0 && !memcmp(custom[i].kind, hoisted_guid, 16))
        {
            xx_qp_method *m = (xx_qp_method *)f->methods + rid - 1;
            size_t n = v.size / 8;
            xx_qp_hoisted_scope *scopes;
            if (v.size % 8 || m->has_hoisted)
            {
                return false;
            }
            m->has_hoisted = true;
            scopes = (xx_qp_hoisted_scope *)alloc_items(s, n, sizeof(*scopes), true);
            if (n && !scopes)
            {
                return false;
            }
            for (size_t j = 0; j < n; ++j)
            {
                uint32_t start = u32(v.data + j * 8), len = u32(v.data + j * 8 + 4);
                if (len > UINT32_MAX - start)
                {
                    return false;
                }
                scopes[j].start = start;
                scopes[j].end = start + len;
            }
            m->hoisted = scopes;
            m->hoisted_count = n;
        }
        else if (tag == 22 && !memcmp(custom[i].kind, embedded_guid, 16))
        {
            xx_qp_document *d = (xx_qp_document *)f->documents + rid - 1;
            uint32_t n;
            uint8_t *bytes;
            size_t written = 0;
            if (v.size < 4 || d->has_embedded_source)
            {
                return false;
            }
            d->has_embedded_source = true;
            n = u32(v.data);
            if (n > INT32_MAX)
            {
                return false;
            }
            if (!n)
            {
                d->embedded_source.data = v.data + 4;
                d->embedded_source.size = v.size - 4;
            }
            else
            {
                bytes = (uint8_t *)alloc_items(s, n, 1, false);
                if (!bytes)
                {
                    return false;
                }
                if (!xx_deflate_decompress_memory(v.data + 4, v.size - 4, bytes, n, &written, false) || written != n)
                {
                    return false;
                }
                d->embedded_source.data = bytes;
                d->embedded_source.size = n;
            }
        }
        else if (tag == 7 && !memcmp(custom[i].kind, sourcelink_guid, 16))
        {
            if (f->source_link.data)
            {
                return false;
            }
            f->source_link = v;
        }
    }
    return true;
}
void xx_qp_close(xx_qp_file *f)
{
    qp_state *s;
    if (!f)
    {
        return;
    }
    s = (qp_state *)f->private_data;
    if (s)
    {
        qp_block *p = s->blocks;
        while (p)
        {
            qp_block *next = p->next;
            xx_mem_free(p);
            p = next;
        }
        xx_mem_free(s);
    }
    xx_ms_pdb_portable_details_free(&f->info);
    memset(f, 0, sizeof(*f));
}
xx_qp_status xx_qp_open(const void *data, size_t size, size_t max_records, size_t max_bytes, xx_qp_file *f)
{
    xx_io_device *device;
    qp_state *s;
    xx_qp_status result = XX_QP_BAD;
    size_t o;
    uint64_t valid;
    uint32_t max_custom = 0;
    xx_qp_document *docs;
    xx_qp_method *methods;
    xx_qp_scope *scopes;
    xx_qp_local *vars, *constants;
    xx_qp_import_scope *imports;
    if (!f)
    {
        return XX_QP_BAD;
    }
    memset(f, 0, sizeof(*f));
    if (!data || size < 4 || u32((const uint8_t *)data) != XX_MS_PDB_PORTABLE_SIGNATURE)
    {
        return XX_QP_OTHER;
    }
    if (!max_records || !max_bytes || size > max_bytes)
    {
        return XX_QP_LIMIT;
    }
    device = xx_io_mem_open_ro(data, size);
    if (!device)
    {
        return XX_QP_MEMORY;
    }
    if (!xx_ms_pdb_portable_read_info(device, &f->info))
    {
        xx_io_close(device);
        xx_qp_close(f);
        return XX_QP_BAD;
    }
    xx_io_close(device);
    s = (qp_state *)xx_mem_calloc(1, sizeof(*s));
    if (!s)
    {
        xx_qp_close(f);
        return XX_QP_MEMORY;
    }
    f->private_data = s;
    s->max_records = max_records;
    s->max_bytes = max_bytes;
    if (!f->info.pdb_stream_valid || !f->info.tables_valid || f->info.stream_count != f->info.number_of_streams)
    {
        goto fail;
    }
    if (f->info.stream_count > 128 || f->info.stream_count > max_records)
    {
        s->status = XX_QP_LIMIT;
        goto fail;
    }
    if (f->info.referenced_type_system_tables & UINT64_C(0xffff000000000000))
    {
        goto fail;
    }
    for (size_t i = 0; i < f->info.stream_count; ++i)
    {
        const xx_ms_pdb_portable_stream *a = f->info.streams + i;
        if (!fits(size, a->offset, a->size))
        {
            goto fail;
        }
        for (size_t j = 0; j < i; ++j)
        {
            if (!strcmp(a->name, f->info.streams[j].name))
            {
                goto fail;
            }
        }
    }
    get_stream(data, size, &f->info, "#Blob", &s->blobs);
    get_stream(data, size, &f->info, "#Strings", &s->strings);
    get_stream(data, size, &f->info, "#GUID", &s->guids);
    if ((s->blobs.size && s->blobs.data[0]) || (s->strings.size && s->strings.data[0]) || s->guids.size % 16)
    {
        goto fail;
    }
    if (!get_stream(data, size, &f->info, "#~", &s->tables) && !get_stream(data, size, &f->info, "#-", &s->tables))
    {
        goto fail;
    }
    {
        xx_qp_blob pdb;
        size_t needed = 32 + (size_t)xx_ms_pdb_portable_count_bits(f->info.referenced_type_system_tables) * 4;
        if (!get_stream(data, size, &f->info, "#Pdb", &pdb) || pdb.size < needed)
        {
            goto fail;
        }
    }
    valid = f->info.valid_tables;
    if (valid & ~UINT64_C(0x00ff000000000000))
    {
        goto fail;
    }
    memcpy(s->rows, f->info.table_rows, sizeof(s->rows));
    if (s->rows[49] && s->rows[49] != s->rows[6])
    {
        goto fail;
    }
    for (unsigned i = 0; i < 64; ++i)
    {
        if (s->rows[i] > 0xffffffu)
        {
            goto fail;
        }
    }
    for (unsigned i = 0; i < 27; ++i)
    {
        if (s->rows[custom_parents[i]] > max_custom)
        {
            max_custom = s->rows[custom_parents[i]];
        }
    }
    s->b = (f->info.heap_sizes & 4) ? 4u : 2u;
    s->s = (f->info.heap_sizes & 1) ? 4u : 2u;
    s->g = (f->info.heap_sizes & 2) ? 4u : 2u;
    s->method_width = width(s->rows[6]);
    s->import_width = width(s->rows[53]);
    s->custom_width = max_custom < 2048 ? 2u : 4u;
    s->widths[0] = s->b * 2 + s->g * 2;
    s->widths[1] = width(s->rows[48]) + s->b;
    s->widths[2] = s->method_width + s->import_width + width(s->rows[51]) + width(s->rows[52]) + 8;
    s->widths[3] = 4 + s->s;
    s->widths[4] = s->s + s->b;
    s->widths[5] = s->import_width + s->b;
    s->widths[6] = s->method_width * 2;
    s->widths[7] = s->custom_width + s->g + s->b;
    o = 24 + (size_t)xx_ms_pdb_portable_count_bits(valid) * 4;
    if (f->info.heap_sizes & 0x40)
    {
        o += 4;
    }
    for (unsigned i = 0; i < 8; ++i)
    {
        size_t n = (size_t)s->rows[48 + i] * s->widths[i];
        if (!fits(s->tables.size, o, n))
        {
            goto fail;
        }
        s->table[i] = s->tables.data + o;
        o += n;
    }
    f->document_count = s->rows[48];
    f->method_count = s->rows[49];
    f->scope_count = s->rows[50];
    f->method_def_count = s->rows[6];
    f->variable_count = s->rows[51];
    f->constant_count = s->rows[52];
    f->import_count = s->rows[53];
#define QP_ARRAY(member, var, type, count)                                                                                                 \
    do                                                                                                                                     \
    {                                                                                                                                      \
        var = (type *)alloc_items(s, count, sizeof(type), true);                                                                           \
        f->member = var;                                                                                                                   \
        if ((count) && !var)                                                                                                               \
            goto fail;                                                                                                                     \
    } while (0)
    QP_ARRAY(documents, docs, xx_qp_document, f->document_count);
    QP_ARRAY(methods, methods, xx_qp_method, f->method_def_count);
    QP_ARRAY(scopes, scopes, xx_qp_scope, f->scope_count);
    QP_ARRAY(variables, vars, xx_qp_local, f->variable_count);
    QP_ARRAY(constants, constants, xx_qp_local, f->constant_count);
    QP_ARRAY(imports, imports, xx_qp_import_scope, f->import_count);
#undef QP_ARRAY
    for (size_t i = 0; i < f->document_count; ++i)
    {
        const uint8_t *p = s->table[0] + i * s->widths[0];
        uint32_t name = index_at(&p, s->b), hashkind = index_at(&p, s->g), hash = index_at(&p, s->b), lang = index_at(&p, s->g);
        if (!document_name(s, name, &docs[i].name) || !guid_at(s, hashkind, docs[i].hash_algorithm) ||
            !guid_at(s, lang, docs[i].language) || !blob_at(s, hash, &docs[i].hash))
        {
            goto fail;
        }
    }
    for (size_t i = 0; i < f->method_count; ++i)
    {
        const uint8_t *p = s->table[1] + i * s->widths[1];
        uint32_t doc = index_at(&p, width(s->rows[48])), bi = index_at(&p, s->b);
        xx_qp_blob b;
        size_t count;
        xx_qp_point *points;
        methods[i].first_scope = UINT32_MAX;
        if (doc > s->rows[48] || !blob_at(s, bi, &b) || !sequences(s, b, doc, NULL, &count, &methods[i].local_signature))
        {
            goto fail;
        }
        points = (xx_qp_point *)alloc_items(s, count, sizeof(*points), true);
        if (count && !points)
        {
            goto fail;
        }
        if (!sequences(s, b, doc, points, &count, &methods[i].local_signature))
        {
            goto fail;
        }
        methods[i].points = points;
        methods[i].point_count = count;
    }
    for (size_t i = 0; i < f->variable_count; ++i)
    {
        const uint8_t *p = s->table[3] + i * s->widths[3];
        vars[i].attributes = u16(p);
        vars[i].slot = u16(p + 2);
        p += 4;
        if (!string_at(s, index_at(&p, s->s), &vars[i].name))
        {
            goto fail;
        }
    }
    for (size_t i = 0; i < f->constant_count; ++i)
    {
        const uint8_t *p = s->table[4] + i * s->widths[4];
        uint32_t name = index_at(&p, s->s), sig = index_at(&p, s->b);
        constants[i].constant = true;
        if (!string_at(s, name, &constants[i].name) || !blob_at(s, sig, &constants[i].signature))
        {
            goto fail;
        }
        if (!constant_value(s, constants[i].signature, &constants[i]))
        {
            constants[i].value_status = XX_QP_BAD;
            constants[i].value.data = NULL;
            constants[i].value.size = 0;
        }
    }
    for (size_t i = 0; i < f->scope_count; ++i)
    {
        const uint8_t *p = s->table[2] + i * s->widths[2];
        xx_qp_scope *x = scopes + i;
        xx_qp_method *m;
        uint32_t len;
        x->method = index_at(&p, s->method_width);
        x->import_scope = index_at(&p, s->import_width);
        x->variable_start = index_at(&p, width(s->rows[51]));
        x->constant_start = index_at(&p, width(s->rows[52]));
        x->start = u32(p);
        len = u32(p + 4);
        x->parent = UINT32_MAX;
        if (!x->method || x->method > f->method_def_count || x->import_scope > f->import_count || len > UINT32_MAX - x->start ||
            !x->variable_start || x->variable_start > f->variable_count + 1 || !x->constant_start ||
            x->constant_start > f->constant_count + 1)
        {
            goto fail;
        }
        x->end = x->start + len;
        --x->variable_start;
        --x->constant_start;
        if (i)
        {
            xx_qp_scope *prev = scopes + i - 1;
            uint32_t parent = (uint32_t)i - 1;
            if (x->method < prev->method || x->variable_start < prev->variable_start || x->constant_start < prev->constant_start)
            {
                goto fail;
            }
            prev->variable_count = x->variable_start - prev->variable_start;
            prev->constant_count = x->constant_start - prev->constant_start;
            if (x->method == prev->method)
            {
                if (x->start < prev->start || (x->start == prev->start && x->end > prev->end))
                {
                    goto fail;
                }
                while (parent != UINT32_MAX && x->start >= scopes[parent].end)
                {
                    parent = scopes[parent].parent;
                }
                if (parent != UINT32_MAX)
                {
                    if (x->end > scopes[parent].end)
                    {
                        goto fail;
                    }
                    x->parent = parent;
                }
            }
        }
        m = methods + x->method - 1;
        if (!m->scope_count)
        {
            m->first_scope = (uint32_t)i;
        }
        ++m->scope_count;
    }
    if (f->scope_count)
    {
        xx_qp_scope *last = scopes + f->scope_count - 1;
        last->variable_count = (uint32_t)f->variable_count - last->variable_start;
        last->constant_count = (uint32_t)f->constant_count - last->constant_start;
    }
    else if (f->variable_count || f->constant_count)
    {
        goto fail;
    }
    for (size_t i = 0; i < f->import_count; ++i)
    {
        const uint8_t *p = s->table[5] + i * s->widths[5];
        xx_qp_blob b;
        size_t count;
        xx_qp_import *items;
        imports[i].parent = index_at(&p, s->import_width);
        if (imports[i].parent > f->import_count || imports[i].parent == i + 1 || !blob_at(s, index_at(&p, s->b), &b) ||
            !import_blob(s, b, NULL, &count))
        {
            goto fail;
        }
        items = (xx_qp_import *)alloc_items(s, count, sizeof(*items), true);
        if (count && !items)
        {
            goto fail;
        }
        if (!import_blob(s, b, items, &count))
        {
            goto fail;
        }
        imports[i].imports = items;
        imports[i].count = count;
    }
    if (f->import_count)
    {
        uint8_t *colors = (uint8_t *)alloc_items(s, f->import_count, 1, false);
        if (!colors)
        {
            goto fail;
        }
        for (uint32_t i = 0; i < f->import_count; ++i)
        {
            uint32_t node = i + 1;
            while (node && !colors[node - 1])
            {
                colors[node - 1] = 1;
                node = imports[node - 1].parent;
            }
            if (node && colors[node - 1] == 1)
            {
                goto fail;
            }
            node = i + 1;
            while (node && colors[node - 1] == 1)
            {
                colors[node - 1] = 2;
                node = imports[node - 1].parent;
            }
        }
    }
    for (uint32_t i = 0; i < s->rows[54]; ++i)
    {
        const uint8_t *p = s->table[6] + (size_t)i * s->widths[6];
        uint32_t move = index_at(&p, s->method_width), kick = index_at(&p, s->method_width);
        if (!move || move > f->method_def_count || !kick || kick > f->method_def_count || methods[move - 1].kickoff)
        {
            goto fail;
        }
        methods[move - 1].kickoff = kick | 0x06000000;
        methods[move - 1].move_next = move | 0x06000000;
        if (!methods[kick - 1].kickoff)
        {
            methods[kick - 1].move_next = move | 0x06000000;
        }
    }
    if (!custom_records(s, f))
    {
        goto fail;
    }
    return XX_QP_OK;
fail:
    if (s->status != XX_QP_OK)
    {
        result = s->status;
    }
    xx_qp_close(f);
    return result;
}
static bool pe_offset(const xx_qp_pe *pe, uint32_t rva, size_t length, size_t *offset)
{
    if (rva < pe->headers_size && fits(pe->size, rva, length) && length <= pe->headers_size - rva)
    {
        *offset = rva;
        return true;
    }
    for (uint32_t i = 0; i < pe->section_count; ++i)
    {
        const uint8_t *p = pe->bytes + pe->sections + (size_t)i * 40;
        uint32_t va = u32(p + 12), raw_size = u32(p + 16), raw = u32(p + 20);
        if (rva >= va && rva - va <= raw_size && length <= raw_size - (rva - va))
        {
            if ((size_t)raw > SIZE_MAX - (rva - va))
            {
                return false;
            }
            size_t o = (size_t)raw + (rva - va);
            if (fits(pe->size, o, length))
            {
                *offset = o;
                return true;
            }
        }
    }
    return false;
}
xx_qp_status xx_qp_pe_open(const void *data, size_t size, xx_qp_pe *pe)
{
    const uint8_t *p = (const uint8_t *)data;
    size_t nt, opt, dirs, debug;
    uint32_t nrva, debug_size;
    uint16_t optsize, magic;
    if (!pe)
    {
        return XX_QP_BAD;
    }
    memset(pe, 0, sizeof(*pe));
    if (!data || size < 2 || p[0] != 'M' || p[1] != 'Z')
    {
        return XX_QP_OTHER;
    }
    if (size < 64)
    {
        return XX_QP_BAD;
    }
    nt = u32(p + 60);
    if (!fits(size, nt, 24) || memcmp(p + nt, "PE\0\0", 4))
    {
        return XX_QP_BAD;
    }
    opt = nt + 24;
    optsize = u16(p + nt + 20);
    if (!fits(size, opt, optsize) || optsize < 96)
    {
        return XX_QP_BAD;
    }
    magic = u16(p + opt);
    if (magic != 0x10b && magic != 0x20b)
    {
        return XX_QP_OTHER;
    }
    pe->address_size = magic == 0x20b ? 8 : 4;
    dirs = magic == 0x20b ? 112 : 96;
    if (optsize < dirs)
    {
        return XX_QP_BAD;
    }
    nrva = u32(p + opt + dirs - 4);
    if (nrva > (optsize - dirs) / 8)
    {
        return XX_QP_BAD;
    }
    if (opt > UINT32_MAX - optsize)
    {
        return XX_QP_BAD;
    }
    pe->bytes = p;
    pe->size = size;
    pe->machine = u16(p + nt + 4);
    pe->sections = (uint32_t)(opt + optsize);
    pe->section_count = u16(p + nt + 6);
    pe->headers_size = u32(p + opt + 60);
    pe->image_size = u32(p + opt + 56);
    pe->image_base = magic == 0x20b ? u64(p + opt + 24) : u32(p + opt + 28);
    if (!fits(size, pe->sections, (size_t)pe->section_count * 40))
    {
        return XX_QP_BAD;
    }
    if (nrva <= 14 || !u32(p + opt + dirs + 14 * 8))
    {
        return XX_QP_OTHER;
    }
    pe->cli_rva = u32(p + opt + dirs + 14 * 8);
    if (!pe_offset(pe, pe->cli_rva, 72, &debug))
    {
        return XX_QP_BAD;
    }
    if (nrva <= 6 || !u32(p + opt + dirs + 6 * 8))
    {
        return XX_QP_OK;
    }
    debug_size = u32(p + opt + dirs + 6 * 8 + 4);
    if (debug_size % 28 || !pe_offset(pe, u32(p + opt + dirs + 6 * 8), debug_size, &debug))
    {
        return XX_QP_BAD;
    }
    for (uint32_t i = 0; i < debug_size / 28; ++i)
    {
        const uint8_t *d = p + debug + (size_t)i * 28;
        uint32_t type = u32(d + 12), n = u32(d + 16), file = u32(d + 24);
        if (type != 2 && type != 17)
        {
            continue;
        }
        if (!fits(size, file, n))
        {
            return XX_QP_BAD;
        }
        if (type == 2)
        {
            if (n < 25 || memcmp(p + file, "RSDS", 4) || pe->has_codeview || !memchr(p + file + 24, 0, n - 24))
            {
                return XX_QP_BAD;
            }
            pe->has_codeview = true;
            pe->stamp = u32(d + 4);
            memcpy(pe->guid, p + file + 4, 16);
            pe->age = u32(p + file + 20);
            pe->pdb_path = (const char *)p + file + 24;
        }
        else
        {
            if (n < 8 || memcmp(p + file, "MPDB", 4) || pe->has_embedded)
            {
                return XX_QP_BAD;
            }
            pe->has_embedded = true;
            pe->embedded.data = p + file;
            pe->embedded.size = n;
        }
    }
    return XX_QP_OK;
}
xx_qp_status xx_qp_pe_inflate(const xx_qp_pe *pe, size_t max_bytes, uint8_t **out, size_t *size)
{
    uint32_t n;
    uint8_t *bytes;
    size_t written = 0;
    if (!pe || !out || !size)
    {
        return XX_QP_BAD;
    }
    *out = NULL;
    *size = 0;
    if (!pe->has_embedded)
    {
        return XX_QP_OTHER;
    }
    n = u32(pe->embedded.data + 4);
    if (!n)
    {
        return XX_QP_BAD;
    }
    if (n > max_bytes)
    {
        return XX_QP_LIMIT;
    }
    bytes = (uint8_t *)xx_mem_alloc(n);
    if (!bytes)
    {
        return XX_QP_MEMORY;
    }
    if (!xx_deflate_decompress_memory(pe->embedded.data + 8, pe->embedded.size - 8, bytes, n, &written, false) || written != n)
    {
        xx_mem_free(bytes);
        return XX_QP_BAD;
    }
    *out = bytes;
    *size = n;
    return XX_QP_OK;
}
xx_qp_status xx_qp_pe_match(const xx_qp_pe *pe, const xx_qp_file *f)
{
    if (!pe || !f)
    {
        return XX_QP_BAD;
    }
    if (!pe->has_codeview)
    {
        return pe->has_embedded ? XX_QP_OK : XX_QP_OTHER;
    }
    return pe->age == 1 && !memcmp(pe->guid, f->info.pdb_id_raw, 16) && pe->stamp == f->info.pdb_stamp ? XX_QP_OK : XX_QP_BAD;
}
/* Minimal ECMA metadata schema through MethodDef, sufficient to locate its
 * RVA column. Pointer tables in unoptimized metadata are accounted for. */
xx_qp_status xx_qp_pe_method_sizes(const xx_qp_pe *pe, size_t max_records, uint32_t **out, size_t *count)
{
    size_t cli, root, stream = 0, stream_size = 0, o, meta_size;
    uint32_t rows[64] = {0}, *sizes = NULL, nstreams;
    const uint8_t *p, *t;
    unsigned sw, bw, gw;
    uint64_t valid;
    size_t row_size[7];
    if (!pe || !out || !count)
    {
        return XX_QP_BAD;
    }
    *out = NULL;
    *count = 0;
    if (!pe_offset(pe, pe->cli_rva, 72, &cli))
    {
        return XX_QP_BAD;
    }
    meta_size = u32(pe->bytes + cli + 12);
    if (!pe_offset(pe, u32(pe->bytes + cli + 8), meta_size, &root) || meta_size < 20)
    {
        return XX_QP_BAD;
    }
    p = pe->bytes + root;
    if (memcmp(p, "BSJB", 4))
    {
        return XX_QP_BAD;
    }
    if (u32(p + 12) > meta_size - 16)
    {
        return XX_QP_BAD;
    }
    o = 16 + (size_t)u32(p + 12);
    if (!fits(meta_size, o, 4))
    {
        return XX_QP_BAD;
    }
    nstreams = u16(p + o + 2);
    o += 4;
    for (uint32_t i = 0; i < nstreams; ++i)
    {
        size_t k;
        const char *name;
        if (!fits(meta_size, o, 9))
        {
            return XX_QP_BAD;
        }
        name = (const char *)p + o + 8;
        for (k = 0; k < 32 && k < meta_size - o - 8 && name[k]; ++k)
        {
        }
        if (k == 32 || k >= meta_size - o - 8)
        {
            return XX_QP_BAD;
        }
        if (!strcmp(name, "#~") || !strcmp(name, "#-"))
        {
            stream = u32(p + o);
            stream_size = u32(p + o + 4);
        }
        size_t header = 8 + ((k + 4) & ~(size_t)3);
        if (!fits(meta_size, o, header))
        {
            return XX_QP_BAD;
        }
        o += header;
    }
    if (!stream || !fits(meta_size, stream, stream_size) || stream_size < 24)
    {
        return XX_QP_BAD;
    }
    t = p + stream;
    valid = u64(t + 8);
    o = 24;
    for (unsigned i = 0; i < 64; ++i)
    {
        if (valid & (UINT64_C(1) << i))
        {
            if (!fits(stream_size, o, 4))
            {
                return XX_QP_BAD;
            }
            rows[i] = u32(t + o);
            o += 4;
            if (rows[i] > 0xffffffu)
            {
                return XX_QP_BAD;
            }
        }
    }
    if (t[6] & 0x40)
    {
        if (!fits(stream_size, o, 4))
        {
            return XX_QP_BAD;
        }
        o += 4;
    }
    if (rows[6] > max_records)
    {
        return XX_QP_LIMIT;
    }
    sw = (t[6] & 1) ? 4u : 2u;
    gw = (t[6] & 2) ? 4u : 2u;
    bw = (t[6] & 4) ? 4u : 2u;
    row_size[0] = 2 + sw + 3 * gw;
    {
        uint32_t max = rows[0];
        if (rows[26] > max)
        {
            max = rows[26];
        }
        if (rows[35] > max)
        {
            max = rows[35];
        }
        if (rows[1] > max)
        {
            max = rows[1];
        }
        row_size[1] = (max < 16384 ? 2u : 4u) + 2 * sw;
    }
    {
        uint32_t max = rows[1];
        if (rows[2] > max)
        {
            max = rows[2];
        }
        if (rows[27] > max)
        {
            max = rows[27];
        }
        row_size[2] = 4 + 2 * sw + (max < 16384 ? 2u : 4u) + width(rows[(valid & 8) ? 3 : 4]) + width(rows[(valid & 32) ? 5 : 6]);
    }
    row_size[3] = width(rows[4]);
    row_size[4] = 2 + sw + bw;
    row_size[5] = width(rows[6]);
    row_size[6] = 8 + sw + bw + width(rows[(valid & 128) ? 7 : 8]);
    for (unsigned i = 0; i < 6; ++i)
    {
        size_t z = (size_t)rows[i] * row_size[i];
        if (!fits(stream_size, o, z))
        {
            return XX_QP_BAD;
        }
        o += z;
    }
    if (!fits(stream_size, o, (size_t)rows[6] * row_size[6]))
    {
        return XX_QP_BAD;
    }
    if (rows[6])
    {
        sizes = (uint32_t *)xx_mem_calloc(rows[6], sizeof(*sizes));
        if (!sizes)
        {
            return XX_QP_MEMORY;
        }
    }
    for (uint32_t i = 0; i < rows[6]; ++i)
    {
        uint32_t rva = u32(t + o + (size_t)i * row_size[6]);
        size_t body;
        uint8_t kind;
        if (!rva)
        {
            continue;
        }
        /* Native/runtime/internalcall implementations have no IL body. */
        if ((u16(t + o + (size_t)i * row_size[6] + 4) & 3u) != 0)
        {
            continue;
        }
        if (!pe_offset(pe, rva, 1, &body))
        {
            goto bad;
        }
        kind = pe->bytes[body] & 3u;
        if (kind == 2)
        {
            sizes[i] = pe->bytes[body] >> 2;
        }
        else if (kind == 3)
        {
            size_t header;
            if (!pe_offset(pe, rva, 12, &body))
            {
                goto bad;
            }
            header = (size_t)(u16(pe->bytes + body) >> 12) * 4;
            if (header < 12 || !pe_offset(pe, rva, header, &body))
            {
                goto bad;
            }
            sizes[i] = u32(pe->bytes + body + 4);
            if (sizes[i] > SIZE_MAX - header || !pe_offset(pe, rva, header + sizes[i], &body))
            {
                goto bad;
            }
        }
        else
        {
            goto bad;
        }
        if (kind == 2 && !pe_offset(pe, rva, (size_t)sizes[i] + 1, &body))
        {
            goto bad;
        }
    }
    *out = sizes;
    *count = rows[6];
    return XX_QP_OK;
bad:
    xx_mem_free(sizes);
    return XX_QP_BAD;
}
