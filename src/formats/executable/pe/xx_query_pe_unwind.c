/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT */
#include "xxfclib/formats/executable/pe/xx_query_pe_unwind.h"
#include <string.h>
#include <limits.h>

static uint16_t qp16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t qp32(const uint8_t *p)
{
    return (uint32_t)qp16(p) | ((uint32_t)qp16(p + 2) << 16);
}

static uint64_t qp64(const uint8_t *p)
{
    return (uint64_t)qp32(p) | ((uint64_t)qp32(p + 4) << 32);
}

static bool qp_fits(size_t size, uint64_t at, uint64_t n)
{
    return at <= size && n <= size - at;
}

xx_qcfi_status xx_qpe_open(const void *data, size_t size, xx_qpe_image *out)
{
    const uint8_t *p = (const uint8_t *)data;
    const uint8_t *opt;
    uint32_t nt;
    uint32_t syms;
    uint32_t num_syms;
    uint16_t os;
    uint16_t magic;
    size_t dirs;
    if (!out)
    {
        return XX_QCFI_BAD;
    }
    memset(out, 0, sizeof(*out));
    if (!p || size < 2 || p[0] != 'M' || p[1] != 'Z')
    {
        return XX_QCFI_END;
    }
    if (size < 64)
    {
        return XX_QCFI_BAD;
    }
    nt = qp32(p + 60);
    if (!qp_fits(size, nt, 24) || memcmp(p + nt, "PE\0\0", 4))
    {
        return XX_QCFI_BAD;
    }
    os = qp16(p + nt + 20);
    if (!qp_fits(size, (uint64_t)nt + 24, os) || os < 64)
    {
        return XX_QCFI_BAD;
    }
    out->bytes = p;
    out->size = size;
    out->machine = qp16(p + nt + 4);
    out->count = qp16(p + nt + 6);
    out->sections = (size_t)nt + 24 + os;
    if (!qp_fits(size, out->sections, out->count * 40))
    {
        return XX_QCFI_BAD;
    }
    opt = p + nt + 24;
    magic = qp16(opt);
    if (magic != 0x10b && magic != 0x20b)
    {
        return XX_QCFI_UNSUPPORTED;
    }
    dirs = magic == 0x20b ? 112 : 96;
    if (os < dirs)
    {
        return XX_QCFI_BAD;
    }
    out->image_base = magic == 0x20b ? qp64(opt + 24) : qp32(opt + 28);
    out->image_size = qp32(opt + 56);
    out->headers_size = qp32(opt + 60);
    if (qp32(opt + dirs - 4) > 3 && os >= dirs + 32)
    {
        out->pdata_rva = qp32(opt + dirs + 24);
        out->pdata_size = qp32(opt + dirs + 28);
    }
    syms = qp32(p + nt + 12);
    num_syms = qp32(p + nt + 16);
    if (syms && qp_fits(size, (uint64_t)syms + (uint64_t)num_syms * 18, 4))
    {
        out->strings = (size_t)syms + (size_t)num_syms * 18;
        out->strings_size = qp32(p + out->strings);
        if (out->strings_size < 4 || !qp_fits(size, out->strings, out->strings_size))
        {
            return XX_QCFI_BAD;
        }
    }
    return XX_QCFI_OK;
}

