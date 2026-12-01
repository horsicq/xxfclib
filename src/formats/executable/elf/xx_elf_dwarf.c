/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Source-compatible ELF entry points over the format-neutral DWARF reader
 * (xxfclib/formats/executable/dwarf/xx_dwarf.h).  Every function forwards to
 * the shared implementation; the record types are shared as well, so the
 * accessors below only unwrap the handle.
 *
 * Behavior changes from the historic ELF-only reader:
 * - Unsupported relocations leave fields stored and are counted by the neutral
 *   reader; RISC-V ADD/SUB relocations and zstd sections are now supported.
 * - Repeated info/types sections are concatenated; offsets use that combined
 *   namespace. Types DIEs follow info DIEs, so offsets are not globally sorted.
 * - Trailing zero padding in info/line sections is accepted.
 * - Missing/out-of-range addrx/strx tables preserve unresolved indices; an
 *   unresolved address is ADDRESS_INDEX, an unresolved string has NULL text.
 * - A types-only image without abbreviations fails instead of opening empty.
 * - ref_sig8 uses TYPE_SIGNATURE instead of REFERENCE; types sections and
 *   signature lookup are supported. Record prefixes are source compatible,
 *   but added trailing fields change sizeof (no binary ABI compatibility).
 */

#include "xxfclib/formats/executable/elf/xx_elf_dwarf.h"
#include "xxfclib/memory/xx_memory.h"

struct xx_elf_dwarf {
    xx_dwarf *inner;
};

const xx_elf_dwarf_die *xx_elf_dwarf_find_die_at_offset(const xx_elf_dwarf *dwarf, uint32_t section, uint64_t offset)
{
    return dwarf ? xx_dwarf_find_die_at_offset(dwarf->inner, section, offset) : NULL;
}

const xx_elf_dwarf_die *xx_elf_dwarf_resolve_type_signature(const xx_elf_dwarf *dwarf, uint64_t signature)
{
    return dwarf ? xx_dwarf_resolve_type_signature(dwarf->inner, signature) : NULL;
}

xx_elf_dwarf *xx_elf_dwarf_create(const xx_elf *elf, xx_pd_struct *pd)
{
    xx_elf_dwarf *dwarf;
    xx_dwarf *inner = xx_dwarf_open_elf(elf, pd);
    if (!inner) return NULL;
    dwarf = (xx_elf_dwarf *)xx_mem_alloc(sizeof(*dwarf));
    if (!dwarf) {
        xx_dwarf_free(inner);
        return NULL;
    }
    dwarf->inner = inner;
    return dwarf;
}

void xx_elf_dwarf_free(xx_elf_dwarf *dwarf)
{
    if (!dwarf) return;
    xx_dwarf_free(dwarf->inner);
    xx_mem_free(dwarf);
}

bool xx_elf_dwarf_has_valid_line_table(const xx_elf_dwarf *dwarf)
{
    return dwarf && xx_dwarf_has_valid_line_table(dwarf->inner);
}

uint64_t xx_elf_dwarf_get_number_of_units(const xx_elf_dwarf *dwarf)
{
    return dwarf ? xx_dwarf_get_number_of_units(dwarf->inner) : 0U;
}

const xx_elf_dwarf_unit *xx_elf_dwarf_get_unit(const xx_elf_dwarf *dwarf, uint64_t index)
{
    return dwarf ? xx_dwarf_get_unit(dwarf->inner, index) : NULL;
}

uint64_t xx_elf_dwarf_get_number_of_abbreviations(const xx_elf_dwarf *dwarf)
{
    return dwarf ? xx_dwarf_get_number_of_abbreviations(dwarf->inner) : 0U;
}

const xx_elf_dwarf_abbreviation *xx_elf_dwarf_get_abbreviation(const xx_elf_dwarf *dwarf, uint64_t index)
{
    return dwarf ? xx_dwarf_get_abbreviation(dwarf->inner, index) : NULL;
}

