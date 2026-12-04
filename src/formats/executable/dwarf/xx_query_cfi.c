/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT */
#include "xxfclib/formats/executable/dwarf/xx_query_cfi.h"
#include "xxfclib/memory/xx_memory.h"
#include <string.h>
#include <stdlib.h>
#include <limits.h>
#include "xxfclib/formats/executable/elf/xx_elf.h"
#include "xxfclib/formats/executable/dwarf/xx_dwarf.h"

typedef struct qc_cursor
{
    const xx_qcfi_section *s;
    size_t at;
    size_t end;
    bool bad;
} qc_cursor;

static uint64_t qc_uint(qc_cursor *c, unsigned n)
{
    uint64_t v = 0;
    unsigned i;
    if (n > 8 || c->at > c->end || n > c->end - c->at)
    {
        c->bad = true;
        return 0;
    }
    for (i = 0; i < n; ++i)
    {
        v |= (uint64_t)c->s->bytes[c->at + i] << (8u * (c->s->big_endian ? n - i - 1 : i));
    }
    c->at += n;
    return v;
}

static uint64_t qc_uleb(qc_cursor *c)
{
    uint64_t v = 0;
    unsigned i;
    for (i = 0; i < 10; ++i)
    {
        uint8_t b = (uint8_t)qc_uint(c, 1);
        if (c->bad || (i == 9 && (b & 0xfe)))
        {
            c->bad = true;
            return 0;
        }
        v |= (uint64_t)(b & 127) << (i * 7);
        if (!(b & 128))
        {
            return v;
        }
    }
    c->bad = true;
    return 0;
}

static int64_t qc_sleb(qc_cursor *c)
{
    uint64_t v = 0;
    unsigned i;
    for (i = 0; i < 10; ++i)
    {
        uint8_t b = (uint8_t)qc_uint(c, 1);
        unsigned shift = i * 7;
        if (c->bad || (i == 9 && b != 0 && b != 127))
        {
            c->bad = true;
            return 0;
        }
        v |= (uint64_t)(b & 127) << shift;
        if (!(b & 128))
        {
            if (shift < 57 && (b & 64))
            {
                v |= UINT64_MAX << (shift + 7);
            }
            return (int64_t)v;
        }
    }
    c->bad = true;
    return 0;
}

static bool qc_add(uint64_t a, int64_t b, uint64_t *v)
{
    if (b >= 0)
    {
        if ((uint64_t)b > UINT64_MAX - a)
        {
            return false;
        }
        *v = a + (uint64_t)b;
    }
    else
    {
        uint64_t n = 0 - (uint64_t)b;
        if (n > a)
        {
            return false;
        }
        *v = a - n;
    }
    return true;
}

static bool qc_mul(int64_t a, int64_t b, int64_t *v)
{
    if (a > 0 ? (b > 0 ? a > INT64_MAX / b : b < INT64_MIN / a)
              : (a < 0 && (b > 0 ? a < INT64_MIN / b : b < 0 && a < INT64_MAX / b)))
    {
        return false;
    }
    *v = a * b;
    return true;
}

static xx_qcfi_status qc_pointer(qc_cursor *c, uint8_t enc, uint8_t width, uint64_t function, bool nullable,
                                 uint64_t *out)
{
    uint64_t base = 0;
    uint64_t v;
    unsigned n = 0;
    bool sign = false;
    if (enc == 255)
    {
        return XX_QCFI_END;
    }
    if ((enc & 0x70) == 0x50)
    {
        uint64_t p;
        if (!width || c->s->address > UINT64_MAX - c->at)
        {
            return XX_QCFI_BAD;
        }
        p = c->s->address + c->at;
        n = (unsigned)((0 - p) & (width - 1));
        if (n > c->end - c->at)
        {
            return XX_QCFI_BAD;
        }
        c->at += n;
    }
    switch (enc & 0x70)
    {
        case 0:
        case 0x50:
            break;
        case 0x10:
            if (c->s->address > UINT64_MAX - c->at)
            {
                return XX_QCFI_BAD;
            }
            base = c->s->address + c->at;
            break;
        case 0x20:
            base = c->s->text_base;
            break;
        case 0x30:
            base = c->s->data_base;
            break;
        case 0x40:
            base = function;
            break;
        default:
            return XX_QCFI_UNSUPPORTED;
    }
    switch (enc & 15)
    {
        case 0:
            n = width;
            v = qc_uint(c, n);
            break;
        case 1:
            v = qc_uleb(c);
            break;
        case 2:
            n = 2;
            v = qc_uint(c, n);
            break;
        case 3:
            n = 4;
            v = qc_uint(c, n);
            break;
        case 4:
            n = 8;
            v = qc_uint(c, n);
            break;
        case 9:
            v = (uint64_t)qc_sleb(c);
            sign = true;
            break;
        case 10:
            n = 2;
            v = qc_uint(c, n);
            sign = true;
            break;
        case 11:
            n = 4;
            v = qc_uint(c, n);
            sign = true;
            break;
        case 12:
            n = 8;
            v = qc_uint(c, n);
            sign = true;
            break;
        default:
            return XX_QCFI_UNSUPPORTED;
    }
    if (c->bad)
    {
        return XX_QCFI_BAD;
    }
    if (nullable && !v)
    {
        *out = 0;
        return XX_QCFI_OK;
    }
    if (sign && n && n < 8 && (v & (UINT64_C(1) << (n * 8 - 1))))
    {
        v |= UINT64_MAX << (n * 8);
    }
    if (sign && base)
    {
        if (!qc_add(base, (int64_t)v, out))
        {
            return XX_QCFI_BAD;
        }
    }
    else
    {
        if (v > UINT64_MAX - base)
        {
            return XX_QCFI_BAD;
        }
        *out = base + v;
    }
    return XX_QCFI_OK;
}

