/* Copyright (c) 2026 hors<horsicq@gmail.com>. SPDX-License-Identifier: MIT */
#ifndef XXFCLIB_ELF_TABLES_H
#define XXFCLIB_ELF_TABLES_H

#include "xxfclib/formats/executable/elf/xx_elf.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Select every supported table. Program selectors are PROGRAM | header index;
 * plain indices select sections. Cursors borrow the reader and device, start
 * on the first record, and own strings until next/free. Offsets are relative
 * to the ELF base. Errors set pd; exhausted cursors return NULL/false. All
 * cursors cap output and metadata work at 1048576 records/steps. */
#define XX_ELF_TABLE_ALL UINT64_MAX
#define XX_ELF_TABLE_PROGRAM (UINT64_C(1) << 63)
/** Select the dynamic symbol table mapped from PT_DYNAMIC (without sections). */
#define XX_ELF_TABLE_DYNAMIC (UINT64_MAX - UINT64_C(1))

/** Native dynamic entry, including DT_NULL. string is NULL for non-string tags.
 * tag_name is static storage; unknown tags have name "Unknown". */
typedef struct xx_elf_dynamic_record {
    uint64_t table_index, index, record_offset, record_size, tag, value;
    const char *tag_name;
    char *string;
} xx_elf_dynamic_record;
/** Opaque bounded dynamic-table cursor. */
typedef struct xx_elf_dynamic_state xx_elf_dynamic_state;
/** Create a cursor for SHT_DYNAMIC/PT_DYNAMIC; ALL suppresses segment aliases
 * of section tables. A DT_NULL terminates each table and is returned once. */
XXFC_API xx_elf_dynamic_state *xx_elf_create_dynamic_reading(xx_elf *elf, uint64_t table, xx_pd_struct *pd);
/** Return the current entry, or NULL after exhaustion/error. */
XXFC_API const xx_elf_dynamic_record *xx_elf_get_current_dynamic(xx_elf *elf, xx_elf_dynamic_state *state);
/** Advance to the next dynamic entry. */
XXFC_API bool xx_elf_dynamic_move_to_next(xx_elf *elf, xx_elf_dynamic_state *state, xx_pd_struct *pd);
/** Free a dynamic cursor and its current string; NULL is accepted. */
XXFC_API void xx_elf_free_dynamic_reading(xx_elf *elf, xx_elf_dynamic_state *state);
/** Return the static symbolic name without the DT_ prefix. Generic tags are
 * resolved here; processor-specific tags return Unknown without a machine.
 * Cursor records additionally resolve processor tags using the reader's machine
 * and use the same prefix-free labels for compatibility with existing views. */
XXFC_API const char *xx_elf_dynamic_tag_name(uint64_t tag);

/** Complete native symbol fields. raw_section_index retains SHN_XINDEX while
 * section_index resolves SHT_SYMTAB_SHNDX/DT_SYMTAB_SHNDX. version_index keeps
 * the hidden bit; version_hidden also exposes it, and version_name resolves
 * GNU verdef/verneed. name/version_name are owned by the cursor or, for a
 * standalone read, by this record. */
typedef struct xx_elf_symbol_details {
    uint64_t table_index, index, record_offset, record_size;
    uint64_t value, size;
    uint32_t name_offset, section_index;
    uint16_t raw_section_index, version_index;
    uint8_t info, other, binding, type, visibility;
    bool version_hidden;
    char *name, *version_name;
} xx_elf_symbol_details;
/** Opaque cursor over every native symbol, including symbol zero. */
typedef struct xx_elf_symbol_details_state xx_elf_symbol_details_state;
/** Create a raw symbol cursor for one table or ALL. If no section symbol
 * tables exist, ALL falls back to the dynamic table and hash-derived count. */
XXFC_API xx_elf_symbol_details_state *xx_elf_create_symbol_details_reading(xx_elf *elf, uint64_t table, xx_pd_struct *pd);
/** Return the current raw symbol or NULL. */
XXFC_API const xx_elf_symbol_details *xx_elf_get_current_symbol_details(xx_elf *elf, xx_elf_symbol_details_state *state);
/** Advance the raw symbol cursor. */
XXFC_API bool xx_elf_symbol_details_move_to_next(xx_elf *elf, xx_elf_symbol_details_state *state, xx_pd_struct *pd);
/** Free the raw symbol cursor and its strings. */
XXFC_API void xx_elf_free_symbol_details_reading(xx_elf *elf, xx_elf_symbol_details_state *state);
/** Read one symbol by table/index. Zero-initialize output before first use;
 * release successful output with xx_elf_symbol_details_cleanup before reuse. */
