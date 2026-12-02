/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT */
#ifndef XX_QUERY_PE_UNWIND_H
#define XX_QUERY_PE_UNWIND_H
#include "xxfclib/formats/executable/dwarf/xx_query_cfi.h"
#ifdef __cplusplus
extern "C"
{
#endif
    typedef struct xx_qpe_image
    {
        const uint8_t *bytes;
        size_t size;
        size_t sections;
        size_t count;
        size_t strings;
        size_t strings_size;
        uint16_t machine;
        uint64_t image_base;
        uint32_t image_size;
        uint32_t headers_size;
        uint32_t pdata_rva;
        uint32_t pdata_size;
    } xx_qpe_image;

    typedef struct xx_qpe_section
    {
        const uint8_t *bytes;
        size_t size;
        uint32_t rva;
        uint32_t virtual_size;
        char name[64];
    } xx_qpe_section;

    typedef struct xx_qpe_function
    {
        uint32_t begin;
        uint32_t end;
        uint32_t unwind;
    } xx_qpe_function;

    typedef struct xx_qpe_code
    {
        uint32_t operand;
        uint32_t function_begin;
        uint16_t code_offset;
        uint8_t op;
        uint8_t info;
        uint8_t frame_reg;
        uint8_t frame_offset;
    } xx_qpe_code;

#define XX_QPE_MAX_CODES 2048u

    typedef struct xx_qpe_unwind
    {
        xx_qpe_function function;
        const uint8_t *raw;
        const uint8_t *arm_codes;
        const uint8_t *arm_scopes;
        size_t raw_size;
        size_t count;
        size_t arm_code_size;
        size_t arm_scope_count;
        uint32_t handler;
        uint32_t packed_word;
        uint32_t arm_epilog_index;
        uint8_t version;
        uint8_t flags;
        uint8_t prologue_size;
        uint8_t frame_register;
        uint8_t frame_offset;
        bool chained;
        bool packed;
        bool arm_epilog_in_header;
        xx_qpe_code codes[XX_QPE_MAX_CODES];
    } xx_qpe_unwind;

    XXFC_API xx_qcfi_status xx_qpe_open(const void *, size_t, xx_qpe_image *);
    XXFC_API xx_qcfi_status xx_qpe_section_at(const xx_qpe_image *, size_t, xx_qpe_section *);
    XXFC_API const uint8_t *xx_qpe_rva(const xx_qpe_image *, uint64_t, size_t);
    XXFC_API xx_qcfi_status xx_qpe_function_at(const xx_qpe_image *, size_t, xx_qpe_function *);
    XXFC_API xx_qcfi_status xx_qpe_find(const xx_qpe_image *, uint64_t, xx_qpe_function *);
    XXFC_API xx_qcfi_status xx_qpe_decode(const xx_qpe_image *, const xx_qpe_function *, xx_qpe_unwind *);

    /* ARM64 bytecode syntax. A descriptor contains raw opcode, byte count and
     * decoded operands; execution and target register mapping belong to callers. */
    typedef struct xx_qpe_arm_code
    {
        uint8_t op;
        uint8_t size;
        uint8_t reg;
        uint8_t reg2;
        uint8_t width;
        uint8_t count;
        uint32_t offset;
        uint32_t allocation;
        bool floating;
        bool preindexed;
        bool terminal;
    } xx_qpe_arm_code;

    XXFC_API xx_qcfi_status xx_qpe_arm_decode(const uint8_t *, size_t, xx_qpe_arm_code *);
    /* Also resolves save_next against its following register-pair save. */
    XXFC_API xx_qcfi_status xx_qpe_arm_decode_at(const uint8_t *, size_t, size_t, xx_qpe_arm_code *);
#ifdef __cplusplus
}
#endif
#endif