static xx_qcfi_status qc_record(qc_cursor *c, size_t *start, size_t *end, unsigned *id_size, uint64_t *id)
{
    uint64_t len;
    *start = c->at;
    len = qc_uint(c, 4);
    *id_size = 4;
    if (c->bad)
    {
        return XX_QCFI_BAD;
    }
    if (!len)
    {
        return XX_QCFI_END;
    }
    if (len == UINT32_MAX)
    {
        len = qc_uint(c, 8);
        *id_size = 8;
    }
    if (c->bad || len > c->end - c->at || len < *id_size)
    {
        return XX_QCFI_BAD;
    }
    *end = c->at + (size_t)len;
    *id = qc_uint(c, *id_size);
    return c->bad ? XX_QCFI_BAD : XX_QCFI_OK;
}

static xx_qcfi_status qc_cie(qc_cursor c, size_t start, size_t end, xx_qcfi_cie *cie)
{
    size_t aug;
    size_t aug_end;
    size_t data_end = end;
    uint64_t v;
    xx_qcfi_status st;
    memset(cie, 0, sizeof(*cie));
    c.end = end;
    cie->offset = start;
    cie->size = end - start;
    cie->address_size = c.s->address_size;
    cie->lsda_encoding = 255;
    cie->version = (uint8_t)qc_uint(&c, 1);
    if (cie->version != 1 && cie->version != 3 && cie->version != 4)
    {
        return XX_QCFI_UNSUPPORTED;
    }
    aug = c.at;
    while (c.at < end && c.s->bytes[c.at])
    {
        ++c.at;
    }
    if (c.at == end)
    {
        return XX_QCFI_BAD;
    }
    aug_end = c.at++;
    if (cie->version == 4)
    {
        cie->address_size = (uint8_t)qc_uint(&c, 1);
        if (qc_uint(&c, 1))
        {
            return XX_QCFI_UNSUPPORTED;
        }
        if (cie->address_size != 4 && cie->address_size != 8)
        {
            return XX_QCFI_UNSUPPORTED;
        }
    }
    /* Historical GCC "eh" carries an absolute EH data pointer. */
    if (aug_end - aug == 2 && c.s->bytes[aug] == 'e' && c.s->bytes[aug + 1] == 'h')
    {
        (void)qc_uint(&c, cie->address_size);
        aug = aug_end;
    }
    cie->code_alignment = qc_uleb(&c);
    cie->data_alignment = qc_sleb(&c);
    cie->return_register = cie->version == 1 ? qc_uint(&c, 1) : qc_uleb(&c);
    if (c.bad || !cie->code_alignment)
    {
        return XX_QCFI_BAD;
    }
    if (aug < aug_end && c.s->bytes[aug] == 'z')
    {
        cie->augmented = true;
        ++aug;
        v = qc_uleb(&c);
        if (c.bad || v > end - c.at)
        {
            return XX_QCFI_BAD;
        }
        data_end = c.at + (size_t)v;
        c.end = data_end;
    }
    for (; aug < aug_end; ++aug)
    {
        switch (c.s->bytes[aug])
        {
            case 'L':
                cie->lsda_encoding = (uint8_t)qc_uint(&c, 1);
                break;
            case 'R':
                cie->pointer_encoding = (uint8_t)qc_uint(&c, 1);
                break;
            case 'P':
            {
                uint8_t enc = (uint8_t)qc_uint(&c, 1);
                st = qc_pointer(&c, enc, cie->address_size, 0, true, &cie->personality);
                if (st != XX_QCFI_OK)
                {
                    return st;
                }
                cie->has_personality = cie->personality != 0;
                cie->personality_indirect = (enc & 128) != 0;
                break;
            }
            case 'S':
                cie->signal_frame = true;
                break;
            case 'B':
                break; /* GNU AArch64 B-key marker, no payload. */
            default:
                return XX_QCFI_UNSUPPORTED;
        }
    }
    if (c.bad)
    {
        return XX_QCFI_BAD;
    }
    if (cie->augmented)
    {
        c.at = data_end;
    }
    cie->instructions_offset = c.at;
    cie->instructions_size = end - c.at;
    return XX_QCFI_OK;
}

