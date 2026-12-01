/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */
#ifndef XXFCLIB_DWARF_CTYPE_H
#define XXFCLIB_DWARF_CTYPE_H

#include "xxfclib/formats/executable/dwarf/xx_dwarf.h"
#include "xxfclib/types/xx_ctype.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum xx_dwarf_ctype_language {
    XX_DWARF_CTYPE_ALL = 0,
    XX_DWARF_CTYPE_C,
    XX_DWARF_CTYPE_CPP
} xx_dwarf_ctype_language;

typedef struct xx_dwarf_ctype_options {
    xx_dwarf_ctype_language language; /* unit family filter; dependencies follow references */
    uint32_t max_depth;              /* 0 = 128; hard limit 256 */
    /* Exclusively for XX_CTYPE_LANGUAGE_CLASSES + XX_CTYPE_ABI_ITANIUM.
     * Explicit C/C++ and MSVC writers require a separately built model with
     * this false: native bit positions omit explicit storage-container padding. */
    bool native_classes;
} xx_dwarf_ctype_options;

typedef struct xx_dwarf_ctype {
    xx_ctype_db db;
    const uint32_t *roots; /* unique UDT / enum definitions and unresolved declarations */
    size_t root_count;
    uint32_t pointer_size; /* 0 for no selected units; mixed address sizes are rejected */
    uint64_t source_language; /* DW_LANG_*; 0 for no units or mixed languages */
    bool big_endian;
    size_t merged_types;
    size_t dynamic_locations; /* expressions / location lists with no constant byte offset */
    size_t opaque_types;      /* type tags / encodings with no C representation */
    size_t unresolved_references; /* present type references with no buildable target; absent type means void */
    size_t unknown_lower_bounds; /* omitted lower bounds using 0 for an unknown unit language */
    const char *error; /* static diagnostic on failure */
} xx_dwarf_ctype;

/* Initialize before build; free after use (also after failure). Build replaces
 * previous contents. All payloads are owned by result; dwarf may be freed as
 * soon as build returns. No reader mutation or process-global state. Void is
 * id 0, references are assigned before filling records, recursion is bounded.
 * NULL options selects all units. Empty DWARF is a successful empty model.
 * Unsupported dynamic expressions are retained, never treated as offset zero.
 * Typedefs are named MODIFIERs; the current writer emits UDTs/enums only.
 * restrict/atomic are retained as metadata. Native Itanium classes also use
 * alignment and the original bit-field declarations; explicit layouts use
 * the reconstructed storage widths and padding.
 */
XXFC_API void xx_dwarf_ctype_init(xx_dwarf_ctype *result);
XXFC_API void xx_dwarf_ctype_free(xx_dwarf_ctype *result);
XXFC_API bool xx_dwarf_ctype_build(const xx_dwarf *dwarf, const xx_dwarf_ctype_options *options, xx_dwarf_ctype *result);

#ifdef __cplusplus
}
#endif
#endif
