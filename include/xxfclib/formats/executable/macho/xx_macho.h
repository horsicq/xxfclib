/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

#ifndef XXFCLIB_FORMAT_MACHO_H
#define XXFCLIB_FORMAT_MACHO_H

#include "xxfclib/formats/xx_format.h"

#ifdef __cplusplus
extern "C" {
#endif

#define XX_MACHO_MAGIC_32 UINT32_C(0xfeedface)
#define XX_MACHO_CIGAM_32 UINT32_C(0xcefaedfe)
#define XX_MACHO_MAGIC_64 UINT32_C(0xfeedfacf)
#define XX_MACHO_CIGAM_64 UINT32_C(0xcffaedfe)

#define XX_MACHO_FILE_OBJECT UINT32_C(1)
#define XX_MACHO_FILE_EXECUTE UINT32_C(2)
#define XX_MACHO_FILE_FVMLIB UINT32_C(3)
#define XX_MACHO_FILE_CORE UINT32_C(4)
#define XX_MACHO_FILE_PRELOAD UINT32_C(5)
#define XX_MACHO_FILE_DYLIB UINT32_C(6)
#define XX_MACHO_FILE_DYLINKER UINT32_C(7)
#define XX_MACHO_FILE_BUNDLE UINT32_C(8)
#define XX_MACHO_FILE_DYLIB_STUB UINT32_C(9)
#define XX_MACHO_FILE_DSYM UINT32_C(10)
#define XX_MACHO_FILE_KEXT_BUNDLE UINT32_C(11)
#define XX_MACHO_FILE_FILESET UINT32_C(12)
#define XX_MACHO_FILE_GPU_EXECUTE UINT32_C(13)
#define XX_MACHO_FILE_GPU_DYLIB UINT32_C(14)

#define XX_MACHO_LOAD_SEGMENT UINT32_C(0x00000001)
#define XX_MACHO_LOAD_SYMTAB UINT32_C(0x00000002)
#define XX_MACHO_LOAD_SYMSEG UINT32_C(0x00000003)
#define XX_MACHO_LOAD_THREAD UINT32_C(0x00000004)
#define XX_MACHO_LOAD_UNIXTHREAD UINT32_C(0x00000005)
#define XX_MACHO_LOAD_FVMLIB UINT32_C(0x00000006)
#define XX_MACHO_LOAD_ID_FVMLIB UINT32_C(0x00000007)
#define XX_MACHO_LOAD_IDENT UINT32_C(0x00000008)
#define XX_MACHO_LOAD_FVMFILE UINT32_C(0x00000009)
#define XX_MACHO_LOAD_PREPAGE UINT32_C(0x0000000a)
#define XX_MACHO_LOAD_DYSYMTAB UINT32_C(0x0000000b)
#define XX_MACHO_LOAD_DYLIB UINT32_C(0x0000000c)
#define XX_MACHO_LOAD_ID_DYLIB UINT32_C(0x0000000d)
#define XX_MACHO_LOAD_DYLINKER UINT32_C(0x0000000e)
#define XX_MACHO_LOAD_ID_DYLINKER UINT32_C(0x0000000f)
#define XX_MACHO_LOAD_PREBOUND_DYLIB UINT32_C(0x00000010)
#define XX_MACHO_LOAD_ROUTINES UINT32_C(0x00000011)
#define XX_MACHO_LOAD_SUB_FRAMEWORK UINT32_C(0x00000012)
#define XX_MACHO_LOAD_SUB_UMBRELLA UINT32_C(0x00000013)
#define XX_MACHO_LOAD_SUB_CLIENT UINT32_C(0x00000014)
#define XX_MACHO_LOAD_SUB_LIBRARY UINT32_C(0x00000015)
#define XX_MACHO_LOAD_TWOLEVEL_HINTS UINT32_C(0x00000016)
#define XX_MACHO_LOAD_PREBIND_CKSUM UINT32_C(0x00000017)
#define XX_MACHO_LOAD_WEAK_DYLIB UINT32_C(0x80000018)
#define XX_MACHO_LOAD_SEGMENT_64 UINT32_C(0x00000019)
#define XX_MACHO_LOAD_ROUTINES_64 UINT32_C(0x0000001a)
#define XX_MACHO_LOAD_UUID UINT32_C(0x0000001b)
#define XX_MACHO_LOAD_RPATH UINT32_C(0x8000001c)
#define XX_MACHO_LOAD_CODE_SIGNATURE UINT32_C(0x0000001d)
#define XX_MACHO_LOAD_SEGMENT_SPLIT_INFO UINT32_C(0x0000001e)
#define XX_MACHO_LOAD_REEXPORT_DYLIB UINT32_C(0x8000001f)
#define XX_MACHO_LOAD_LAZY_DYLIB UINT32_C(0x00000020)
#define XX_MACHO_LOAD_ENCRYPTION_INFO UINT32_C(0x00000021)
#define XX_MACHO_LOAD_DYLD_INFO UINT32_C(0x00000022)
#define XX_MACHO_LOAD_DYLD_INFO_ONLY UINT32_C(0x80000022)
#define XX_MACHO_LOAD_UPWARD_DYLIB UINT32_C(0x80000023)
#define XX_MACHO_LOAD_VERSION_MIN_MACOSX UINT32_C(0x00000024)
#define XX_MACHO_LOAD_VERSION_MIN_IPHONEOS UINT32_C(0x00000025)
#define XX_MACHO_LOAD_FUNCTION_STARTS UINT32_C(0x00000026)
#define XX_MACHO_LOAD_DYLD_ENVIRONMENT UINT32_C(0x00000027)
#define XX_MACHO_LOAD_MAIN UINT32_C(0x80000028)
#define XX_MACHO_LOAD_DATA_IN_CODE UINT32_C(0x00000029)
#define XX_MACHO_LOAD_SOURCE_VERSION UINT32_C(0x0000002a)
#define XX_MACHO_LOAD_DYLIB_CODE_SIGN_DRS UINT32_C(0x0000002b)
#define XX_MACHO_LOAD_ENCRYPTION_INFO_64 UINT32_C(0x0000002c)
#define XX_MACHO_LOAD_LINKER_OPTION UINT32_C(0x0000002d)
#define XX_MACHO_LOAD_LINKER_OPTIMIZATION_HINT UINT32_C(0x0000002e)
#define XX_MACHO_LOAD_VERSION_MIN_TVOS UINT32_C(0x0000002f)
#define XX_MACHO_LOAD_VERSION_MIN_WATCHOS UINT32_C(0x00000030)
#define XX_MACHO_LOAD_NOTE UINT32_C(0x00000031)
#define XX_MACHO_LOAD_BUILD_VERSION UINT32_C(0x00000032)
#define XX_MACHO_LOAD_DYLD_EXPORTS_TRIE UINT32_C(0x80000033)
#define XX_MACHO_LOAD_DYLD_CHAINED_FIXUPS UINT32_C(0x80000034)
#define XX_MACHO_LOAD_FILESET_ENTRY UINT32_C(0x80000035)
#define XX_MACHO_LOAD_ATOM_INFO UINT32_C(0x00000036)
#define XX_MACHO_LOAD_FUNCTION_VARIANTS UINT32_C(0x00000037)
#define XX_MACHO_LOAD_FUNCTION_VARIANT_FIXUPS UINT32_C(0x00000038)
#define XX_MACHO_LOAD_TARGET_TRIPLE UINT32_C(0x00000039)
#define XX_MACHO_LOAD_LAZY_LOAD_DYLIB_INFO UINT32_C(0x0000003a)

/* The ids are defined by xxdatastructs src/datastructs/macho.xxds and must match it. */
/** Mach-O structures exposed through Abstractformat's data-structure stream. */
typedef enum xx_macho_data_struct_id_e {
    XX_MACHO_DATA_STRUCT_UNKNOWN = 0,
    XX_MACHO_DATA_STRUCT_MACH_HEADER,
    XX_MACHO_DATA_STRUCT_MACH_HEADER_64,
    XX_MACHO_DATA_STRUCT_LOAD_COMMAND,
    XX_MACHO_DATA_STRUCT_SEGMENT_COMMAND,
    XX_MACHO_DATA_STRUCT_SEGMENT_COMMAND_64,
    XX_MACHO_DATA_STRUCT_SECTION,
    XX_MACHO_DATA_STRUCT_SECTION_64,
    XX_MACHO_DATA_STRUCT_DYLIB_COMMAND,
    XX_MACHO_DATA_STRUCT_DYLINKER_COMMAND,
    XX_MACHO_DATA_STRUCT_RPATH_COMMAND,
    XX_MACHO_DATA_STRUCT_SYMTAB_COMMAND,
    XX_MACHO_DATA_STRUCT_DYSYMTAB_COMMAND,
    XX_MACHO_DATA_STRUCT_UUID_COMMAND,
    XX_MACHO_DATA_STRUCT_VERSION_MIN_COMMAND,
    XX_MACHO_DATA_STRUCT_BUILD_VERSION_COMMAND,
    XX_MACHO_DATA_STRUCT_SOURCE_VERSION_COMMAND,
    XX_MACHO_DATA_STRUCT_ENTRY_POINT_COMMAND,
    XX_MACHO_DATA_STRUCT_ENCRYPTION_INFO_COMMAND,
    XX_MACHO_DATA_STRUCT_ENCRYPTION_INFO_COMMAND_64,
    XX_MACHO_DATA_STRUCT_LINKEDIT_DATA_COMMAND,
    XX_MACHO_DATA_STRUCT_DYLD_INFO_COMMAND,
    XX_MACHO_DATA_STRUCT_NLIST,
    XX_MACHO_DATA_STRUCT_NLIST_64,
    XX_MACHO_DATA_STRUCT_STRING_TABLE,
    XX_MACHO_DATA_STRUCT_INDIRECT_SYMBOL,
    XX_MACHO_DATA_STRUCT_FUNCTION_STARTS,
    XX_MACHO_DATA_STRUCT_DATA_IN_CODE,
    XX_MACHO_DATA_STRUCT_CHAINED_FIXUPS_HEADER,
    XX_MACHO_DATA_STRUCT_CHAINED_IMPORT,
    XX_MACHO_DATA_STRUCT_EXPORT,

    /* Complete thin-Mach-O load-command and fixed child layouts. */
    XX_MACHO_DATA_STRUCT_SYMSEG_COMMAND,
    XX_MACHO_DATA_STRUCT_THREAD_COMMAND,
    XX_MACHO_DATA_STRUCT_THREAD_STATE_HEADER,
    XX_MACHO_DATA_STRUCT_FVMLIB_COMMAND,
    XX_MACHO_DATA_STRUCT_FVMFILE_COMMAND,
    XX_MACHO_DATA_STRUCT_IDENT_COMMAND,
    XX_MACHO_DATA_STRUCT_PREBOUND_DYLIB_COMMAND,
    XX_MACHO_DATA_STRUCT_ROUTINES_COMMAND,
    XX_MACHO_DATA_STRUCT_ROUTINES_COMMAND_64,
    XX_MACHO_DATA_STRUCT_SUB_FRAMEWORK_COMMAND,
    XX_MACHO_DATA_STRUCT_SUB_UMBRELLA_COMMAND,
    XX_MACHO_DATA_STRUCT_SUB_CLIENT_COMMAND,
    XX_MACHO_DATA_STRUCT_SUB_LIBRARY_COMMAND,
    XX_MACHO_DATA_STRUCT_TWOLEVEL_HINTS_COMMAND,
    XX_MACHO_DATA_STRUCT_PREBIND_CKSUM_COMMAND,
    XX_MACHO_DATA_STRUCT_LINKER_OPTION_COMMAND,
    XX_MACHO_DATA_STRUCT_NOTE_COMMAND,
    XX_MACHO_DATA_STRUCT_BUILD_TOOL_VERSION,
    XX_MACHO_DATA_STRUCT_FILESET_ENTRY_COMMAND,
    XX_MACHO_DATA_STRUCT_DYLIB_MODULE,
    XX_MACHO_DATA_STRUCT_DYLIB_MODULE_64,
    XX_MACHO_DATA_STRUCT_DYLIB_TABLE_OF_CONTENTS,
    XX_MACHO_DATA_STRUCT_DYLIB_REFERENCE,
    XX_MACHO_DATA_STRUCT_RELOCATION_INFO,
    XX_MACHO_DATA_STRUCT_TWOLEVEL_HINT,
    XX_MACHO_DATA_STRUCT_CHAINED_STARTS_IN_IMAGE,
    XX_MACHO_DATA_STRUCT_CHAINED_STARTS_IN_SEGMENT,
    XX_MACHO_DATA_STRUCT_CHAINED_IMPORT_ADDEND,
    XX_MACHO_DATA_STRUCT_CHAINED_IMPORT_ADDEND64,
    XX_MACHO_DATA_STRUCT_CODE_SIGNATURE_SUPERBLOB,
    XX_MACHO_DATA_STRUCT_CODE_SIGNATURE_BLOB_INDEX,
    XX_MACHO_DATA_STRUCT_CODE_SIGNATURE_CODE_DIRECTORY,
    XX_MACHO_DATA_STRUCT_TARGET_TRIPLE_COMMAND,
    XX_MACHO_DATA_STRUCT_CHAINED_SEG_INFO_OFFSET,
    XX_MACHO_DATA_STRUCT_CHAINED_PAGE_START,
    XX_MACHO_DATA_STRUCT_CODE_SIGNATURE_BLOB,
    XX_MACHO_DATA_STRUCT_THREAD_STATE_WORD,
    XX_MACHO_DATA_STRUCT_X86_THREAD_STATE32,
    XX_MACHO_DATA_STRUCT_X86_THREAD_STATE64,
    XX_MACHO_DATA_STRUCT_ARM_THREAD_STATE32,
    XX_MACHO_DATA_STRUCT_ARM_THREAD_STATE64,
    XX_MACHO_DATA_STRUCT_PPC_THREAD_STATE32,
    XX_MACHO_DATA_STRUCT_PPC_THREAD_STATE64,
    XX_MACHO_DATA_STRUCT_CHAINED_STARTS_OFFSETS,
    XX_MACHO_DATA_STRUCT_CHAIN_START_OFFSET,
    XX_MACHO_DATA_STRUCT_CHAINED_CHAIN_START,
    XX_MACHO_DATA_STRUCT_TLV_DESCRIPTOR,
    XX_MACHO_DATA_STRUCT_TLV_DESCRIPTOR_64,
    XX_MACHO_DATA_STRUCT_CODE_SIGNATURE_SCATTER,
    XX_MACHO_DATA_STRUCT_SCATTERED_RELOCATION_INFO,
    XX_MACHO_DATA_STRUCT_CODE_SIGNATURE_REQUIREMENTS,
    XX_MACHO_DATA_STRUCT_CODE_SIGNATURE_REQUIREMENT,
    XX_MACHO_DATA_STRUCT_CHAINED_PTR_ARM64E_REBASE,
    XX_MACHO_DATA_STRUCT_CHAINED_PTR_ARM64E_BIND,
    XX_MACHO_DATA_STRUCT_CHAINED_PTR_ARM64E_AUTH_REBASE,
    XX_MACHO_DATA_STRUCT_CHAINED_PTR_ARM64E_AUTH_BIND,
    XX_MACHO_DATA_STRUCT_CHAINED_PTR_ARM64E_BIND24,
    XX_MACHO_DATA_STRUCT_CHAINED_PTR_ARM64E_AUTH_BIND24,
    XX_MACHO_DATA_STRUCT_CHAINED_PTR_64_REBASE,
    XX_MACHO_DATA_STRUCT_CHAINED_PTR_64_BIND,
    XX_MACHO_DATA_STRUCT_CHAINED_PTR_64_KERNEL_CACHE_REBASE,
    XX_MACHO_DATA_STRUCT_CHAINED_PTR_32_REBASE,
    XX_MACHO_DATA_STRUCT_CHAINED_PTR_32_BIND,
    XX_MACHO_DATA_STRUCT_CHAINED_PTR_32_CACHE_REBASE,
    XX_MACHO_DATA_STRUCT_CHAINED_PTR_32_FIRMWARE_REBASE,
    XX_MACHO_DATA_STRUCT_CHAINED_PTR_ARM64E_SHARED_CACHE_REBASE,
    XX_MACHO_DATA_STRUCT_CHAINED_PTR_ARM64E_SHARED_CACHE_AUTH_REBASE,
    XX_MACHO_DATA_STRUCT_CHAINED_PTR_ARM64E_SEGMENTED_REBASE,
    XX_MACHO_DATA_STRUCT_CHAINED_PTR_ARM64E_AUTH_SEGMENTED_REBASE,
    XX_MACHO_DATA_STRUCT_X86_FLOAT_STATE64,
    XX_MACHO_DATA_STRUCT_X86_EXCEPTION_STATE64,
    XX_MACHO_DATA_STRUCT_LINKER_OPTIMIZATION_HINT,
    XX_MACHO_DATA_STRUCT_UNWIND_INFO_HEADER,
    XX_MACHO_DATA_STRUCT_UNWIND_INFO_ENCODING,
    XX_MACHO_DATA_STRUCT_UNWIND_INFO_PERSONALITY,
    XX_MACHO_DATA_STRUCT_UNWIND_INFO_INDEX_ENTRY,
    XX_MACHO_DATA_STRUCT_UNWIND_INFO_LSDA_ENTRY,
    XX_MACHO_DATA_STRUCT_UNWIND_INFO_REGULAR_PAGE,
    XX_MACHO_DATA_STRUCT_UNWIND_INFO_REGULAR_ENTRY,
    XX_MACHO_DATA_STRUCT_UNWIND_INFO_COMPRESSED_PAGE,
    XX_MACHO_DATA_STRUCT_UNWIND_INFO_COMPRESSED_ENTRY,
    XX_MACHO_DATA_STRUCT_COMPACT_UNWIND_ENTRY,
    XX_MACHO_DATA_STRUCT_CODE_SIGNATURE_ENTITLEMENTS,
    XX_MACHO_DATA_STRUCT_CODE_SIGNATURE_DER_BLOB,
    XX_MACHO_DATA_STRUCT_CODE_SIGNATURE_CMS,
    XX_MACHO_DATA_STRUCT_LAST = XX_MACHO_DATA_STRUCT_CODE_SIGNATURE_CMS
} xx_macho_data_struct_id_t;

typedef struct xx_macho_segment {
    char name[17];
    uint64_t virtual_address;
    uint64_t virtual_size;
    uint64_t file_offset;
    uint64_t file_size;
    uint32_t maximum_protection;
    uint32_t initial_protection;
    uint32_t section_count;
    uint32_t flags;
} xx_macho_segment;

typedef struct xx_macho {
    Abstractformat format;
    uint32_t magic;
    uint32_t cpu_type;
    uint32_t cpu_subtype;
    uint32_t macho_file_type;
    uint32_t command_count;
    uint32_t commands_size;
    uint32_t flags;
    uint32_t reserved;
    bool is_64;
    bool has_main_entry;
    uint64_t main_entry_offset;
    uint32_t segment_count;
    xx_macho_segment *segments;
} xx_macho;

typedef xx_macho xx_macho_t;
typedef xx_macho XMACHO;

/* BEGIN MACHO CORE API */
/** Fixed Mach-O header decoded without requiring intact load commands or payloads.
 * Magic is normalized to XX_MACHO_MAGIC_32/64; offsets use the reader base. */
typedef struct xx_macho_header_s {
    uint32_t magic, cpu_type, cpu_subtype, file_type, ncmds, sizeofcmds, flags, reserved;
    bool is_64, big_endian;
} xx_macho_header;

/** One tool/version pair in an LC_BUILD_VERSION command. */
typedef struct xx_macho_build_tool_s {
    uint32_t tool, version;
} xx_macho_build_tool;

/** One load command. Offset is relative to the reader base. The union is
 * selected by cmd when typed is true. String pointers belong to the cursor
 * and remain valid until its next advance or release. Unknown commands retain
 * their index, cmd, cmdsize and offset with typed false. */
typedef struct xx_macho_load_command_s {
    uint32_t index, cmd, cmdsize;
    int64_t offset;
    bool typed;
    union {
        /** Segment file offsets are reader-relative bytes; virtual addresses are preferred VM addresses. */
        xx_macho_segment segment;
        /** Dylib name_offset is command-relative bytes; name belongs to the current cursor. */
        struct { const char *name; uint32_t name_offset, timestamp, current_version, compatibility_version; } dylib;
        /** String offset is command-relative bytes; value belongs to the current cursor. */
        struct { const char *value; uint32_t string_offset; } string;
        /** UUID bytes retain their original file order. */
        struct { uint8_t bytes[16]; } uuid;
        /** Build platform, packed versions and tool-pair count; tools use the bounded accessor. */
        struct { uint32_t platform, minos, sdk, ntools; } build_version;
        /** Native packed minimum OS and SDK versions. */
        struct { uint32_t version, sdk; } version_min;
        /** Main entryoff is reader-relative file bytes; stacksize is bytes. */
        struct { uint64_t entryoff, stacksize; } main;
        /** First flavor/count (32-bit words), plus first recognized preferred VM PC; has_entry distinguishes absence. */
        struct { uint32_t flavor, count; bool has_entry; uint64_t entry_address; } thread;
        /** Symbol/string offsets are reader-relative file bytes; nsyms is a count and strsize is bytes. */
        struct { uint32_t symoff, nsyms, stroff, strsize; } symtab;
        /** Native dynamic-symbol indexes/counts; all table offsets are reader-relative file bytes. */
        struct {
            uint32_t ilocalsym, nlocalsym, iextdefsym, nextdefsym, iundefsym, nundefsym;
            uint32_t tocoff, ntoc, modtaboff, nmodtab, extrefsymoff, nextrefsyms;
            uint32_t indirectsymoff, nindirectsyms, extreloff, nextrel, locreloff, nlocrel;
        } dysymtab;
        /** Linkedit dataoff is reader-relative file bytes; datasize is bytes. */
        struct { uint32_t dataoff, datasize; } linkedit;
        /** Encryption cryptoff is reader-relative file bytes; cryptsize is bytes; other fields are native values. */
        struct { uint32_t cryptoff, cryptsize, cryptid, pad; } encryption;
        /** Native packed 64-bit source version. */
        struct { uint64_t version; } source_version;
        /** Dyld stream offsets are reader-relative file bytes; corresponding sizes are bytes. */
        struct {
            uint32_t rebase_off, rebase_size, bind_off, bind_size, weak_bind_off, weak_bind_size;
            uint32_t lazy_bind_off, lazy_bind_size, export_off, export_size;
        } dyld_info;
    } data;
} xx_macho_load_command;

/** Bounded load-command cursor, initially positioned at its first record.
 * total_records is -1 until exhausted. A malformed tail sets failed and clears
 * has_record; complete earlier records may already have been consumed. */
typedef struct xx_macho_load_command_state_s {
    Abstractformat *format;
    xx_macho_load_command current_record;
    bool has_record, failed;
    int64_t current_index, total_records;
    void *internal_state;
    void (*free_internal)(void *);
} xx_macho_load_command_state;

/** One section in file/segment order. header_offset is relative to the reader
 * base; offset and relocation fields retain their on-disk values. All indexes
 * are zero based. Names are terminated; reserved3 is zero for 32-bit sections. */
typedef struct xx_macho_section_s {
    uint32_t index, command_index, segment_index, section_index;
    int64_t header_offset;
    char segname[17], sectname[17];
    uint64_t addr, size;
    uint32_t offset, align, reloff, nreloc, flags, reserved1, reserved2, reserved3;
    bool is_64;
} xx_macho_section;

/** Bounded section cursor over every segment; initial/current/end semantics
 * match xx_macho_load_command_state. No section payload is read. */
typedef struct xx_macho_section_state_s {
    Abstractformat *format;
    xx_macho_section current_record;
    bool has_record, failed;
    int64_t current_index, total_records;
    void *internal_state;
    void (*free_internal)(void *);
} xx_macho_section_state;

/** One raw nlist entry of LC_SYMTAB, stabs, undefined and common ones included.
 * type, section and description keep n_type, n_sect and n_desc as stored; value
 * is n_value. name keeps the leading underscore, belongs to the cursor until its
 * next advance or release, and is empty with has_name false when name_offset
 * lies outside the string table or the text does not end in it. file_offset is
 * relative to the reader base. */
typedef struct xx_macho_symbol_entry_s {
    uint32_t index, name_offset;
    uint64_t file_offset, value;
    uint8_t type, section;
    uint16_t description;
    bool has_name;
    const char *name;
} xx_macho_symbol_entry;

/** Symbol table cursor in file order, whose index is the one the indirect
 * symbol table and external relocations use. Initial/current/end semantics
 * match xx_macho_load_command_state; no symbol table is an empty cursor, one
 * outside the input a failed one. */
typedef struct xx_macho_symbol_entry_state_s {
    Abstractformat *format;
    xx_macho_symbol_entry current_record;
    bool has_record, failed;
    int64_t current_index, total_records;
    void *internal_state;
    void (*free_internal)(void *);
} xx_macho_symbol_entry_state;

/** Read the complete fixed header, with bounded count/size consistency checks.
 * This does not require the declared command table or file tail to be intact. */
XXFC_API bool xx_macho_get_header(Abstractformat *self, xx_macho_header *header, xx_pd_struct *pd);
/** Count complete load commands before the first malformed record. */
XXFC_API uint64_t xx_macho_get_number_of_load_commands(Abstractformat *self, xx_pd_struct *pd);
/** Create and prime a cursor; invalid input returns a failed cursor or NULL. */
XXFC_API xx_macho_load_command_state *xx_macho_create_load_commands_reading(Abstractformat *self, xx_pd_struct *pd);
/** Borrow the current command, or NULL after end/error. */
XXFC_API const xx_macho_load_command *xx_macho_get_current_load_command(Abstractformat *self, xx_macho_load_command_state *state);
/** Advance to the next complete command; false means end or state->failed. */
XXFC_API bool xx_macho_load_command_move_to_next(Abstractformat *self, xx_macho_load_command_state *state, xx_pd_struct *pd);
/** Release a cursor and its borrowed-current strings; NULL is accepted. */
XXFC_API void xx_macho_free_load_commands_reading(Abstractformat *self, xx_macho_load_command_state *state);
/** Decode one bounded LC_BUILD_VERSION tool pair, using the command's offset. */
XXFC_API bool xx_macho_load_command_get_build_tool(Abstractformat *self, const xx_macho_load_command *command, uint32_t index, xx_macho_build_tool *tool, xx_pd_struct *pd);
/** Count complete sections before the first malformed record. */
XXFC_API uint64_t xx_macho_get_number_of_sections(Abstractformat *self, xx_pd_struct *pd);
/** Create and prime a section cursor without requiring intact segment data. */
XXFC_API xx_macho_section_state *xx_macho_create_sections_reading(Abstractformat *self, xx_pd_struct *pd);
/** Borrow the current section, or NULL after end/error. */
XXFC_API const xx_macho_section *xx_macho_get_current_section(Abstractformat *self, xx_macho_section_state *state);
/** Advance to the next complete section; false means end or state->failed. */
XXFC_API bool xx_macho_section_move_to_next(Abstractformat *self, xx_macho_section_state *state, xx_pd_struct *pd);
/** Release a section cursor; NULL is accepted. */
XXFC_API void xx_macho_free_sections_reading(Abstractformat *self, xx_macho_section_state *state);
/** Create and prime a cursor over the first LC_SYMTAB's entries. */
XXFC_API xx_macho_symbol_entry_state *xx_macho_create_symbol_entries_reading(Abstractformat *self, xx_pd_struct *pd);
/** Borrow the current entry, or NULL after end/error. */
XXFC_API const xx_macho_symbol_entry *xx_macho_get_current_symbol_entry(Abstractformat *self, xx_macho_symbol_entry_state *state);
/** Advance to the next entry; false means end or state->failed. */
XXFC_API bool xx_macho_symbol_entry_move_to_next(Abstractformat *self, xx_macho_symbol_entry_state *state, xx_pd_struct *pd);
/** Release a symbol table cursor; NULL is accepted. */
XXFC_API void xx_macho_free_symbol_entries_reading(Abstractformat *self, xx_macho_symbol_entry_state *state);


/* END MACHO CORE API */

/** Semantic exception-region kind decoded from Mach-O compact unwind data. */
typedef enum xx_macho_exception_kind_e {
    XX_MACHO_EXCEPTION_UNSPECIFIED = 0,
    XX_MACHO_EXCEPTION_CATCH,
    XX_MACHO_EXCEPTION_CLEANUP,
    XX_MACHO_EXCEPTION_FILTER
} xx_macho_exception_kind_t;

/** One protected address range and its language/runtime handler. */
typedef struct xx_macho_exception_region_s {
    uint64_t source;
    uint64_t from;
    uint64_t to;
    uint64_t handler;
    uint64_t filter;
    int64_t type_filter;
    xx_macho_exception_kind_t kind;
    bool catch_all;
} xx_macho_exception_region;

/** Streaming state for semantic Mach-O exception regions. */
typedef struct xx_macho_exception_state_s {
    Abstractformat *format;
    xx_macho_exception_region current_region;
    bool has_region;
    int64_t current_index;
    int64_t total_regions;
    void *internal_state;
    void (*free_internal)(void *ptr);
} xx_macho_exception_state;

XXFC_API void xx_macho_init(xx_macho *macho, xx_io_device *device, int64_t base_address);
XXFC_API xx_macho *xx_macho_create(xx_io_device *device, int64_t base_address);
XXFC_API void xx_macho_destroy(xx_macho *macho);
XXFC_API void xx_macho_free(xx_macho *macho);

XXFC_API bool xx_macho_check_is_valid(Abstractformat *format, xx_pd_struct *pd);
XXFC_API bool xx_macho_handle_base_info(Abstractformat *format, xx_pd_struct *pd);
XXFC_API int64_t xx_macho_get_format_size(Abstractformat *format, xx_pd_struct *pd);
XXFC_API bool xx_macho_get_memory_map(Abstractformat *format, xx_memory_map_mode_t mode, xx_memory_map *output, xx_pd_struct *pd);

XXFC_API bool xx_macho_is_64(const xx_macho *macho);
XXFC_API uint32_t xx_macho_get_cpu_type(const xx_macho *macho);
XXFC_API uint32_t xx_macho_get_file_type(const xx_macho *macho);
/* XMACH::_getArch: the CPU-type name, refined by the sub-type for the MC680x0
 * and ARM families ("ARM64E"). Never NULL. */
XXFC_API const char *xx_macho_arch_name(uint32_t cpu_type, uint32_t cpu_subtype);
/* XMACH::typeIdToString: the mach_header filetype ("EXECUTE", "DYLIB"...),
 * "Unknown" for others. */
XXFC_API const char *xx_macho_type_name(uint32_t file_type);
XXFC_API uint32_t xx_macho_get_number_of_segments(const xx_macho *macho);
XXFC_API const xx_macho_segment *xx_macho_get_segment(const xx_macho *macho, uint32_t index);

/** Decode Itanium ABI LSDAs referenced by the compact-unwind LSDA index.
 * Section, index, action-chain, and result counts are bounded; malformed
 * records are skipped without returning partial data from that record. */
XXFC_API uint64_t xx_macho_get_number_of_exception_regions(Abstractformat *self, xx_pd_struct *pd);
XXFC_API xx_macho_exception_state *xx_macho_create_exception_regions_reading(Abstractformat *self, xx_pd_struct *pd);
XXFC_API const xx_macho_exception_region *xx_macho_get_current_exception_region(Abstractformat *self, xx_macho_exception_state *state);
XXFC_API bool xx_macho_exception_region_move_to_next(Abstractformat *self, xx_macho_exception_state *state, xx_pd_struct *pd);
XXFC_API void xx_macho_free_exception_regions_reading(Abstractformat *self, xx_macho_exception_state *state);

static inline Abstractformat *xx_macho_to_format(xx_macho *macho)
{
    return macho ? &macho->format : NULL;
}

static inline const Abstractformat *xx_macho_to_format_const(const xx_macho *macho)
{
    return macho ? &macho->format : NULL;
}

#include "xxfclib/formats/executable/macho/xx_macho_records.h"
#include "xxfclib/formats/executable/macho/xx_macho_inspect.h"

#ifdef __cplusplus
}
#endif

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#ifdef __cplusplus
extern "C" {
#endif
XXFC_API bool xx_macho_fast_detect(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API xx_file_type_t xx_macho_file_type(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API int64_t xx_macho_size(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API Abstractextractor *xx_macho_get_abstract_extractor(void);
XXFC_API Abstractdetector *xx_macho_get_abstract_detector(void);
#ifdef __cplusplus
}
#endif
/* END GENERATED ABSTRACT EXTRACTOR */
#endif /* XXFCLIB_FORMAT_MACHO_H */