static int qc_compare_fdes(const void *a, const void *b)
{
    const xx_qcfi_fde *x = (const xx_qcfi_fde *)a;
    const xx_qcfi_fde *y = (const xx_qcfi_fde *)b;
    if (x->begin != y->begin)
    {
        return x->begin < y->begin ? -1 : 1;
    }
    return x->offset < y->offset ? -1 : x->offset > y->offset ? 1 : 0;
}

xx_qcfi_status xx_qcfi_open(const xx_qcfi_section *s, size_t limit, xx_qcfi_index *out)
{
    qc_cursor c;
    size_t start;
    size_t end;
    size_t n = 0;
    unsigned ids;
    uint64_t id;
    xx_qcfi_status st;
    if (!out)
    {
        return XX_QCFI_BAD;
    }
    memset(out, 0, sizeof(*out));
    if (!s || (!s->bytes && s->size) || (s->address_size != 4 && s->address_size != 8))
    {
        return XX_QCFI_BAD;
    }
    c.s = s;
    c.at = 0;
    c.end = s->size;
    c.bad = false;
    while (c.at < c.end)
    {
        st = qc_record(&c, &start, &end, &ids, &id);
        if (st == XX_QCFI_END)
        {
            if (s->eh_frame)
            {
                break;
            }
            if (++n > limit)
            {
                return XX_QCFI_LIMIT;
            }
            continue;
        }
        if (st != XX_QCFI_OK)
        {
            return st;
        }
        if (++n > limit)
        {
            return XX_QCFI_LIMIT;
        }
        c.at = end;
    }
    if (!n)
    {
        out->section = *s;
        return XX_QCFI_OK;
    }
    if (n > SIZE_MAX / sizeof(*out->cies) || n > SIZE_MAX / sizeof(*out->fdes))
    {
        return XX_QCFI_LIMIT;
    }
    out->cies = (xx_qcfi_cie *)xx_mem_calloc(n, sizeof(*out->cies));
    out->fdes = (xx_qcfi_fde *)xx_mem_calloc(n, sizeof(*out->fdes));
    if (!out->cies || !out->fdes)
    {
        xx_qcfi_close(out);
        return XX_QCFI_OOM;
    }
    out->section = *s;
    c.at = 0;
    /* Two passes admit forward CIE references in .debug_frame. */
    while (c.at < c.end)
    {
        st = qc_record(&c, &start, &end, &ids, &id);
        if (st == XX_QCFI_END)
        {
            if (s->eh_frame)
            {
                break;
            }
            continue;
        }
        if (st != XX_QCFI_OK)
        {
            goto fail;
        }
        if (id == (s->eh_frame ? 0 : ids == 4 ? UINT32_MAX : UINT64_MAX))
        {
            st = qc_cie(c, start, end, &out->cies[out->cie_count]);
            if (st != XX_QCFI_OK)
            {
                goto fail;
            }
            ++out->cie_count;
        }
        c.at = end;
    }
    c.at = 0;
    while (c.at < c.end)
    {
        size_t ci;
        size_t cie_offset;
        qc_cursor d;
        st = qc_record(&c, &start, &end, &ids, &id);
        if (st == XX_QCFI_END)
        {
            if (s->eh_frame)
            {
                break;
            }
            continue;
        }
        if (st != XX_QCFI_OK)
        {
            goto fail;
        }
        if (id == (s->eh_frame ? 0 : ids == 4 ? UINT32_MAX : UINT64_MAX))
        {
            c.at = end;
            continue;
        }
        if (s->eh_frame)
        {
            if (id > c.at - ids)
            {
                st = XX_QCFI_BAD;
                goto fail;
            }
            cie_offset = c.at - ids - (size_t)id;
        }
        else
        {
            if (id > SIZE_MAX)
            {
                st = XX_QCFI_BAD;
                goto fail;
            }
            cie_offset = (size_t)id;
        }
        {
            size_t lo = 0;
            size_t hi = out->cie_count;
            while (lo < hi)
            {
                size_t mid = lo + (hi - lo) / 2;
                if (out->cies[mid].offset < cie_offset)
                {
                    lo = mid + 1;
                }
                else
                {
                    hi = mid;
                }
            }
            ci = lo;
        }
        if (ci == out->cie_count || out->cies[ci].offset != cie_offset)
        {
            st = XX_QCFI_BAD;
            goto fail;
        }
        {
            const xx_qcfi_cie *cie = &out->cies[ci];
            xx_qcfi_fde *f = &out->fdes[out->fde_count];
            uint64_t len;
            d = c;
            d.end = end;
            f->offset = start;
            f->size = end - start;
            f->cie_index = ci;
            st = qc_pointer(&d, cie->pointer_encoding, cie->address_size, 0, false, &f->begin);
            if (st != XX_QCFI_OK)
            {
                goto fail;
            }
            if (cie->pointer_encoding & 128)
            {
                st = XX_QCFI_UNSUPPORTED;
                goto fail;
            }
            st = qc_pointer(&d, cie->pointer_encoding & 15, cie->address_size, 0, false, &len);
            if (st != XX_QCFI_OK)
            {
                goto fail;
            }
            if (len > UINT64_MAX - f->begin)
            {
                st = XX_QCFI_BAD;
                goto fail;
            }
            f->end = f->begin + len;
            if (cie->augmented)
            {
                uint64_t sz = qc_uleb(&d);
                size_t e;
                if (d.bad || sz > end - d.at)
                {
                    st = XX_QCFI_BAD;
                    goto fail;
                }
                e = d.at + (size_t)sz;
                d.end = e;
                if (cie->lsda_encoding != 255)
                {
                    st = qc_pointer(&d, cie->lsda_encoding, cie->address_size, f->begin, true, &f->lsda);
                    if (st != XX_QCFI_OK)
                    {
                        goto fail;
                    }
                    f->has_lsda = f->lsda != 0;
                    f->lsda_indirect = (cie->lsda_encoding & 128) != 0;
                }
                d.at = e;
            }
            if (d.bad)
            {
                st = XX_QCFI_BAD;
                goto fail;
            }
            f->instructions_offset = d.at;
            f->instructions_size = end - d.at;
            ++out->fde_count;
        }
        c.at = end;
    }
    qsort(out->fdes, out->fde_count, sizeof(*out->fdes), qc_compare_fdes);
    return XX_QCFI_OK;
fail:
    xx_qcfi_close(out);
    return st;
}