xx_qcfi_status xx_qpe_section_at(const xx_qpe_image *im, size_t i, xx_qpe_section *out)
{
    const uint8_t *p;
    uint32_t raw;
    uint32_t n;
    size_t j;
    size_t off = 0;
    if (!im || !out || i >= im->count)
    {
        return XX_QCFI_END;
    }
    memset(out, 0, sizeof(*out));
    p = im->bytes + im->sections + i * 40;
    raw = qp32(p + 20);
    n = qp32(p + 16);
    if (!qp_fits(im->size, raw, n))
    {
        return XX_QCFI_BAD;
    }
    out->bytes = im->bytes + raw;
    out->size = n;
    out->virtual_size = qp32(p + 8);
    out->rva = qp32(p + 12);
    if (p[0] == '/')
    {
        for (j = 1; j < 8 && p[j]; ++j)
        {
            if (p[j] < '0' || p[j] > '9')
            {
                return XX_QCFI_BAD;
            }
            off = off * 10 + (size_t)(p[j] - '0');
        }
        if (off >= im->strings_size)
        {
            return XX_QCFI_BAD;
        }
        for (j = 0; j < sizeof(out->name) - 1 && off + j < im->strings_size && im->bytes[im->strings + off + j]; ++j)
        {
            out->name[j] = (char)im->bytes[im->strings + off + j];
        }
        if (off + j == im->strings_size)
        {
            return XX_QCFI_BAD;
        }
    }
    else
    {
        memcpy(out->name, p, 8);
    }
    return XX_QCFI_OK;
}

const uint8_t *xx_qpe_rva(const xx_qpe_image *im, uint64_t rva, size_t size)
{
    size_t i;
    if (!im)
    {
        return NULL;
    }
    if (rva < im->headers_size && size <= im->headers_size - rva && qp_fits(im->size, rva, size))
    {
        return im->bytes + (size_t)rva;
    }
    for (i = 0; i < im->count; ++i)
    {
        const uint8_t *p = im->bytes + im->sections + i * 40;
        uint32_t va = qp32(p + 12);
        uint32_t n = qp32(p + 16);
        uint32_t off = qp32(p + 20);
        uint64_t d;
        if (rva < va)
        {
            continue;
        }
        d = rva - va;
        if (d <= n && size <= n - d && qp_fits(im->size, (uint64_t)off + d, size))
        {
            return im->bytes + off + (size_t)d;
        }
    }
    return NULL;
}

xx_qcfi_status xx_qpe_function_at(const xx_qpe_image *im, size_t i, xx_qpe_function *out)
{
    size_t entry;
    const uint8_t *p;
    if (!im || !out)
    {
        return XX_QCFI_BAD;
    }
    if (im->machine != 0x8664 && im->machine != 0xaa64)
    {
        return XX_QCFI_UNSUPPORTED;
    }
    entry = im->machine == 0x8664 ? 12 : 8;
    if (i >= im->pdata_size / entry)
    {
        return XX_QCFI_END;
    }
    p = xx_qpe_rva(im, (uint64_t)im->pdata_rva + i * entry, entry);
    if (!p)
    {
        return XX_QCFI_BAD;
    }
    out->begin = qp32(p);
    out->unwind = qp32(p + entry - 4);
    if (!out->begin && !out->unwind)
    {
        return XX_QCFI_END;
    }
    if (entry == 12)
    {
        out->end = qp32(p + 4);
    }
    else
    {
        uint32_t n;
        if (out->unwind & 3)
        {
            if ((out->unwind & 3) == 3)
            {
                return XX_QCFI_BAD;
            }
            n = ((out->unwind >> 2) & 0x7ff) * 4;
        }
        else
        {
            p = xx_qpe_rva(im, out->unwind, 4);
            if (!p)
            {
                return XX_QCFI_BAD;
            }
            n = (qp32(p) & 0x3ffff) * 4;
        }
        if (n > UINT32_MAX - out->begin)
        {
            return XX_QCFI_BAD;
        }
        out->end = out->begin + n;
    }
    return out->end > out->begin ? XX_QCFI_OK : XX_QCFI_BAD;
}