XXFC_API bool xx_elf_read_symbol_details(xx_elf *elf, uint64_t table, uint64_t index, xx_elf_symbol_details *output, xx_pd_struct *pd);
/** Release standalone symbol strings and zero the record. */
XXFC_API void xx_elf_symbol_details_cleanup(xx_elf_symbol_details *record);

/** One REL/RELA relocation or one expanded RELR address. offset is r_offset
 * (section-relative for ET_REL); record_offset/size identify the stored record.
 * target_section is UINT64_MAX when unresolved. has_addend is true only for
 * explicit RELA addends; REL's target bytes are not interpreted as an addend.
 * MIPS64's secondary types and special symbol byte are preserved. RELR has
 * info=0 and synthesizes the class/machine ABI's relative type; if no relative
 * type is known, type=0 and type_name="RELR" describe the packed record. */
typedef struct xx_elf_relocation_record {
    uint64_t table_index, index, record_offset, record_size;
    uint64_t offset, info, symbol_index, target_section, raw_word;
    int64_t addend;
    uint32_t kind, type;
    uint8_t type2, type3, special_symbol;
    bool has_addend, from_bitmap;
    const char *type_name;
    char *symbol_name;
} xx_elf_relocation_record;
/** Opaque relocation cursor. */
typedef struct xx_elf_relocation_state xx_elf_relocation_state;
/** Enumerate section REL/RELA/RELR tables. ALL additionally reads DT_REL,
 * DT_RELA, DT_RELR and DT_JMPREL when no relocation sections exist. An explicit
 * PROGRAM selector reads those tables from the selected PT_DYNAMIC segment.
 * RELR bitmaps expand into one record per address; invalid/overflowing streams
 * fail cleanly. Overlapping dynamic relocation ranges are emitted once. */
XXFC_API xx_elf_relocation_state *xx_elf_create_relocations_reading(xx_elf *elf, uint64_t table, xx_pd_struct *pd);
/** Return the current relocation or NULL. */
XXFC_API const xx_elf_relocation_record *xx_elf_get_current_relocation(xx_elf *elf, xx_elf_relocation_state *state);
/** Advance the relocation cursor. */
XXFC_API bool xx_elf_relocation_move_to_next(xx_elf *elf, xx_elf_relocation_state *state, xx_pd_struct *pd);
/** Free relocation state and its current symbol name. */
XXFC_API void xx_elf_free_relocations_reading(xx_elf *elf, xx_elf_relocation_state *state);
/** Return a static ABI relocation name for reader-supported machines, or
 * "Unknown" for unassigned types/machines. */
XXFC_API const char *xx_elf_relocation_type_name(uint16_t machine, uint32_t type);

/** One entry of the ARM EHABI unwind index (PT_ARM_EXIDX, or SHT_ARM_EXIDX of a
 * linked image without it). function is where the code it covers begins: until
 * the next entry's; the index does not say whether that is Thumb code. table is
 * the address of its .ARM.extab record, 0 for inline data (is_inline) and for
 * EXIDX_CANTUNWIND (cannot_unwind). */
typedef struct xx_elf_arm_exidx_record {
    uint64_t index, record_offset;
    uint32_t address, function, table, raw_function, raw_content;
    bool cannot_unwind, is_inline;
} xx_elf_arm_exidx_record;
/** Entries of the index; 0 without one, for other machines and object files. */
XXFC_API uint64_t xx_elf_get_number_of_arm_exidx(xx_elf *elf, xx_pd_struct *pd);
/** Read one entry. False with pd set outside the table or for a bad offset. */
XXFC_API bool xx_elf_read_arm_exidx(xx_elf *elf, uint64_t index, xx_elf_arm_exidx_record *output, xx_pd_struct *pd);

/** Copy the NUL-terminated PT_INTERP string, truncating only the output buffer.
 * length receives the complete byte length excluding NUL when non-NULL.
 * Pass NULL/zero capacity to query length. Missing, unterminated or oversized
 * (over 65536 bytes) interpreters return false and set pd. */
XXFC_API bool xx_elf_get_interpreter(xx_elf *elf, char *buffer, size_t capacity, uint64_t *length, xx_pd_struct *pd);

#ifdef __cplusplus
}
#endif
#endif