void xx_qcfi_close(xx_qcfi_index *i)
{
    if (i)
    {
        xx_mem_free(i->cies);
        xx_mem_free(i->fdes);
        memset(i, 0, sizeof(*i));
    }
}

xx_qcfi_status xx_qcfi_find(const xx_qcfi_index *i, uint64_t pc, size_t *fde)
{
    size_t lo = 0;
    size_t hi;
    if (!i || !fde)
    {
        return XX_QCFI_BAD;
    }
    hi = i->fde_count;
    while (lo < hi)
    {
        size_t m = lo + (hi - lo) / 2;
        if (i->fdes[m].begin <= pc)
        {
            lo = m + 1;
        }
        else
        {
            hi = m;
        }
    }
    if (!lo || pc >= i->fdes[lo - 1].end)
    {
        return XX_QCFI_END;
    }
    *fde = lo - 1;
    return XX_QCFI_OK;
}

static uint32_t qc_reg(qc_cursor *c)
{
    uint64_t v = qc_uleb(c);
    if (v >= XX_QCFI_REGISTERS)
    {
        c->bad = true;
    }
    return (uint32_t)v;
}

static void qc_expr(qc_cursor *c, const uint8_t **bytes, size_t *size)
{
    uint64_t n = qc_uleb(c);
    if (c->bad || n > c->end - c->at)
    {
        c->bad = true;
        return;
    }
    *bytes = c->s->bytes + c->at;
    *size = (size_t)n;
    c->at += (size_t)n;
}

