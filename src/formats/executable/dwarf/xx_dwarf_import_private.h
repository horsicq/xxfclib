/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT */
#ifndef XX_DWARF_IMPORT_PRIVATE_H
#define XX_DWARF_IMPORT_PRIVATE_H
#include "xxfclib/formats/executable/dwarf/xx_dwarf.h"
/* Internal composition API. No public structures or query ABI are changed.
 * Copies one decoded unit into a private, section-qualified TYPES namespace.
 * Strings, blocks, local references and tree indices are copied/rebased.
 * Existing pointers are invalidated on success only. Failure leaves dst intact.
 * 0 success, 1 OOM, 2 malformed/unsupported, 3 record/byte limit.
 * Duplicate type signatures keep the first definition, including collisions.
 * Non-type units are accepted for the internal ctype document bridge. */
XXFC_API int xx_dwarf_import_unit(xx_dwarf *dst, const xx_dwarf *src, uint64_t unit_index,
                                 uint64_t record_limit, uint64_t byte_limit);
/* Recovery view for a loose file with corrupt type DIEs: retain compile
 * units, skip DW4 TYPES and DW5 type bodies. CU corruption still fails. */
XXFC_API xx_dwarf *xx_dwarf_open_compile_units_checked(xx_io_device *device, xx_dwarf_open_status *status);
XXFC_API bool xx_dwarf_type_units_valid(const xx_dwarf *dwarf);
/* File-document bridge only: flatten the decoded composite into a unique INFO
 * offset namespace for the declaration exporter. Allocation is transactional;
 * raw bytes remain an inspection view, not a serializable DWARF section. */
XXFC_API int xx_dwarf_imports_to_info(xx_dwarf *dwarf, uint64_t byte_limit);
XXFC_API bool xx_dwarf_has_imports(const xx_dwarf *dwarf);
#endif
