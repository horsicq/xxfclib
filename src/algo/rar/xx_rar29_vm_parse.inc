/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Private RAR 3 filter instruction reader. Operands hold VM offsets only.
 */
typedef struct xx_vm_arg_s {
    uint8_t kind; /* 0 literal, 1 register, 2 memory */
    uint8_t reg;  /* 8 denotes an absolute memory reference */
    uint32_t value;
} xx_vm_arg;

typedef struct xx_vm_insn_s {
    uint8_t op;
    bool byte_mode;
    xx_vm_arg a, b;
} xx_vm_insn;

static bool xx_rar29_vm_arg_read(xx_rar29_bits *bits, bool byte_mode, xx_vm_arg *arg)
{
    uint32_t prefix, reg;
    /* Prefixes: 1 register, 00 literal, 010 indirect, 0110 indexed, 0111 absolute. */
    if (!xx_rar29_read_bits(bits, 1, &prefix)) return false;
    if (prefix) {
        arg->kind = 1;
        if (!xx_rar29_read_bits(bits, 3, &reg)) return false;
        arg->reg = (uint8_t)reg;
        return true;
    }
    if (!xx_rar29_read_bits(bits, 1, &prefix)) return false;
    if (!prefix) return byte_mode ? xx_rar29_read_bits(bits, 8, &arg->value) : xx_rar29_vm_number(bits, &arg->value);
    arg->kind = 2;
    if (!xx_rar29_read_bits(bits, 1, &prefix)) return false;
    reg = 0;
    if (prefix && !xx_rar29_read_bits(bits, 1, &reg)) return false;
    if (reg) arg->reg = 8;
    else {
        if (!xx_rar29_read_bits(bits, 3, &reg)) return false;
        arg->reg = (uint8_t)reg;
    }
    return !prefix || xx_rar29_vm_number(bits, &arg->value);
}

static bool xx_rar29_vm_instruction(xx_rar29_bits *bits, uint32_t index, xx_vm_insn *insn)
{
    uint32_t op, extra;
    bool branch;
    xx_mem_zero(insn, sizeof(*insn));
    if (!xx_rar29_read_bits(bits, 4, &op)) return false;
    if (op >= 8) {
        if (!xx_rar29_read_bits(bits, 2, &extra)) return false;
        op = 8u + (op - 8u) * 4u + extra;
    }
    insn->op = (uint8_t)op;
    if (op == 22 || (op >= 28 && op <= 31) || op == 39) return true;
    branch = op == 4 || op == 5 || op == 8 || (op >= 13 && op <= 18) || op == 21;
    if (!branch && op != 19 && op != 20 && op != 32 && op != 33) {
        if (!xx_rar29_read_bits(bits, 1, &extra)) return false;
        insn->byte_mode = extra != 0;
    }
    if (!xx_rar29_vm_arg_read(bits, insn->byte_mode, &insn->a)) return false;
    if (branch && insn->a.kind == 0) {
        /* Small targets encode a displacement from this instruction. The
         * four ranges are 0..7, -8..-1, 8..127, -128..-9, respectively. */
        uint32_t v = insn->a.value;
        if (v >= 256u) insn->a.value = v - 256u;
        else {
            uint32_t bias = v < 8u ? 0u : v < 16u ? 16u : v < 136u ? 8u : 264u;
            insn->a.value = index + v - bias;
        }
    }
    if (branch || op == 6 || op == 7 || op == 19 || op == 20 || op == 23 || op == 27) return true;
    return xx_rar29_vm_arg_read(bits, insn->byte_mode, &insn->b);
}

static xx_rarx_status_t xx_rar29_vm_parse(const uint8_t *bytes, size_t size, xx_vm_insn **code, size_t *count,
                                         uint8_t **static_data, size_t *static_size)
{
    xx_rar29_bits bits, start;
    xx_vm_insn scratch, *instructions;
    uint32_t value;
    uint8_t checksum = 0, *data = NULL;
    size_t i, n = 0, data_size = 0, data_bit = 0;
    *code = NULL;
    *count = 0;
    *static_data = NULL;
    *static_size = 0;
    if (!bytes || size < 2 || size > 65535u) return XX_RARX_STATUS_CORRUPT;
    for (i = 0; i < size; ++i) checksum ^= bytes[i];
    if (checksum) return XX_RARX_STATUS_CORRUPT;
    bits.data = bytes;
    bits.size = size;
    bits.bit = 8;
    bits.error = XX_RARX_STATUS_OK;
    if (!xx_rar29_read_bits(&bits, 1, &value)) return bits.error;
    if (value) {
        if (!xx_rar29_vm_number(&bits, &value)) return bits.error;
        if (value >= 0x4000u) return XX_RARX_STATUS_LIMIT;
        data_size = (size_t)value + 1u;
        if (data_size > (size * 8u - bits.bit) / 8u) return XX_RARX_STATUS_TRUNCATED;
        data_bit = bits.bit;
        bits.bit += data_size * 8u;
    }
    /* Count first so that many retained programs do not each reserve the
     * worst-case expansion. The final partial byte is padding. */
    start = bits;
    while (size * 8u - bits.bit >= 8u) {
        if (!xx_rar29_vm_instruction(&bits, (uint32_t)n, &scratch)) return bits.error;
        ++n;
    }
    if (!n) return XX_RARX_STATUS_CORRUPT;
    instructions = (xx_vm_insn *)xx_mem_alloc((n + 1u) * sizeof(*instructions));
    if (!instructions) return XX_RARX_STATUS_NO_MEMORY;
    bits = start;
    for (i = 0; i < n; ++i) {
        if (!xx_rar29_vm_instruction(&bits, (uint32_t)i, instructions + i)) goto fail;
    }
    xx_mem_zero(instructions + n, sizeof(*instructions));
    instructions[n].op = 22; /* implicit RET */
    if (data_size) {
        data = (uint8_t *)xx_mem_alloc(data_size);
        if (!data) {
            bits.error = XX_RARX_STATUS_NO_MEMORY;
            goto fail;
        }
        bits.bit = data_bit;
        for (i = 0; i < data_size; ++i) {
            if (!xx_rar29_read_bits(&bits, 8, &value)) goto fail;
            data[i] = (uint8_t)value;
        }
    }
    *code = instructions;
    *count = n + 1u;
    *static_data = data;
    *static_size = data_size;
    return XX_RARX_STATUS_OK;
fail:
    xx_rarx_clear_free(data, data_size);
    xx_rarx_clear_free(instructions, (n + 1u) * sizeof(*instructions));
    return bits.error;
}
