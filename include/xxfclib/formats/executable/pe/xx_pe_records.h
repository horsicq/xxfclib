/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

/* What a PE image states about its code beyond the AMD64 exception directory:
 * the load configuration with its safe-SEH and Guard CF tables, the base
 * relocations, and the ARM and ARM64 exception directory.
 *
 * Every function takes the borrowed device the inspection was made from (its
 * offsets relative to the same image as pe->map), reads bounded records, and
 * changes neither the device cursor nor the inspection. The list readers
 * store at most capacity entries and report the number the image holds in
 * *total, so that a caller can size its array and read again. They return 1
 * when the table was read whole and 0, with *total 0, when it is absent, not
 * file-backed or malformed. */

#ifndef XXFCLIB_PE_RECORDS_H
#define XXFCLIB_PE_RECORDS_H

#include "xxfclib/formats/executable/pe/xx_pe_inspect.h"

#ifdef __cplusplus
extern "C" {
#endif

/* IMAGE_LOAD_CONFIG_DIRECTORY: the fields that name code. Addresses are
 * virtual addresses, as the file states them; a field the directory is too
 * short to hold is 0. */
typedef struct {
    uint32_t size; /* As the directory states it. */
    uint64_t security_cookie;
    uint64_t se_handler_table; /* 32-bit x86 only. */
    uint64_t se_handler_count;
    uint64_t guard_check_pointer; /* The variable that holds the check function. */
    uint64_t guard_dispatch_pointer;
    uint64_t guard_function_table;
    uint64_t guard_function_count;
    uint32_t guard_flags;
} xx_pe_load_config;

typedef struct {
    uint32_t rva;
    uint8_t type; /* IMAGE_REL_BASED_*: 3 HIGHLOW, 10 DIR64, 5 ARM_MOV32, 7 THUMB_MOV32, ... */
} xx_pe_base_relocation;

typedef struct {
    uint32_t begin_rva; /* Without the Thumb bit. */
    uint32_t size;      /* Bytes; 0 when the unwind record is not readable. */
    uint8_t thumb;
    uint8_t fragment; /* Continues another function: no prologue of its own. */
    uint8_t handler_scopes; /* As in xx_pe_amd64_function. */
    uint32_t handler_rva;   /* 0 when the record names no exception handler. */
    uint32_t handler_word;
} xx_pe_arm_function;

#define XX_PE_RECORDS_LIMIT UINT32_C(16777216) /* Entries of one table. */

XXFC_API int xx_pe_inspect_load_config(const xx_pe_inspection *pe, xx_io_device *device, xx_pe_load_config *config);
/* The RVAs of the safe exception handlers of a 32-bit x86 image. */
XXFC_API int xx_pe_inspect_safe_handlers(const xx_pe_inspection *pe, xx_io_device *device, const xx_pe_load_config *config, uint32_t *rvas, uint32_t capacity, uint32_t *total);
/* The RVAs of the functions whose address is taken (/guard:cf). */
XXFC_API int xx_pe_inspect_guard_functions(const xx_pe_inspection *pe, xx_io_device *device, const xx_pe_load_config *config, uint32_t *rvas, uint32_t capacity, uint32_t *total);
/* The places the loader adjusts, without the padding entries (type 0). */
XXFC_API int xx_pe_inspect_base_relocations(const xx_pe_inspection *pe, xx_io_device *device, xx_pe_base_relocation *relocations, uint32_t capacity, uint32_t *total);
/* The addresses (virtual, not relative) of the thread-local storage callbacks. */
XXFC_API int xx_pe_inspect_tls_callbacks(const xx_pe_inspection *pe, xx_io_device *device, uint64_t *addresses, uint32_t capacity, uint32_t *total);
/* The exception directory of an ARM (Thumb-2) or ARM64 image. */
XXFC_API int xx_pe_inspect_arm_functions(const xx_pe_inspection *pe, xx_io_device *device, xx_pe_arm_function *functions, uint32_t capacity, uint32_t *total);

#ifdef __cplusplus
}
#endif

#endif /* XXFCLIB_PE_RECORDS_H */