static xx_qcfi_status qc_program(const xx_qcfi_index *idx, const xx_qcfi_cie *cie, size_t offset, size_t size,
                                 uint64_t pc, bool initial, const xx_qcfi_row *baseline, xx_qcfi_budget *b,
                                 xx_qcfi_row *row)
{
    qc_cursor c;
    xx_qcfi_row *saved = NULL;
    size_t depth = 0;
    size_t cap = b->stack < 64 ? b->stack : 64;
    xx_qcfi_status status = XX_QCFI_OK;
    c.s = &idx->section;
    c.at = offset;
    c.end = offset + size;
    c.bad = false;
    while (c.at < c.end)
    {
        uint8_t op;
        uint32_t reg = 0;
        uint64_t v = 0;
        uint64_t next = 0;
        int64_t sv = 0;
        bool advance = false;
        if (!b->operations || (b->cancel && b->cancel(b->user)))
        {
            status = XX_QCFI_LIMIT;
            break;
        }
        --b->operations;
        op = (uint8_t)qc_uint(&c, 1);
        if ((op & 0xc0) == 0x40)
        {
            v = op & 63;
            advance = true;
        }
        else if ((op & 0xc0) == 0x80)
        {
            reg = op & 63;
            v = qc_uleb(&c);
            if (v > INT64_MAX || !qc_mul((int64_t)v, cie->data_alignment, &sv))
            {
                c.bad = true;
            }
            row->rules[reg].kind = XX_QCFI_OFFSET;
            row->rules[reg].offset = sv;
            row->rules[reg].explicit_rule = true;
        }
        else if ((op & 0xc0) == 0xc0)
        {
            reg = op & 63;
            row->rules[reg] = baseline->rules[reg];
        }
        else
        {
            switch (op)
            {
                case 0:
                    break;
                case 1:
                    status = qc_pointer(&c, cie->pointer_encoding, cie->address_size, row->begin, false, &next);
                    if (status != XX_QCFI_OK)
                    {
                        goto done;
                    }
                    advance = true;
                    break;
                case 2:
                    v = qc_uint(&c, 1);
                    advance = true;
                    break;
                case 3:
                    v = qc_uint(&c, 2);
                    advance = true;
                    break;
                case 4:
                    v = qc_uint(&c, 4);
                    advance = true;
                    break;
                case 0x1d:
                    v = qc_uint(&c, 8);
                    advance = true;
                    break; /* MIPS advance_loc8 */
                case 5:
                case 0x11:
                case 0x14:
                case 0x15:
                case 0x2f:
                    reg = qc_reg(&c);
                    if (op == 0x11 || op == 0x15)
                    {
                        sv = qc_sleb(&c);
                    }
                    else
                    {
                        v = qc_uleb(&c);
                        if (v > INT64_MAX)
                        {
                            c.bad = true;
                        }
                        sv = (int64_t)v;
                    }
                    if (op == 0x2f)
                    {
                        sv = -sv;
                    }
                    if (!qc_mul(sv, cie->data_alignment, &sv))
                    {
                        c.bad = true;
                    }
                    if (!c.bad)
                    {
                        row->rules[reg].kind = (op == 0x14 || op == 0x15) ? XX_QCFI_VALUE_OFFSET : XX_QCFI_OFFSET;
                        row->rules[reg].offset = sv;
                        row->rules[reg].explicit_rule = true;
                    }
                    break;
                case 6:
                    reg = qc_reg(&c);
                    if (!c.bad)
                    {
                        row->rules[reg] = baseline->rules[reg];
                    }
                    break;
                case 7:
                case 8:
                    reg = qc_reg(&c);
                    if (!c.bad)
                    {
                        row->rules[reg].kind = op == 7 ? XX_QCFI_UNDEFINED : XX_QCFI_SAME;
                        row->rules[reg].explicit_rule = true;
                    }
                    break;
                case 9:
                    reg = qc_reg(&c);
                    v = qc_reg(&c);
                    if (!c.bad)
                    {
                        row->rules[reg].kind = XX_QCFI_REGISTER;
                        row->rules[reg].reg = (uint32_t)v;
                        row->rules[reg].explicit_rule = true;
                    }
                    break;
                case 10:
                    if (depth == cap)
                    {
                        status = XX_QCFI_LIMIT;
                        goto done;
                    }
                    if (!saved)
                    {
                        saved = (xx_qcfi_row *)xx_mem_alloc(cap * sizeof(*saved));
                        if (!saved)
                        {
                            status = XX_QCFI_OOM;
                            goto done;
                        }
                    }
                    saved[depth++] = *row;
                    break;
                case 11:
                    if (!depth)
                    {
                        c.bad = true;
                        break;
                    }
                    {
                        uint64_t loc = row->begin;
                        uint64_t end = row->end;
                        *row = saved[--depth];
                        row->begin = loc;
                        row->end = end;
                    }
                    break;
                case 12:
                case 0x12:
                    reg = qc_reg(&c);
                    if (op == 12)
                    {
                        v = qc_uleb(&c);
                        if (v > INT64_MAX)
                        {
                            c.bad = true;
                        }
                        sv = (int64_t)v;
                    }
                    else
                    {
                        sv = qc_sleb(&c);
                        if (!qc_mul(sv, cie->data_alignment, &sv))
                        {
                            c.bad = true;
                        }
                    }
                    row->cfa_register = reg;
                    row->cfa_offset = sv;
                    row->has_cfa = true;
                    row->cfa_expression = NULL;
                    row->cfa_expression_size = 0;
                    break;
                case 13:
                    row->cfa_register = qc_reg(&c);
                    if ((!row->has_cfa && !initial) || row->cfa_expression)
                    {
                        c.bad = true;
                    }
                    /* Permit a partial CFA definition only in CIE initial
                     * instructions, with the other component initially zero. */
                    row->has_cfa = true;
                    break;
                case 14:
                case 0x13:
                    if (op == 14)
                    {
                        v = qc_uleb(&c);
                        if (v > INT64_MAX)
                        {
                            c.bad = true;
                        }
                        sv = (int64_t)v;
                    }
                    else
                    {
                        sv = qc_sleb(&c);
                        if (!qc_mul(sv, cie->data_alignment, &sv))
                        {
                            c.bad = true;
                        }
                    }
                    if ((!row->has_cfa && !initial) || row->cfa_expression)
                    {
                        c.bad = true;
                    }
                    row->has_cfa = true;
                    row->cfa_offset = sv;
                    break;
                case 15:
                    qc_expr(&c, &row->cfa_expression, &row->cfa_expression_size);
                    row->has_cfa = true;
                    break;
                case 16:
                case 0x16:
                    reg = qc_reg(&c);
                    if (c.bad)
                    {
                        break;
                    }
                    row->rules[reg].kind = op == 16 ? XX_QCFI_EXPRESSION : XX_QCFI_VALUE_EXPRESSION;
                    row->rules[reg].explicit_rule = true;
                    qc_expr(&c, &row->rules[reg].expression, &row->rules[reg].expression_size);
                    break;
                case 0x2d:
                    row->ra_signed = !row->ra_signed;
                    break; /* AArch64 negate_ra_state */
                case 0x2e:
                    row->args_size = qc_uleb(&c);
                    break;
                default:
                    status = XX_QCFI_UNSUPPORTED;
                    goto done;
            }
        }
        if (c.bad)
        {
            status = XX_QCFI_BAD;
            break;
        }
        if (advance)
        {
            if (op != 1)
            {
                if (v > UINT64_MAX / cie->code_alignment || v * cie->code_alignment > UINT64_MAX - row->begin)
                {
                    status = XX_QCFI_BAD;
                    break;
                }
                next = row->begin + v * cie->code_alignment;
            }
            if (next < row->begin || (!initial && next > row->end))
            {
                status = XX_QCFI_BAD;
                break;
            }
            if (!initial && pc < next)
            {
                row->end = next;
                goto done;
            }
            row->begin = next;
        }
    }
done:
    xx_mem_free(saved);
    return status;
}