xx_qcfi_status xx_qpe_find(const xx_qpe_image *im, uint64_t pc, xx_qpe_function *out)
{
    size_t lo = 0;
    size_t hi;
    size_t entry;
    xx_qcfi_status st;
    const uint8_t *table;
    if (!im || !out)
    {
        return XX_QCFI_BAD;
    }
    entry = im->machine == 0x8664 ? 12 : im->machine == 0xaa64 ? 8 : 0;
    if (!entry)
    {
        return XX_QCFI_UNSUPPORTED;
    }
    if (im->pdata_size % entry)
    {
        return XX_QCFI_BAD;
    }
    if (!im->pdata_size)
    {
        return XX_QCFI_END;
    }
    table = xx_qpe_rva(im, im->pdata_rva, im->pdata_size);
    if (!table)
    {
        return XX_QCFI_BAD;
    }
    hi = im->pdata_size / entry;
    while (lo < hi)
    {
        size_t mid = lo + (hi - lo) / 2;
        uint32_t begin = qp32(table + mid * entry);
        if (!begin && !qp32(table + mid * entry + entry - 4))
        {
            /* Padding breaks the ordering predicate. A bounded fallback
             * compares only raw start addresses and ignores empty slots.
             * Decode just the selected record, so corruption elsewhere does
             * not turn a valid lookup into BAD_FORMAT. */
            size_t i;
            size_t best = SIZE_MAX;
            uint32_t best_begin = 0;
            for (i = 0; i < im->pdata_size / entry; ++i)
            {
                uint32_t candidate = qp32(table + i * entry);
                if (!candidate && !qp32(table + i * entry + entry - 4))
                {
                    continue;
                }
                if (candidate <= pc && (best == SIZE_MAX || candidate >= best_begin))
                {
                    best = i;
                    best_begin = candidate;
                }
            }
            if (best == SIZE_MAX)
            {
                return XX_QCFI_END;
            }
            st = xx_qpe_function_at(im, best, out);
            if (st != XX_QCFI_OK)
            {
                return st;
            }
            return pc < out->end ? XX_QCFI_OK : XX_QCFI_END;
        }
        if (begin <= pc)
        {
            lo = mid + 1;
        }
        else
        {
            hi = mid;
        }
    }
    if (!lo)
    {
        return XX_QCFI_END;
    }
    st = xx_qpe_function_at(im, lo - 1, out);
    if (st != XX_QCFI_OK)
    {
        return st;
    }
    return pc < out->end ? XX_QCFI_OK : XX_QCFI_END;
}

