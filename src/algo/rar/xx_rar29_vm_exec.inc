/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * RAR 3 filter interpreter. All addresses, including stack accesses, are
 * guest offsets. Resolve both operands before changing any register.
 */
#define XX_VM_MASK 0x3ffffu
#define XX_VM_CF 1u
#define XX_VM_ZF 2u
#define XX_VM_SF 0x80000000u

static uint32_t xx_vm_load32(const uint8_t *mem, uint32_t p)
{
    return (uint32_t)mem[p & XX_VM_MASK] | ((uint32_t)mem[(p + 1u) & XX_VM_MASK] << 8) |
           ((uint32_t)mem[(p + 2u) & XX_VM_MASK] << 16) | ((uint32_t)mem[(p + 3u) & XX_VM_MASK] << 24);
}

static void xx_vm_store32(uint8_t *mem, uint32_t p, uint32_t v)
{
    unsigned i;
    for (i = 0; i < 4; ++i) mem[(p + i) & XX_VM_MASK] = (uint8_t)(v >> (8u * i));
}

static bool xx_vm_fetch_arg(xx_vm_arg *arg, const uint32_t *r, const uint8_t *mem, uint32_t *v)
{
    if (arg->kind == 0) *v = arg->value;
    else if (arg->kind == 1 && arg->reg < 8) *v = r[arg->reg];
    else if (arg->kind == 2 && arg->reg <= 8) {
        arg->value = (arg->value + (arg->reg == 8 ? 0u : r[arg->reg])) & XX_VM_MASK;
        *v = xx_vm_load32(mem, arg->value);
    } else return false;
    return true;
}

/* Destination has already been resolved and checked by xx_vm_fetch_arg. */
static bool xx_vm_assign(xx_vm_arg dst, uint32_t *r, uint8_t *mem, uint32_t v, bool byte)
{
    if (dst.kind == 1) r[dst.reg] = byte ? ((r[dst.reg] & 0xffffff00u) | (v & 255u)) : v;
    else if (dst.kind == 2) {
        if (byte) mem[dst.value] = (uint8_t)v;
        else xx_vm_store32(mem, dst.value, v);
    } else return false;
    return true;
}