xx_qcfi_status xx_qcfi_row_at(const xx_qcfi_index *i, size_t fde, uint64_t pc, xx_qcfi_budget *b, xx_qcfi_row *out)
{
    const xx_qcfi_fde *f;
    const xx_qcfi_cie *cie;
    xx_qcfi_row *base;
    xx_qcfi_status st;
    if (!i || !b || !out || fde >= i->fde_count)
    {
        return XX_QCFI_BAD;
    }
    f = &i->fdes[fde];
    cie = &i->cies[f->cie_index];
    if (pc < f->begin || pc >= f->end)
    {
        return XX_QCFI_END;
    }
    base = (xx_qcfi_row *)xx_mem_calloc(1, sizeof(*base));
    if (!base)
    {
        return XX_QCFI_OOM;
    }
    memset(out, 0, sizeof(*out));
    st = qc_program(i, cie, cie->instructions_offset, cie->instructions_size, UINT64_MAX, true, base, b, out);
    if (st == XX_QCFI_OK)
    {
        *base = *out;
        out->begin = f->begin;
        out->end = f->end;
        st = qc_program(i, cie, f->instructions_offset, f->instructions_size, pc, false, base, b, out);
    }
    xx_mem_free(base);
    return st;
}

static unsigned qc_encoded_size(uint8_t e, unsigned address_size)
{
    switch (e & 15)
    {
        case 0:
            return address_size;
        case 2:
        case 10:
            return 2;
        case 3:
        case 11:
            return 4;
        case 4:
        case 12:
            return 8;
        default:
            return 0;
    }
}