static xx_qcfi_status qp_x64(const xx_qpe_image *im, const xx_qpe_function *fn, xx_qpe_unwind *out)
{
    xx_qpe_function f = *fn;
    uint32_t seen[64];
    size_t depth = 0;
    for (;;)
    {
        const uint8_t *p;
        const uint8_t *tail;
        size_t n;
        size_t i;
        size_t sz;
        unsigned version;
        unsigned flags;
        uint8_t last = 255;
        if (depth == 64)
        {
            return XX_QCFI_LIMIT;
        }
        for (i = 0; i < depth; ++i)
        {
            if (seen[i] == f.unwind)
            {
                return XX_QCFI_BAD;
            }
        }
        seen[depth++] = f.unwind;
        p = xx_qpe_rva(im, f.unwind, 4);
        if (!p)
        {
            return XX_QCFI_BAD;
        }
        version = p[0] & 7;
        flags = p[0] >> 3;
        n = p[2];
        sz = 4 + ((n + 1) & ~(size_t)1) * 2;
        if (version != 1 && version != 2)
        {
            return XX_QCFI_UNSUPPORTED;
        }
        if ((flags & ~7u) || ((flags & 4) && (flags & 3)))
        {
            return XX_QCFI_BAD;
        }
        p = xx_qpe_rva(im, f.unwind, sz + (flags & 4 ? 12 : flags & 3 ? 4 : 0));
        if (!p)
        {
            return XX_QCFI_BAD;
        }
        if (depth == 1)
        {
            out->version = (uint8_t)version;
            out->flags = (uint8_t)flags;
            out->prologue_size = p[1];
            out->frame_register = p[3] & 15;
            out->frame_offset = p[3] >> 4;
            out->raw = p;
            out->raw_size = sz;
        }
        for (i = 0; i < n;)
        {
            xx_qpe_code *c;
            const uint8_t *q = p + 4 + i * 2;
            unsigned slots = 1;
            unsigned op = q[1] & 15;
            unsigned info = q[1] >> 4;
            if (out->count == XX_QPE_MAX_CODES)
            {
                return XX_QCFI_LIMIT;
            }
            c = &out->codes[out->count++];
            c->op = (uint8_t)op;
            c->info = (uint8_t)info;
            c->code_offset = q[0];
            c->function_begin = f.begin;
            c->frame_reg = p[3] & 15;
            c->frame_offset = p[3] >> 4;
            if (op != 6 && op != 7)
            {
                if (q[0] > last)
                {
                    return XX_QCFI_BAD;
                }
                last = q[0];
            }
            switch (op)
            {
                case 0:
                    c->operand = 8;
                    break;
                case 1:
                    if (info > 1)
                    {
                        return XX_QCFI_BAD;
                    }
                    slots = info ? 3 : 2;
                    break;
                case 2:
                    c->operand = info * 8 + 8;
                    break;
                case 3:
                    if (!(p[3] & 15))
                    {
                        return XX_QCFI_BAD;
                    }
                    break;
                case 4:
                case 8:
                    slots = 2;
                    break;
                case 5:
                case 9:
                    slots = 3;
                    break;
                case 6:
                    if (version != 2)
                    {
                        return XX_QCFI_BAD;
                    }
                    break;
                case 7:
                    return XX_QCFI_UNSUPPORTED; /* reserved UWOP_SPARE_CODE */
                case 10:
                    if (info > 1)
                    {
                        return XX_QCFI_BAD;
                    }
                    c->operand = info ? 48 : 40;
                    break;
                default:
                    return XX_QCFI_UNSUPPORTED;
            }
            if (slots > n - i)
            {
                return XX_QCFI_BAD;
            }
            if (slots == 3)
            {
                c->operand = qp32(q + 2);
            }
            else if (slots == 2)
            {
                c->operand = (uint32_t)qp16(q + 2) * (op == 8 ? 16u : 8u);
            }
            i += slots;
        }
        tail = p + sz;
        if (flags & 4)
        {
            out->chained = true;
            f.begin = qp32(tail);
            f.end = qp32(tail + 4);
            f.unwind = qp32(tail + 8);
            if (f.end <= f.begin || !f.unwind)
            {
                return XX_QCFI_BAD;
            }
        }
        else
        {
            if (flags & 3)
            {
                out->handler = qp32(tail);
            }
            return XX_QCFI_OK;
        }
    }
}