const xx_elf_dwarf_attribute_spec *xx_elf_dwarf_get_abbreviation_attribute(const xx_elf_dwarf *dwarf, const xx_elf_dwarf_abbreviation *abbreviation,
                                                                            uint64_t index)
{
    return dwarf ? xx_dwarf_get_abbreviation_attribute(dwarf->inner, abbreviation, index) : NULL;
}

uint64_t xx_elf_dwarf_get_number_of_dies(const xx_elf_dwarf *dwarf)
{
    return dwarf ? xx_dwarf_get_number_of_dies(dwarf->inner) : 0U;
}

const xx_elf_dwarf_die *xx_elf_dwarf_get_die(const xx_elf_dwarf *dwarf, uint64_t index)
{
    return dwarf ? xx_dwarf_get_die(dwarf->inner, index) : NULL;
}

const xx_elf_dwarf_attribute *xx_elf_dwarf_get_die_attribute(const xx_elf_dwarf *dwarf, const xx_elf_dwarf_die *die, uint64_t index)
{
    return dwarf ? xx_dwarf_get_die_attribute(dwarf->inner, die, index) : NULL;
}

const xx_elf_dwarf_attribute *xx_elf_dwarf_find_die_attribute(const xx_elf_dwarf *dwarf, const xx_elf_dwarf_die *die, uint64_t name)
{
    return dwarf ? xx_dwarf_find_die_attribute(dwarf->inner, die, name) : NULL;
}

const uint8_t *xx_elf_dwarf_get_attribute_block(const xx_elf_dwarf *dwarf, const xx_elf_dwarf_attribute *attribute)
{
    return dwarf ? xx_dwarf_get_attribute_block(dwarf->inner, attribute) : NULL;
}

const xx_elf_dwarf_die *xx_elf_dwarf_find_die(const xx_elf_dwarf *dwarf, uint64_t tag, const char *name, uint64_t start_index)
{
    return dwarf ? xx_dwarf_find_die(dwarf->inner, tag, name, start_index) : NULL;
}

uint64_t xx_elf_dwarf_get_number_of_line_files(const xx_elf_dwarf *dwarf)
{
    return dwarf ? xx_dwarf_get_number_of_line_files(dwarf->inner) : 0U;
}

const xx_elf_dwarf_line_file *xx_elf_dwarf_get_line_file(const xx_elf_dwarf *dwarf, uint64_t index)
{
    return dwarf ? xx_dwarf_get_line_file(dwarf->inner, index) : NULL;
}

uint64_t xx_elf_dwarf_get_number_of_line_rows(const xx_elf_dwarf *dwarf)
{
    return dwarf ? xx_dwarf_get_number_of_line_rows(dwarf->inner) : 0U;
}

const xx_elf_dwarf_line_row *xx_elf_dwarf_get_line_row(const xx_elf_dwarf *dwarf, uint64_t index)
{
    return dwarf ? xx_dwarf_get_line_row(dwarf->inner, index) : NULL;
}

uint64_t xx_elf_dwarf_get_number_of_address_line_rows(const xx_elf_dwarf *dwarf)
{
    return dwarf ? xx_dwarf_get_number_of_address_line_rows(dwarf->inner) : 0U;
}

const xx_elf_dwarf_line_row *xx_elf_dwarf_get_address_line_row(const xx_elf_dwarf *dwarf, uint64_t index)
{
    return dwarf ? xx_dwarf_get_address_line_row(dwarf->inner, index) : NULL;
}

uint64_t xx_elf_dwarf_get_number_of_source_files(const xx_elf_dwarf *dwarf)
{
    return dwarf ? xx_dwarf_get_number_of_source_files(dwarf->inner) : 0U;
}

const char *xx_elf_dwarf_get_source_file(const xx_elf_dwarf *dwarf, uint64_t index)
{
    return dwarf ? xx_dwarf_get_source_file(dwarf->inner, index) : NULL;
}

const xx_elf_dwarf_line_row *xx_elf_dwarf_find_line_row(const xx_elf_dwarf *dwarf, uint64_t address, uint64_t address_bias)
{
    return dwarf ? xx_dwarf_find_line_row(dwarf->inner, address, address_bias) : NULL;
}