xx_qcfi_status xx_qcfi_hdr_find(const xx_qcfi_section *s, uint64_t pc, uint64_t *frame, uint64_t *fde)
{
    qc_cursor c;
    uint8_t fe;
    uint8_t ne;
    uint8_t te;
    uint64_t count;
    uint64_t v;
    unsigned width;
    size_t table;
    size_t lo = 0;
    size_t hi;
    xx_qcfi_status st;
    if (!s || !frame || !fde || s->size < 4)
    {
        return XX_QCFI_BAD;
    }
    c.s = s;
    c.at = 0;
    c.end = s->size;
    c.bad = false;
    if (qc_uint(&c, 1) != 1)
    {
        return XX_QCFI_UNSUPPORTED;
    }
    fe = (uint8_t)qc_uint(&c, 1);
    ne = (uint8_t)qc_uint(&c, 1);
    te = (uint8_t)qc_uint(&c, 1);
    if ((fe | ne | te) & 128)
    {
        return XX_QCFI_UNSUPPORTED;
    }
    st = qc_pointer(&c, fe, s->address_size, 0, false, frame);
    if (st != XX_QCFI_OK)
    {
        return st;
    }
    st = qc_pointer(&c, ne, s->address_size, 0, false, &count);
    if (st != XX_QCFI_OK)
    {
        return st;
    }
    width = qc_encoded_size(te, s->address_size);
    if (!width || (te & 0x70) == 0x50)
    {
        return XX_QCFI_UNSUPPORTED;
    }
    if (count > (s->size - c.at) / (2u * width))
    {
        return XX_QCFI_BAD;
    }
    table = c.at;
    hi = (size_t)count;
    while (lo < hi)
    {
        size_t mid = lo + (hi - lo) / 2;
        c.at = table + mid * width * 2;
        st = qc_pointer(&c, te, s->address_size, 0, false, &v);
        if (st != XX_QCFI_OK)
        {
            return st;
        }
        if (v <= pc)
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
    c.at = table + ((lo - 1) * 2 + 1) * width;
    return qc_pointer(&c, te, s->address_size, 0, false, fde);
}

static uint64_t qc_bytes(const uint8_t *p, unsigned n, bool big)
{
    uint64_t v = 0;
    unsigned j;
    for (j = 0; j < n; ++j)
    {
        v |= (uint64_t)p[j] << (8u * (big ? n - j - 1 : j));
    }
    return v;
}

xx_qcfi_status xx_qcfi_elf_section(const xx_elf *e, const char *name, size_t max_bytes, size_t max_relocations,
                                   uint8_t **bytes, size_t *size, uint64_t *address)
{
    const xx_elf_section_header *names;
    const xx_elf_section_header *target = NULL;
    uint64_t i;
    uint64_t ti = 0;
    size_t unhandled = 0; /* This ABI has no diagnostic output parameter. */
    uint8_t *data = NULL;
    bool wide;
    bool big;
    bool compressed = false;
    xx_io_device *dev;
    xx_qcfi_status status = XX_QCFI_END;
    if (!e || !name || !bytes || !size || !address)
    {
        return XX_QCFI_BAD;
    }
    *bytes = NULL;
    *size = 0;
    *address = 0;
    wide = e->elf_class == 2;
    big = e->data_encoding == 2;
    dev = e->format.device;
    if (e->section_name_index >= e->section_header_count)
    {
        return XX_QCFI_BAD;
    }
    names = &e->section_headers[e->section_name_index];
    for (i = 0; i < e->section_header_count; ++i)
    {
        const xx_elf_section_header *s = &e->section_headers[i];
        char buf[64];
        size_t n;
        if (s->name_offset >= names->size)
        {
            continue;
        }
        n = (size_t)(names->size - s->name_offset);
        if (n >= sizeof(buf))
        {
            n = sizeof(buf) - 1;
        }
        if (names->offset > (uint64_t)INT64_MAX - s->name_offset ||
            !xx_io_read_at(dev, (int64_t)(names->offset + s->name_offset), buf, n))
        {
            return XX_QCFI_BAD;
        }
        buf[n] = 0;
        if (!strcmp(buf, name) || (!strcmp(name, ".debug_frame") && !strcmp(buf, ".zdebug_frame")))
        {
            target = s;
            ti = i;
            compressed = buf[1] == 'z';
            break;
        }
    }
    if (!target)
    {
        return XX_QCFI_END;
    }
    if (target->size > max_bytes || target->size > SIZE_MAX || target->offset > INT64_MAX)
    {
        return XX_QCFI_LIMIT;
    }
    *address = target->address;
    if ((target->flags & 0x800) || compressed)
    {
        /* Reuse the existing compressed debug-section reader where applicable.
         * It also applies all of its supported ELF relocations. */
        if (!strcmp(name, ".debug_frame"))
        {
            xx_dwarf *d = xx_dwarf_open(dev, NULL);
            uint64_t n = 0;
            const uint8_t *p = d ? xx_dwarf_get_section_data(d, XX_DWARF_SECTION_FRAME, &n) : NULL;
            if (p && n)
            {
                if (n > max_bytes || n > SIZE_MAX)
                {
                    xx_dwarf_free(d);
                    return XX_QCFI_LIMIT;
                }
                data = (uint8_t *)xx_mem_alloc((size_t)n);
                if (!data)
                {
                    xx_dwarf_free(d);
                    return XX_QCFI_OOM;
                }
                memcpy(data, p, (size_t)n);
                xx_dwarf_free(d);
                *bytes = data;
                *size = (size_t)n;
                return XX_QCFI_OK;
            }
            xx_dwarf_free(d);
        }
        if (target->flags & 0x800)
        {
            return XX_QCFI_UNSUPPORTED;
        }
    }
    if (!target->size)
    {
        return XX_QCFI_END;
    }
    data = (uint8_t *)xx_mem_alloc((size_t)target->size);
    if (!data)
    {
        return XX_QCFI_OOM;
    }
    if (!xx_io_read_at(dev, (int64_t)target->offset, data, (size_t)target->size))
    {
        status = XX_QCFI_BAD;
        goto fail;
    }
    if (e->type == 1)
    {
        for (i = 0; i < e->section_header_count; ++i)
        {
            const xx_elf_section_header *r = &e->section_headers[i];
            const xx_elf_section_header *sy;
            uint64_t j;
            uint64_t count;
            unsigned rsz = wide ? (r->type == 4 ? 24u : 16u) : (r->type == 4 ? 12u : 8u);
            unsigned ssz = wide ? 24u : 16u;
            if ((r->type != 4 && r->type != 9) || r->info != ti)
            {
                continue;
            }
            if (r->link >= e->section_header_count || r->entry_size < rsz || r->size % r->entry_size)
            {
                status = XX_QCFI_BAD;
                goto fail;
            }
            sy = &e->section_headers[r->link];
            if (sy->entry_size < ssz || sy->size % sy->entry_size)
            {
                status = XX_QCFI_BAD;
                goto fail;
            }
            count = r->size / r->entry_size;
            if (count > max_relocations)
            {
                status = XX_QCFI_LIMIT;
                goto fail;
            }
            max_relocations -= (size_t)count;
            for (j = 0; j < count; ++j)
            {
                uint8_t rb[24];
                uint8_t sb[24];
                uint64_t off;
                uint64_t info;
                uint64_t sym;
                uint64_t type;
                uint64_t val;
                uint64_t add;
                uint64_t loc;
                unsigned width = 0;
                unsigned k;
                bool rel = false;
                loc = r->offset + j * r->entry_size;
                if (loc < r->offset || loc > INT64_MAX || !xx_io_read_at(dev, (int64_t)loc, rb, rsz))
                {
                    status = XX_QCFI_BAD;
                    goto fail;
                }
                off = qc_bytes(rb, wide ? 8 : 4, big);
                info = qc_bytes(rb + (wide ? 8 : 4), wide ? 8 : 4, big);
                sym = info >> (wide ? 32 : 8);
                type = info & (wide ? UINT32_MAX : 255);
                if (wide && (e->machine == 8 || e->machine == 10))
                {
                    sym = qc_bytes(rb + 8, 4, big);
                    /* r_ssym is unused when type2/type3 are NONE. */
                    if (rb[13] || rb[14])
                    {
                        ++unhandled;
                        continue; /* compound relocations are not scalar */
                    }
                    type = rb[15];
                }
                if (!type)
                {
                    continue;
                }
                switch (e->machine)
                {
                    case 62:
                        if (type == 1)
                        {
                            width = 8;
                        }
                        else if (type == 2 || type == 10 || type == 11)
                        {
                            width = 4;
                            rel = type == 2;
                        }
                        else if (type == 24)
                        {
                            width = 8;
                            rel = true;
                        }
                        break;
                    case 3:
                    case 40:
                        if (type == 1 || type == 2 || (e->machine == 40 && type == 3))
                        {
                            width = 4;
                            rel = e->machine == 3 ? type == 2 : type == 3;
                        }
                        break;
                    case 8: /* EM_MIPS */
                    case 10: /* EM_MIPS_RS3_LE */
                        if (type == 2 || type == 18) /* R_MIPS_32 / R_MIPS_64 */
                        {
                            width = type == 2 ? 4 : 8;
                        }
                        break;
                    case 183:
                        if (type >= 257 && type <= 262)
                        {
                            width = 8u >> ((unsigned)(type - 257) % 3);
                            rel = type >= 260;
                        }
                        break;
                    case 21:
                    case 20:
                        if (type == 1 || type == 26)
                        {
                            width = 4;
                            rel = type == 26;
                        }
                        else if (type == 38 || type == 44)
                        {
                            width = 8;
                            rel = type == 44;
                        }
                        break;
                    case 243:
                        if (type == 1)
                        {
                            width = 4;
                        }
                        else if (type == 2)
                        {
                            width = 8;
                        }
                        else if (type >= 33 && type <= 40)
                        {
                            width = 1u << ((unsigned)(type - 33) % 4);
                        }
                        else if (type == 52 || type == 53 || type == 54)
                        {
                            width = 1;
                        }
                        else if (type == 55)
                        {
                            width = 2;
                        }
                        else if (type == 56 || type == 57)
                        {
                            width = 4;
                            rel = type == 57;
                        }
                        break;
                    default:
                        break;
                }
                if (!width)
                {
                    status = XX_QCFI_UNSUPPORTED;
                    goto fail;
                }
                if (off > target->size || width > target->size - off || sym >= sy->size / sy->entry_size)
                {
                    status = XX_QCFI_BAD;
                    goto fail;
                }
                loc = sy->offset + sym * sy->entry_size;
                if (loc < sy->offset || loc > INT64_MAX || !xx_io_read_at(dev, (int64_t)loc, sb, ssz))
                {
                    status = XX_QCFI_BAD;
                    goto fail;
                }
                val = qc_bytes(sb + (wide ? 8 : 4), wide ? 8 : 4, big);
                add = r->type == 4 ? qc_bytes(rb + (wide ? 16 : 8), wide ? 8 : 4, big)
                                   : qc_bytes(data + (size_t)off, width, big);
                if (r->type == 4 && !wide)
                {
                    add = (uint64_t)(int64_t)(int32_t)add;
                }
                val += add;
                if (rel)
                {
                    val -= target->address + off;
                }
                if (e->machine == 243)
                {
                    uint64_t old = qc_bytes(data + (size_t)off, width, big);
                    if (type >= 33 && type <= 36)
                    {
                        val = old + val;
                    }
                    else if (type >= 37 && type <= 40)
                    {
                        val = old - val;
                    }
                    else if (type == 52)
                    {
                        val = (old & 0xc0) | ((old - val) & 63);
                    }
                    else if (type == 53)
                    {
                        val = (old & 0xc0) | (val & 63);
                    }
                }
                for (k = 0; k < width; ++k)
                {
                    data[(size_t)off + k] = (uint8_t)(val >> (8u * (big ? width - k - 1 : k)));
                }
            }
        }
    }
    (void)unhandled; /* No public count field in the existing CFI loader ABI. */
    *bytes = data;
    *size = (size_t)target->size;
    return XX_QCFI_OK;
fail:
    xx_mem_free(data);
    return status;
}
