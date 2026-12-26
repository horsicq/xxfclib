/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */
#ifndef XXFCLIB_MACHO_RECORDS_H
#define XXFCLIB_MACHO_RECORDS_H

#include "xxfclib/formats/xx_format.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Bounded Mach-O table or bytecode stream to decode. */
typedef enum xx_macho_record_kind_e {
    XX_MACHO_RECORD_REBASE = 0,
    XX_MACHO_RECORD_BIND,
    XX_MACHO_RECORD_WEAK_BIND,
    XX_MACHO_RECORD_LAZY_BIND,
    XX_MACHO_RECORD_REBASE_OPCODE,
    XX_MACHO_RECORD_BIND_OPCODE,
    XX_MACHO_RECORD_WEAK_BIND_OPCODE,
    XX_MACHO_RECORD_LAZY_BIND_OPCODE,
    XX_MACHO_RECORD_EXPORT,
    XX_MACHO_RECORD_FUNCTION_START,
    XX_MACHO_RECORD_DATA_IN_CODE,
    XX_MACHO_RECORD_CHAINED_IMPORT,
    XX_MACHO_RECORD_CHAINED_START,
    XX_MACHO_RECORD_CHAINED_FIXUP,
    XX_MACHO_RECORD_DYSYMTAB_TOC,
    XX_MACHO_RECORD_DYSYMTAB_MODULE,
    XX_MACHO_RECORD_DYSYMTAB_REFERENCE,
    XX_MACHO_RECORD_DYSYMTAB_INDIRECT_SYMBOL,
    XX_MACHO_RECORD_DYSYMTAB_EXTERNAL_RELOCATION,
    XX_MACHO_RECORD_DYSYMTAB_LOCAL_RELOCATION
} xx_macho_record_kind_t;

/** One emitted dyld fixup, or one complete opcode in an OPCODE cursor.
 * opcode_offset is relative to the opcode payload; file_offset is the opcode's
 * slice-relative file offset. State-changing opcodes expose the resulting
 * state, and performing opcodes expose state before their first action.
 * Opcode views retain lazy state across DONE for raw display; semantic lazy
 * fixup records initialize state for each independent entry.
 * operand_a/b and signed_operand preserve encoded operands. symbol is owned
 * by the cursor. UINT64_MAX denotes an unavailable address. */
typedef struct xx_macho_dyld_record_s {
    uint64_t opcode_offset, file_offset, encoded_size;
    uint64_t operand_a, operand_b;
    int64_t signed_operand;
    uint32_t segment_index;
    uint64_t segment_offset, address;
    uint32_t type, flags;
    int64_t library_ordinal, addend;
    const char *symbol;
    uint64_t repeat_count, skip;
    uint8_t opcode, immediate;
    bool action, done, is_bind;
} xx_macho_dyld_record;

/** One export-trie terminal; offsets and addresses retain their native values.
 * node_offset is relative to the trie; terminal_offset is slice-relative.
 * address and resolver_address are preferred virtual addresses; address_offset,
 * stub_offset and resolver_offset are raw trie values. reexport_name may be
 * empty, meaning the same name. String storage belongs to the cursor. */
typedef struct xx_macho_export_record_s {
    const char *name, *reexport_name;
    uint64_t flags, address, address_offset;
    uint64_t reexport_ordinal, stub_offset, resolver_offset, resolver_address;
    uint64_t node_offset, terminal_offset, terminal_size;
} xx_macho_export_record;

/** One LC_FUNCTION_STARTS delta and the resulting preferred virtual address.
 * encoded_offset is slice-relative; file_offset is -1 when unmapped. */
typedef struct xx_macho_function_start_record_s {
    uint64_t delta, address, encoded_offset, encoded_size;
    int64_t file_offset;
} xx_macho_function_start_record;

/** One LC_DATA_IN_CODE entry. entry_offset and offset are slice-relative;
 * address is UINT64_MAX when the covered bytes have no file-backed mapping. */
typedef struct xx_macho_data_in_code_record_s {
    uint32_t index, offset;
    uint16_t length, kind;
    uint64_t entry_offset, address;
} xx_macho_data_in_code_record;

/** Decoded dyld_chained_fixups_header and starts-in-image count.
 * file_offset and size describe the slice-relative fixups payload; other
 * offsets are relative to that payload. Compressed symbol pools are reported
 * by symbols_format and are not decompressed by these cursors. */
typedef struct xx_macho_chained_fixups_header_s {
    uint64_t file_offset, size;
    uint32_t fixups_version, starts_offset, imports_offset, symbols_offset;
    uint32_t imports_count, imports_format, symbols_format, segment_count;
} xx_macho_chained_fixups_header;

/** One chained import in formats 1, 2 or 3. file_offset is slice-relative;
 * raw is the packed ordinal/name word, and name_offset is symbol-pool relative.
 * The signed library ordinal and signed table addend are already decoded. */
typedef struct xx_macho_chained_import_record_s {
    uint32_t index, format, encoded_size, name_offset;
    uint64_t file_offset, raw;
    int64_t library_ordinal, addend;
    bool weak;
    const char *name;
} xx_macho_chained_import_record;

/** One starts-in-segment page, including NONE and MULTI page-start values.
 * Every starts-in-image entry is exposed: present is false for an absent
 * segment offset; has_page is false for absent/zero-page descriptors, whose
 * page_index/page_start are UINT16_MAX. Their file_offset addresses the
 * starts-in-image offset word or the starts-in-segment header, respectively.
 * segment_info_offset is payload-relative; file_offset addresses the page-start
 * word relative to the Mach-O slice. segment_offset is image-base relative. */