xx_qcfi_status xx_qpe_arm_decode(const uint8_t *p, size_t n, xx_qpe_arm_code *o)
{
    unsigned b;
    unsigned v;
    if (!p || !o || !n)
    {
        return XX_QCFI_BAD;
    }
    memset(o, 0, sizeof(*o));
    b = p[0];
    o->op = (uint8_t)b;
    o->size = 1;
    o->width = 8;
    if (b < 0x20)
    {
        o->allocation = (b & 31) * 16;
    }
    else if (b < 0x40)
    {
        o->reg = 19;
        o->reg2 = 20;
        o->count = 2;
        o->preindexed = true;
        o->allocation = (b & 31) * 8;
    }
    else if (b < 0x80)
    {
        o->reg = 29;
        o->reg2 = 30;
        o->count = 2;
        o->offset = (b & 63) * 8;
    }
    else if (b < 0xc0)
    {
        o->reg = 29;
        o->reg2 = 30;
        o->count = 2;
        o->preindexed = true;
        o->allocation = ((b & 63) + 1) * 8;
    }
    else if (b < 0xe0)
    {
        o->size = 2;
        if (n < 2)
        {
            return XX_QCFI_BAD;
        }
        v = ((b & 3) << 8) | p[1];
        if (b < 0xc8)
        {
            o->allocation = (((b & 7) << 8) | p[1]) * 16;
        }
        else if (b < 0xcc)
        {
            o->reg = (uint8_t)(19 + (v >> 6));
            o->count = 2;
            o->offset = (v & 63) * 8;
        }
        else if (b < 0xd0)
        {
            o->reg = (uint8_t)(19 + (v >> 6));
            o->count = 2;
            o->preindexed = true;
            o->allocation = ((v & 63) + 1) * 8;
        }
        else if (b < 0xd4)
        {
            o->reg = (uint8_t)(19 + (v >> 6));
            o->count = 1;
            o->offset = (v & 63) * 8;
        }
        else if (b < 0xd6)
        {
            v = ((b & 1) << 8) | p[1];
            o->reg = (uint8_t)(19 + (v >> 5));
            o->count = 1;
            o->preindexed = true;
            o->allocation = ((v & 31) + 1) * 8;
        }
        else if (b < 0xd8)
        {
            v = ((b & 1) << 8) | p[1];
            o->reg = (uint8_t)(19 + 2 * (v >> 6));
            o->reg2 = 30;
            o->count = 2;
            o->offset = (v & 63) * 8;
        }
        else if (b < 0xda)
        {
            v = ((b & 1) << 8) | p[1];
            o->floating = true;
            o->reg = (uint8_t)(8 + (v >> 6));
            o->count = 2;
            o->offset = (v & 63) * 8;
        }
        else if (b < 0xdc)
        {
            v = ((b & 1) << 8) | p[1];
            o->floating = true;
            o->reg = (uint8_t)(8 + (v >> 6));
            o->count = 2;
            o->preindexed = true;
            o->allocation = ((v & 63) + 1) * 8;
        }
        else if (b < 0xde)
        {
            v = ((b & 1) << 8) | p[1];
            o->floating = true;
            o->reg = (uint8_t)(8 + (v >> 6));
            o->count = 1;
            o->offset = (v & 63) * 8;
        }
        else
        {
            v = ((b & 1) << 8) | p[1];
            o->floating = true;
            o->reg = (uint8_t)(8 + (v >> 5));
            o->count = 1;
            o->preindexed = true;
            o->allocation = ((v & 31) + 1) * 8;
        }
        if (o->count == 2 && !o->reg2)
        {
            o->reg2 = (uint8_t)(o->reg + 1);
        }
    }
    else
    {
        switch (b)
        {
            case 0xe0:
                o->size = 4;
                if (n < 4)
                {
                    return XX_QCFI_BAD;
                }
                o->allocation = ((uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]) * 16;
                break;
            case 0xe1:
                break; /* set_fp */
            case 0xe2:
                o->size = 2;
                if (n < 2)
                {
                    return XX_QCFI_BAD;
                }
                o->offset = (uint32_t)p[1] * 8;
                break;
            case 0xe3:
                break; /* nop */
            case 0xe4:
            case 0xe5:
                o->terminal = true;
                break; /* end, end_c */
            case 0xe6:
                break; /* save_next */
            case 0xe7: /* save_any_reg: P/X/R in first operand, size class in second */
                o->size = 3;
                if (n < 3)
                {
                    return XX_QCFI_BAD;
                }
                if (p[1] & 128)
                {
                    return XX_QCFI_UNSUPPORTED;
                }
                o->reg = p[1] & 31;
                o->count = (p[1] & 64) ? 2 : 1;
                o->reg2 = (uint8_t)(o->reg + 1);
                o->preindexed = (p[1] & 32) != 0;
                v = p[2] >> 6;
                if (v == 3)
                {
                    return XX_QCFI_UNSUPPORTED;
                }
                o->floating = v != 0;
                o->width = v == 2 ? 16 : 8;
                o->offset = (p[2] & 63) * (o->width == 16 ? 16u : 8u);
                if (o->preindexed)
                {
                    o->allocation = ((p[2] & 63) + 1) * 16u;
                    o->offset = 0;
                }
                break;
            case 0xe8:
            case 0xe9:
            case 0xea:
            case 0xeb:
            case 0xec:
                break; /* special frames */
            case 0xfc:
                break; /* pac_sign_lr */
            default:
                return XX_QCFI_UNSUPPORTED;
        }
    }
    if (o->reg > 31 || (o->count == 2 && o->reg2 > 31))
    {
        return XX_QCFI_BAD;
    }
    return XX_QCFI_OK;
}

