/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT */
#ifndef XX_QUERY_CFI_H
#define XX_QUERY_CFI_H
#include "xxfclib/xxfc_defs.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C"
{
#endif
    /* Format-only readers. All slices borrow the input, all addresses retain the
     * input's link address space. A section must outlive its index and rows. */
    typedef enum xx_qcfi_status
    {
        XX_QCFI_OK,
        XX_QCFI_END,
        XX_QCFI_BAD,
        XX_QCFI_LIMIT,
        XX_QCFI_UNSUPPORTED,
        XX_QCFI_OOM
    } xx_qcfi_status;

    typedef struct xx_qcfi_section
    {
        const uint8_t *bytes;
        size_t size;
        uint64_t address;
        uint64_t text_base;
        uint64_t data_base;
        uint8_t address_size;
        bool big_endian;
        bool eh_frame;
    } xx_qcfi_section;

    typedef struct xx_qcfi_cie
    {
        size_t offset;
        size_t size;
        size_t instructions_offset;
        size_t instructions_size;
        uint64_t code_alignment;
        uint64_t return_register;
        uint64_t personality;
        int64_t data_alignment;
        uint8_t version;
        uint8_t address_size;
        uint8_t pointer_encoding;
        uint8_t lsda_encoding;
        bool augmented;
        bool signal_frame;
        bool has_personality;
        bool personality_indirect;
    } xx_qcfi_cie;

    typedef struct xx_qcfi_fde
    {
        size_t offset;
        size_t size;
        size_t cie_index;
        size_t instructions_offset;
        size_t instructions_size;
        uint64_t begin;
        uint64_t end;
        uint64_t lsda;
        bool has_lsda;
        bool lsda_indirect;
    } xx_qcfi_fde;

    typedef struct xx_qcfi_index
    {
        xx_qcfi_section section;
        xx_qcfi_cie *cies;
        xx_qcfi_fde *fdes;
        size_t cie_count;
        size_t fde_count;
    } xx_qcfi_index;

    typedef enum xx_qcfi_rule_kind
    {
        XX_QCFI_UNDEFINED,
        XX_QCFI_SAME,
        XX_QCFI_REGISTER,
        XX_QCFI_OFFSET,
        XX_QCFI_VALUE_OFFSET,
        XX_QCFI_EXPRESSION,
        XX_QCFI_VALUE_EXPRESSION
    } xx_qcfi_rule_kind;

#define XX_QCFI_REGISTERS 256u

    typedef struct xx_qcfi_rule
    {
        xx_qcfi_rule_kind kind;
        uint32_t reg;
        int64_t offset;
        const uint8_t *expression;
        size_t expression_size;
        bool explicit_rule;
    } xx_qcfi_rule;

    typedef struct xx_qcfi_row
    {
        uint64_t begin;
        uint64_t end;
        uint64_t args_size;
        uint32_t cfa_register;
        int64_t cfa_offset;
        const uint8_t *cfa_expression;
        size_t cfa_expression_size;
        bool has_cfa;
        bool ra_signed;
        xx_qcfi_rule rules[XX_QCFI_REGISTERS];
    } xx_qcfi_row;

    typedef struct xx_qcfi_budget
    {
        size_t operations;
        size_t stack;
        bool (*cancel)(void *);
        void *user;
    } xx_qcfi_budget;

    XXFC_API xx_qcfi_status xx_qcfi_open(const xx_qcfi_section *, size_t max_records, xx_qcfi_index *);
    XXFC_API void xx_qcfi_close(xx_qcfi_index *);
    XXFC_API xx_qcfi_status xx_qcfi_find(const xx_qcfi_index *, uint64_t pc, size_t *fde);
    XXFC_API xx_qcfi_status xx_qcfi_row_at(const xx_qcfi_index *, size_t fde, uint64_t pc, xx_qcfi_budget *,
                                           xx_qcfi_row *);
    /* Return the table's predecessor PC/FDE address using binary search. Fixed
     * width encodings only; indirect addresses are reported as UNSUPPORTED. */
    XXFC_API xx_qcfi_status xx_qcfi_hdr_find(const xx_qcfi_section *, uint64_t pc, uint64_t *frame_address,
                                             uint64_t *fde_address);
    struct xx_elf;
    /* Load a named ELF section, applying ET_REL relocations. The owned result
     * uses xx_mem_free. max_bytes bounds both raw and decompressed data. */
    XXFC_API xx_qcfi_status xx_qcfi_elf_section(const struct xx_elf *, const char *, size_t max_bytes,
                                                size_t max_relocations, uint8_t **bytes, size_t *size,
                                                uint64_t *address);
#ifdef __cplusplus
}
#endif
#endif