static xx_rarx_status_t xx_rar29_vm_run(const xx_vm_insn *code, size_t count, uint8_t *mem,
                                        uint32_t r[8], uint64_t *budget, xx_pd_struct *progress)
{
    uint32_t flags = 0;
    size_t pc = 0;
    if (!mem || !r || !budget || (!code && count) || count > UINT32_MAX) return XX_RARX_STATUS_INVALID_ARGUMENT;
    if (progress && xx_pd_is_stopped(progress)) return XX_RARX_STATUS_CANCELLED;
    while (pc < count) {
        const xx_vm_insn *in = &code[pc++];
        xx_vm_arg dst = in->a, src = in->b;
        bool byte = in->byte_mode;
        const unsigned width = byte ? 8u : 32u;
        const uint32_t sign = byte ? 128u : XX_VM_SF;
        const uint32_t mask = byte ? 255u : UINT32_MAX;
        uint32_t a, b, result, carry = 0;
        uint64_t wide;
        unsigned i;
        bool set_flags = false;
        if (!*budget) return XX_RARX_STATUS_LIMIT;
        --*budget;
        if ((*budget & 4095u) == 0 && progress && xx_pd_is_stopped(progress)) return XX_RARX_STATUS_CANCELLED;
        if (!xx_vm_fetch_arg(&dst, r, mem, &a) || !xx_vm_fetch_arg(&src, r, mem, &b)) return XX_RARX_STATUS_CORRUPT;
        a &= mask;
        b &= mask;
        switch (in->op) {
        case 0: result = b; break; /* MOV */
        case 1: /* CMP */
        case 3: /* SUB */
        case 38: /* SBB */
            wide = (uint64_t)b + (in->op == 38 ? flags & XX_VM_CF : 0u);
            result = a - (uint32_t)wide;
            carry = a < wide;
            set_flags = true;
            break;
        case 2: /* ADD */
        case 37: /* ADC */
            wide = (uint64_t)a + b + (in->op == 37 ? flags & XX_VM_CF : 0u);
            result = (uint32_t)wide;
            carry = wide > mask;
            set_flags = true;
            break;
        case 4: if (flags & XX_VM_ZF) pc = a; continue; /* JZ */
        case 5: if (!(flags & XX_VM_ZF)) pc = a; continue; /* JNZ */
        case 6: result = a + 1u; set_flags = true; break; /* INC */
        case 7: result = a - 1u; set_flags = true; break; /* DEC */
        case 8: pc = a; continue; /* JMP */
        case 9: result = a ^ b; set_flags = true; break; /* XOR */
        case 10: /* AND */
        case 12: result = a & b; set_flags = true; break; /* TEST */
        case 11: result = a | b; set_flags = true; break; /* OR */
        case 13: if (flags & XX_VM_SF) pc = a; continue; /* JS */
        case 14: if (!(flags & XX_VM_SF)) pc = a; continue; /* JNS */
        case 15: if (flags & XX_VM_CF) pc = a; continue; /* JB */
        case 16: if (flags & (XX_VM_CF | XX_VM_ZF)) pc = a; continue; /* JBE */
        case 17: if (!(flags & (XX_VM_CF | XX_VM_ZF))) pc = a; continue; /* JA */
        case 18: if (!(flags & XX_VM_CF)) pc = a; continue; /* JAE */
        case 19: /* PUSH */
        case 21: /* CALL */
        case 30: /* PUSHF */
            r[7] -= 4u;
            xx_vm_store32(mem, r[7], in->op == 19 ? a : in->op == 21 ? (uint32_t)pc : flags);
            if (in->op == 21) pc = a;
            continue;
        case 20: /* POP */
            if (!xx_vm_assign(dst, r, mem, xx_vm_load32(mem, r[7]), false)) return XX_RARX_STATUS_CORRUPT;
            r[7] += 4u;
            continue;
        case 22: /* RET: only an already empty stack ends this invocation. */
            if (r[7] > XX_VM_MASK) return XX_RARX_STATUS_OK;
            pc = xx_vm_load32(mem, r[7]);
            r[7] += 4u;
            continue;
        case 23: result = ~a; break; /* NOT */
        case 24: /* SHL */
        case 25: /* SHR */
        case 26: /* SAR */
            if (!b) continue;
            set_flags = true;
            if (in->op == 24) {
                if (b <= width) carry = (a >> (width - b)) & 1u;
                result = b < width ? a << b : 0u;
            } else {
                const bool negative = in->op == 26 && (a & sign);
                carry = b <= width ? (a >> (b - 1u)) & 1u : (uint32_t)negative;
                result = b < width ? a >> b : 0u;
                if (negative) result |= b < width ? mask ^ (mask >> b) : mask;
            }
            break;
        case 27: result = 0u - a; carry = a != 0; set_flags = true; break; /* NEG */
        case 28: /* PUSHA saves the original SP as the last register. */
            for (i = 0; i < 8; ++i) xx_vm_store32(mem, r[7] - 4u * (i + 1u), r[i]);
            r[7] -= 32u;
            continue;
        case 29: /* POPA */
            for (i = 0; i < 8; ++i) r[i] = xx_vm_load32(mem, r[7] + 4u * (7u - i));
            continue;
        case 31: /* POPF */
            flags = xx_vm_load32(mem, r[7]);
            r[7] += 4u;
            continue;
        case 32: result = b & 255u; byte = false; break; /* MOVZX */
        case 33: result = ((b & 255u) ^ 128u) - 128u; byte = false; break; /* MOVSX */
        case 34: /* XCHG */
            if (!xx_vm_assign(src, r, mem, a, byte)) return XX_RARX_STATUS_CORRUPT;
            result = b;
            break;
        case 35: result = a * b; break; /* MUL */
        case 36: if (!b) continue; result = a / b; break; /* DIV */
        case 39: continue; /* PRINT has no archive output. */
        default: return XX_RARX_STATUS_UNSUPPORTED_FILTER;
        }
        if (set_flags) {
            result &= mask;
            flags = carry | (!result ? XX_VM_ZF : 0u) | ((result & sign) ? XX_VM_SF : 0u);
        }
        if (in->op != 1 && in->op != 12 && !xx_vm_assign(dst, r, mem, result, byte)) return XX_RARX_STATUS_CORRUPT;
    }
    return XX_RARX_STATUS_OK;
}

#undef XX_VM_MASK
#undef XX_VM_CF
#undef XX_VM_ZF
#undef XX_VM_SF
