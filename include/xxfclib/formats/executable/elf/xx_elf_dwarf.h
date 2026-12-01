/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

#ifndef XXFCLIB_ELF_DWARF_H
#define XXFCLIB_ELF_DWARF_H

#include "xxfclib/formats/executable/elf/xx_elf.h"
#include "xxfclib/formats/executable/dwarf/xx_dwarf.h"

#ifdef __cplusplus
extern "C" {
#endif

/* This header is a source-compatible wrapper over the format-neutral DWARF
 * reader in xxfclib/formats/executable/dwarf/xx_dwarf.h.  The record types
 * below are the neutral ones; they carry every field the historic ELF-only
 * reader exposed (in the same order) plus trailing fields added by the
 * neutral reader. */

typedef xx_dwarf_value_kind_t xx_elf_dwarf_value_kind_t;

#define XX_ELF_DWARF_VALUE_NONE XX_DWARF_VALUE_NONE
#define XX_ELF_DWARF_VALUE_UNSIGNED XX_DWARF_VALUE_UNSIGNED
#define XX_ELF_DWARF_VALUE_SIGNED XX_DWARF_VALUE_SIGNED
#define XX_ELF_DWARF_VALUE_STRING XX_DWARF_VALUE_STRING
#define XX_ELF_DWARF_VALUE_REFERENCE XX_DWARF_VALUE_REFERENCE
#define XX_ELF_DWARF_VALUE_BLOCK XX_DWARF_VALUE_BLOCK
#define XX_ELF_DWARF_VALUE_ADDRESS_INDEX XX_DWARF_VALUE_ADDRESS_INDEX
#define XX_ELF_DWARF_VALUE_STRING_INDEX XX_DWARF_VALUE_STRING_INDEX
#define XX_ELF_DWARF_VALUE_LOCLIST_INDEX XX_DWARF_VALUE_LOCLIST_INDEX
#define XX_ELF_DWARF_VALUE_RNGLIST_INDEX XX_DWARF_VALUE_RNGLIST_INDEX
/* ref_sig8 now reports TYPE_SIGNATURE rather than REFERENCE. */
#define XX_ELF_DWARF_VALUE_TYPE_SIGNATURE XX_DWARF_VALUE_TYPE_SIGNATURE

typedef xx_dwarf_attribute xx_elf_dwarf_attribute;
typedef xx_dwarf_die xx_elf_dwarf_die;
typedef xx_dwarf_unit xx_elf_dwarf_unit;
typedef xx_dwarf_abbreviation xx_elf_dwarf_abbreviation;
typedef xx_dwarf_attribute_spec xx_elf_dwarf_attribute_spec;
typedef xx_dwarf_line_file xx_elf_dwarf_line_file;
typedef xx_dwarf_line_row xx_elf_dwarf_line_row;

/* Preserve uses of the historical struct and enum tags as well as typedefs. */
#define xx_elf_dwarf_value_kind_e xx_dwarf_value_kind_e
#define xx_elf_dwarf_attribute xx_dwarf_attribute
#define xx_elf_dwarf_die xx_dwarf_die
#define xx_elf_dwarf_unit xx_dwarf_unit
#define xx_elf_dwarf_abbreviation xx_dwarf_abbreviation
#define xx_elf_dwarf_attribute_spec xx_dwarf_attribute_spec
#define xx_elf_dwarf_line_file xx_dwarf_line_file
#define xx_elf_dwarf_line_row xx_dwarf_line_row

typedef struct xx_elf_dwarf xx_elf_dwarf;

/** Parse bounded DWARF sections nested in an already opened ELF image.
 * Supports DWARF 2 through 5 compilation units, abbreviations and forms, and
 * DWARF 2 through 5 line programs.  ELF SHF_COMPRESSED and GNU .zdebug_ zlib
 * sections are decoded.  Relocatable addresses remain section relative. */
XXFC_API xx_elf_dwarf *xx_elf_dwarf_create(const xx_elf *elf, xx_pd_struct *pd);
XXFC_API void xx_elf_dwarf_free(xx_elf_dwarf *dwarf);
/** True when .debug_line was absent or every present line program was valid.
 * A malformed optional line table is isolated from otherwise valid DIE data. */
XXFC_API bool xx_elf_dwarf_has_valid_line_table(const xx_elf_dwarf *dwarf);

XXFC_API uint64_t xx_elf_dwarf_get_number_of_units(const xx_elf_dwarf *dwarf);
XXFC_API const xx_elf_dwarf_unit *xx_elf_dwarf_get_unit(const xx_elf_dwarf *dwarf, uint64_t index);
XXFC_API uint64_t xx_elf_dwarf_get_number_of_abbreviations(const xx_elf_dwarf *dwarf);
XXFC_API const xx_elf_dwarf_abbreviation *xx_elf_dwarf_get_abbreviation(const xx_elf_dwarf *dwarf, uint64_t index);
XXFC_API const xx_elf_dwarf_attribute_spec *xx_elf_dwarf_get_abbreviation_attribute(const xx_elf_dwarf *dwarf, const xx_elf_dwarf_abbreviation *abbreviation,
                                                                                    uint64_t index);
XXFC_API uint64_t xx_elf_dwarf_get_number_of_dies(const xx_elf_dwarf *dwarf);
XXFC_API const xx_elf_dwarf_die *xx_elf_dwarf_get_die(const xx_elf_dwarf *dwarf, uint64_t index);
XXFC_API const xx_elf_dwarf_attribute *xx_elf_dwarf_get_die_attribute(const xx_elf_dwarf *dwarf, const xx_elf_dwarf_die *die, uint64_t index);
XXFC_API const xx_elf_dwarf_attribute *xx_elf_dwarf_find_die_attribute(const xx_elf_dwarf *dwarf, const xx_elf_dwarf_die *die, uint64_t name);
/** Return a bounded view of an expression or block attribute.  The pointer is
 * owned by dwarf and remains valid until xx_elf_dwarf_free(). */
XXFC_API const uint8_t *xx_elf_dwarf_get_attribute_block(const xx_elf_dwarf *dwarf, const xx_elf_dwarf_attribute *attribute);
XXFC_API const xx_elf_dwarf_die *xx_elf_dwarf_find_die(const xx_elf_dwarf *dwarf, uint64_t tag, const char *name, uint64_t start_index);
/** Section-aware offset lookup; see xx_dwarf_find_die_at_offset(). */
XXFC_API const xx_elf_dwarf_die *xx_elf_dwarf_find_die_at_offset(const xx_elf_dwarf *dwarf, uint32_t section, uint64_t offset);
XXFC_API const xx_elf_dwarf_die *xx_elf_dwarf_resolve_type_signature(const xx_elf_dwarf *dwarf, uint64_t signature);

XXFC_API uint64_t xx_elf_dwarf_get_number_of_line_files(const xx_elf_dwarf *dwarf);
XXFC_API const xx_elf_dwarf_line_file *xx_elf_dwarf_get_line_file(const xx_elf_dwarf *dwarf, uint64_t index);
XXFC_API uint64_t xx_elf_dwarf_get_number_of_line_rows(const xx_elf_dwarf *dwarf);
XXFC_API const xx_elf_dwarf_line_row *xx_elf_dwarf_get_line_row(const xx_elf_dwarf *dwarf, uint64_t index);
/** Return the address-line view used by debugger/source lookup consumers.
 * The first row for an address is retained, later rows with that address and
 * the same line are omitted, and rows for a different line are retained. */
XXFC_API uint64_t xx_elf_dwarf_get_number_of_address_line_rows(const xx_elf_dwarf *dwarf);
XXFC_API const xx_elf_dwarf_line_row *xx_elf_dwarf_get_address_line_row(const xx_elf_dwarf *dwarf, uint64_t index);
/** Unique source paths referenced by address-line rows plus compilation-unit
 * source paths.  Strings are owned by dwarf. */
XXFC_API uint64_t xx_elf_dwarf_get_number_of_source_files(const xx_elf_dwarf *dwarf);
XXFC_API const char *xx_elf_dwarf_get_source_file(const xx_elf_dwarf *dwarf, uint64_t index);
/** Greatest biased address <= address across all sequences, ignoring end rows;
 * gaps/past-end queries may return an earlier row. See xx_dwarf_find_line_row(). */
XXFC_API const xx_elf_dwarf_line_row *xx_elf_dwarf_find_line_row(const xx_elf_dwarf *dwarf, uint64_t address, uint64_t address_bias);

#ifdef __cplusplus
}
#endif

#endif /* XXFCLIB_ELF_DWARF_H */