typedef struct xx_macho_chained_start_record_s {
    uint32_t segment_index, segment_info_offset, size, max_valid_pointer;
    uint16_t page_size, pointer_format, page_count, page_index, page_start;
    uint64_t segment_offset, file_offset;
    bool present, has_page;
} xx_macho_chained_start_record;

/** One walked chained pointer. file_offset is slice-relative; address and
 * target are preferred virtual addresses. An import's signed table addend and
 * an unauthenticated pointer's encoded addend are combined with overflow checks.
 * Authentication metadata is reported, without authenticating the pointer.
 * name is owned by the cursor; target is UINT64_MAX for bind pointers. */
typedef struct xx_macho_chained_fixup_record_s {
    uint64_t file_offset, address, raw, target;
    uint32_t segment_index, page_index, import_index, next;
    uint16_t pointer_format, diversity;
    uint8_t key;
    bool bind, authenticated, address_diversity, weak;
    int64_t library_ordinal, addend;
    const char *name;
    bool plain; /* 32-bit chains only: no pointer, target is the word's value. */
} xx_macho_chained_fixup_record;

/** One of the six LC_DYSYMTAB tables, selected by the cursor kind.
 * file_offset is slice-relative. TOC uses symbol_index/module_index; modules
 * expose all native module fields; references use symbol_index/flags; indirect
 * symbols preserve sentinel bits in raw. Relocations expose raw_address/info
 * and endian-correct bitfields, including the scattered form. name is the
 * symbol/module string when available, otherwise an empty cursor-owned string. */
typedef struct xx_macho_dysymtab_record_s {
    uint32_t index, encoded_size;
    uint64_t file_offset;
    uint32_t raw, symbol_index, module_index, flags;
    uint32_t module_name, iextdefsym, nextdefsym, irefsym, nrefsym;
    uint32_t ilocalsym, nlocalsym, iextrel, nextrel;
    uint32_t iinit_iterm, ninit_nterm, objc_module_info_size;
    uint64_t objc_module_info_address;
    uint32_t raw_address, raw_info, relocation_address, relocation_value;
    uint8_t pcrel, length, external, type;
    bool scattered;
    const char *name;
} xx_macho_dysymtab_record;

/** Typed current record; select the member that corresponds to state->kind. */
typedef union xx_macho_record_u {
    xx_macho_dyld_record dyld;
    xx_macho_export_record export_record;
    xx_macho_function_start_record function_start;
    xx_macho_data_in_code_record data_in_code;
    xx_macho_chained_import_record chained_import;
    xx_macho_chained_start_record chained_start;
    xx_macho_chained_fixup_record chained_fixup;
    xx_macho_dysymtab_record dysymtab;
} xx_macho_record;

/** Snapshot cursor with the first record already selected on creation.
 * Damage returns a bounded partial cursor: malformed denotes invalid encoding,
 * truncated missing bytes, capped a work/storage limit, and unsupported an
 * unknown format or compressed symbol pool. failed denotes I/O, allocation or
 * cancellation failure. All strings remain valid until this cursor is freed.
 * At most 262144 records, 64 MiB per input table and 64 KiB per string are read. */
typedef struct xx_macho_record_state_s {
    Abstractformat *format;
    xx_macho_record_kind_t kind;
    xx_macho_record current_record;
    int64_t current_index, total_records;
    uint64_t payload_offset, payload_size, declared_count;
    bool has_record, malformed, truncated, capped, unsupported, failed;
    void *internal_state;
} xx_macho_record_state;

/** Decode the first matching load-command payload into a bounded cursor.
 * Dedicated LC_DYLD_EXPORTS_TRIE takes precedence over LC_DYLD_INFO exports.
 * Missing commands return an empty cursor; NULL means a hard failure. Every
 * read preserves the device position. No successful base-info parse is needed. */
XXFC_API xx_macho_record_state *xx_macho_create_records_reading(Abstractformat *self, xx_macho_record_kind_t kind, xx_pd_struct *pd);

/** Decode an explicitly selected slice-relative payload range. This also
 * supports section relocation tables using either relocation record kind.
 * A range extending past EOF returns its readable prefix with truncated set. */
XXFC_API xx_macho_record_state *xx_macho_create_records_reading_at(Abstractformat *self, xx_macho_record_kind_t kind, uint64_t offset, uint64_t size, xx_pd_struct *pd);

/** Return the current typed record, or NULL for exhaustion, failure or a
 * cursor belonging to a different reader. */
XXFC_API const xx_macho_record *xx_macho_get_current_record(Abstractformat *self, const xx_macho_record_state *state);

/** Select the next record. False denotes exhaustion, cancellation or invalid
 * arguments; inspect has_record and failed to distinguish those conditions. */
XXFC_API bool xx_macho_record_move_to_next(Abstractformat *self, xx_macho_record_state *state, xx_pd_struct *pd);

/** Release a cursor and all snapshot/string storage; NULL is accepted. */
XXFC_API void xx_macho_free_records_reading(Abstractformat *self, xx_macho_record_state *state);

/** Read and validate the first LC_DYLD_CHAINED_FIXUPS header and segment count.
 * Returns false for a missing/malformed/truncated header and leaves output zero.
 * Only header and starts-in-image count bytes are read: damaged import/symbol
 * tails and unrelated damaged commands do not invalidate a readable header.
 * The device position is preserved. */
XXFC_API bool xx_macho_read_chained_fixups_header(Abstractformat *self, xx_macho_chained_fixups_header *output, xx_pd_struct *pd);

#ifdef __cplusplus
}
#endif
#endif