xx_qcfi_status xx_qpe_decode(const xx_qpe_image *im, const xx_qpe_function *f, xx_qpe_unwind *out)
{
    const uint8_t *p;
    uint32_t h;
    uint32_t words;
    uint32_t scopes;
    size_t at = 4;
    size_t bytes;
    if (!im || !f || !out)
    {
        return XX_QCFI_BAD;
    }
    memset(out, 0, sizeof(*out));
    out->function = *f;
    if (im->machine == 0x8664)
    {
        return qp_x64(im, f, out);
    }
    if (im->machine != 0xaa64)
    {
        return XX_QCFI_UNSUPPORTED;
    }
    if (f->unwind & 3)
    {
        if ((f->unwind & 3) == 3)
        {
            return XX_QCFI_BAD;
        }
        out->packed = true;
        out->packed_word = f->unwind;
        return XX_QCFI_OK;
    }
    p = xx_qpe_rva(im, f->unwind, 4);
    if (!p)
    {
        return XX_QCFI_BAD;
    }
    h = qp32(p);
    out->version = (uint8_t)((h >> 18) & 3);
    if (out->version)
    {
        return XX_QCFI_UNSUPPORTED;
    }
    out->flags = (uint8_t)((h >> 20) & 1);
    out->arm_epilog_in_header = ((h >> 21) & 1) != 0;
    scopes = (h >> 22) & 31;
    words = h >> 27;
    if (!scopes && !words)
    {
        p = xx_qpe_rva(im, f->unwind, 8);
        if (!p)
        {
            return XX_QCFI_BAD;
        }
        h = qp32(p + 4);
        scopes = h & 65535;
        words = (h >> 16) & 255;
        if (h >> 24)
        {
            return XX_QCFI_BAD;
        }
        at = 8;
    }
    out->arm_epilog_index = out->arm_epilog_in_header ? scopes : 0;
    if (out->arm_epilog_in_header)
    {
        scopes = 0;
    }
    bytes = at + (size_t)scopes * 4 + (size_t)words * 4 + (out->flags ? 4 : 0);
    p = xx_qpe_rva(im, f->unwind, bytes);
    if (!p)
    {
        return XX_QCFI_BAD;
    }
    out->raw = p;
    out->raw_size = bytes;
    out->arm_scopes = p + at;
    out->arm_scope_count = scopes;
    out->arm_codes = p + at + (size_t)scopes * 4;
    out->arm_code_size = (size_t)words * 4;
    if (out->arm_epilog_in_header && out->arm_epilog_index >= out->arm_code_size)
    {
        return XX_QCFI_BAD;
    }
    if (out->flags)
    {
        out->handler = qp32(p + bytes - 4);
    }
    return XX_QCFI_OK;
}

xx_qcfi_status xx_qpe_arm_decode_at(const uint8_t *p, size_t n, size_t at, xx_qpe_arm_code *o)
{
    xx_qcfi_status s;
    size_t next = at;
    size_t count = 0;
    if (!p || !o || at >= n)
    {
        return XX_QCFI_BAD;
    }
    while (next < n && p[next] == 0xe6)
    {
        ++count;
        ++next;
    }
    if (!count)
    {
        return xx_qpe_arm_decode(p + at, n - at, o);
    }
    if (next == n || count > 15)
    {
        return XX_QCFI_BAD;
    }
    s = xx_qpe_arm_decode(p + next, n - next, o);
    if (s != XX_QCFI_OK)
    {
        return s;
    }
    if (o->count != 2 || o->reg2 != o->reg + 1 || o->reg2 + count * 2 > 31)
    {
        return XX_QCFI_BAD;
    }
    o->op = 0xe6;
    o->size = 1;
    o->reg = (uint8_t)(o->reg + count * 2);
    o->reg2 = (uint8_t)(o->reg2 + count * 2);
    o->offset += (uint32_t)count * o->width * 2;
    o->allocation = 0;
    o->preindexed = false;
    return XX_QCFI_OK;
}
