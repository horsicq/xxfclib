/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT */
#ifndef XXFCLIB_ELF_NOTES_H
#define XXFCLIB_ELF_NOTES_H

/** @file
 * Bounded, lazy ELF note inspection. Every function taking an ELF reader
 * requires a successful xx_elf_handle_base_info() call on that reader first.
 * Offsets are relative to the reader's ELF base. Readers and their devices are
 * borrowed and must outlive cursors and any later reads through saved ranges.
 * Cursor current-record pointers remain valid only until the cursor moves or
 * is freed; copied records retain raw ranges rather than owning payload bytes.
 */

#include "xxfclib/xxfc_defs.h"
#include "xxfclib/data/xx_pd.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct xx_elf;

#define XX_ELF_NOTE_ALL_TABLES UINT64_MAX
#define XX_ELF_NOTE_RECORD_LIMIT UINT64_C(1048576)
#define XX_ELF_NOTE_GNU_ABI_TAG UINT32_C(1)
#define XX_ELF_NOTE_GNU_BUILD_ID UINT32_C(3)
#define XX_ELF_NOTE_GNU_GOLD_VERSION UINT32_C(4)
#define XX_ELF_NOTE_GNU_PROPERTY UINT32_C(5)
#define XX_ELF_NOTE_CORE_PRSTATUS UINT32_C(1)
#define XX_ELF_NOTE_CORE_FPREGSET UINT32_C(2)
#define XX_ELF_NOTE_CORE_PRPSINFO UINT32_C(3)
#define XX_ELF_NOTE_CORE_AUXV UINT32_C(6)
#define XX_ELF_NOTE_CORE_FILE UINT32_C(0x46494c45)

/** Select program or section note tables, or the preferred nonduplicate view. */
typedef enum xx_elf_note_source_e {
    XX_ELF_NOTE_SOURCE_AUTO = 0, /* Program notes followed by unique sections. */
    XX_ELF_NOTE_SOURCE_PROGRAM = 1,
    XX_ELF_NOTE_SOURCE_SECTION = 2
} xx_elf_note_source;

/** Table selection and optional override for the table-relative alignment. */
typedef struct xx_elf_note_options {
    xx_elf_note_source source;
    uint64_t table_index; /* Header index, or XX_ELF_NOTE_ALL_TABLES. */
    uint32_t alignment; /* 0: header alignment == 8 ? 8 : 4; otherwise 4 or 8. */
} xx_elf_note_options;

/** One note's complete raw ranges and a bounded owner preview. */
typedef struct xx_elf_note {
    xx_elf_note_source source;
    uint64_t table_index;
    uint64_t index; /* Zero-based ordinal; UINT64_MAX after direct offset lookup. */
    uint64_t offset;
    uint64_t size; /* Header, owner, descriptor, and alignment padding. */
    uint64_t name_offset;
    uint32_t name_size; /* Complete owner range, including any NUL. */
    uint64_t descriptor_offset;
    uint32_t descriptor_size;
    uint32_t type;
    uint32_t alignment;
    char owner[64]; /* Bounded, always NUL-terminated display preview. */
    bool owner_truncated;
} xx_elf_note;

/** Lazy note walker borrowing an already parsed ELF reader. */
typedef struct xx_elf_note_cursor xx_elf_note_cursor;

/** Call xx_elf_handle_base_info() first. All offsets are relative to the ELF reader base. The reader and device must
 * outlive every cursor. Cursors allocate only their current metadata record,
 * preserve the device position, and start on the first record. A valid empty
 * cursor has current() == NULL. A malformed record invalidates its cursor;
 * normal end leaves it valid. Traversal is capped at 1048576 records/headers.
 * AUTO with ALL_TABLES visits program notes then section notes, skipping whole
 * table ranges contained in a preferred/earlier note table. Partly overlapping
 * tables remain separate views. With one table index AUTO retains the preferred
 * PT_NOTE, else PT_GNU_PROPERTY, else SHT_NOTE source; explicit sources avoid
 * this ambiguity and do not deduplicate.
 * Alignment is measured relative to the beginning of each note table. */
XXFC_API xx_elf_note_cursor *xx_elf_note_cursor_create(const struct xx_elf *elf, const xx_elf_note_options *options, xx_pd_struct *pd);
/** Return AUTO source, all tables, and header-selected alignment. */
XXFC_API xx_elf_note_options xx_elf_note_options_default(void);
/** Borrow the current note until the cursor moves or is freed; NULL at end. */
XXFC_API const xx_elf_note *xx_elf_note_cursor_current(const xx_elf_note_cursor *cursor);
/** Advance once; false means end, corruption, or cancellation. */
XXFC_API bool xx_elf_note_cursor_move_next(xx_elf_note_cursor *cursor, xx_pd_struct *pd);
/** Distinguish normal exhaustion from an invalidated traversal. */
XXFC_API bool xx_elf_note_cursor_valid(const xx_elf_note_cursor *cursor);
/** Release cursor metadata; the borrowed reader remains owned by the caller. */
XXFC_API void xx_elf_note_cursor_free(xx_elf_note_cursor *cursor);
/** Count selected notes; returns zero on failure and records the error in pd. */
XXFC_API uint64_t xx_elf_note_count(const struct xx_elf *elf, const xx_elf_note_options *options, xx_pd_struct *pd);
/** Copy a note by ordinal in one table; scans at most the traversal limit. */
XXFC_API bool xx_elf_note_at(const struct xx_elf *elf, xx_elf_note_source source, uint64_t table_index, uint64_t note_index, xx_elf_note *result,
                           xx_pd_struct *pd);
/** Read a known header offset in one explicit PROGRAM/SECTION table in constant
 * work. Offset must be aligned relative to its table. The ordinal is UINT64_MAX;
 * callers obtain header offsets from note enumeration, rather than raw search. */
XXFC_API bool xx_elf_note_from_offset(const struct xx_elf *elf, xx_elf_note_source source, uint64_t table_index, uint64_t note_offset, xx_elf_note *result,
                                    xx_pd_struct *pd);
/** Read a bounded descriptor subrange after rechecking the public record spans
 * against its raw header and table; forged ranges are rejected. No allocation. */
XXFC_API bool xx_elf_note_read_descriptor(const struct xx_elf *elf, const xx_elf_note *note, uint64_t relative, void *output, size_t size, xx_pd_struct *pd);

/** A bounded raw payload range with ELF-relative offset. */
typedef struct xx_elf_note_blob {
    uint64_t offset;
    uint64_t size;
} xx_elf_note_blob;

/** GNU ABI tag operating system number and three version components. */
typedef struct xx_elf_note_gnu_abi {
    uint32_t os;
    uint32_t major;
    uint32_t minor;
    uint32_t subminor;
} xx_elf_note_gnu_abi;

/** Full NUL-terminated string range and a bounded, terminated preview. */
typedef struct xx_elf_note_string {
    char text[256];
    bool truncated;
    uint64_t offset;
    uint64_t size; /* Bytes before terminating NUL, excluding NUL. */
} xx_elf_note_string;

/** Decode an exactly sized GNU ABI tag; mismatched owner/type returns false. */
XXFC_API bool xx_elf_note_decode_gnu_abi(const struct xx_elf *elf, const xx_elf_note *note, xx_elf_note_gnu_abi *result, xx_pd_struct *pd);
/** Return the nonempty build-id range, without allocating its bytes. */
XXFC_API bool xx_elf_note_decode_gnu_build_id(const struct xx_elf *elf, const xx_elf_note *note, xx_elf_note_blob *result, xx_pd_struct *pd);
/** Decode a bounded GNU gold version string; missing NUL returns false. */
XXFC_API bool xx_elf_note_decode_gnu_gold(const struct xx_elf *elf, const xx_elf_note *note, xx_elf_note_string *result, xx_pd_struct *pd);

/** One GNU property, preserving unknown types and complete raw data ranges. */
typedef struct xx_elf_note_property {
    uint64_t index;
    uint64_t offset;
    uint32_t type;
    const char *name; /* Static name, "Unknown" for unrecognized values. */
    uint64_t data_offset;
    uint32_t data_size;
    uint64_t value; /* ELF-endian u32/u64 when has_value is true. */
    bool has_value;
} xx_elf_note_property;

/** Lazy GNU property walker using ELF32/ELF64 item alignment. */
typedef struct xx_elf_note_property_cursor xx_elf_note_property_cursor;
/** Create a cursor for a GNU property note, already on its first item. */
XXFC_API xx_elf_note_property_cursor *xx_elf_note_property_cursor_create(const struct xx_elf *elf, const xx_elf_note *note, xx_pd_struct *pd);
/** Borrow the current GNU property; NULL at end or after failure. */
XXFC_API const xx_elf_note_property *xx_elf_note_property_cursor_current(const xx_elf_note_property_cursor *cursor);
/** Advance one property, rejecting data or padding outside the descriptor. */
XXFC_API bool xx_elf_note_property_cursor_move_next(xx_elf_note_property_cursor *cursor, xx_pd_struct *pd);
/** Return whether this property walk has remained valid. */
XXFC_API bool xx_elf_note_property_cursor_valid(const xx_elf_note_property_cursor *cursor);
/** Release a property cursor without freeing its borrowed reader. */
XXFC_API void xx_elf_note_property_cursor_free(xx_elf_note_property_cursor *cursor);

/* Linux CORE layouts are intentionally limited to ELF32/EM_386 and
 * ELF64/EM_X86_64. Other architectures remain available as raw notes. */
/** Process identifiers, signal fields, and bounded general-register slice. */
typedef struct xx_elf_note_core_prstatus {
    uint32_t signal;
    uint16_t current_signal;
    uint32_t pid;
    uint32_t ppid;
    uint32_t pgrp;
    uint32_t sid;
    uint64_t registers_offset;
    uint64_t registers_size;
} xx_elf_note_core_prstatus;

/** Linux process information with bounded filename and argument previews. */
typedef struct xx_elf_note_core_prpsinfo {
    uint8_t state;
    char state_name;
    uint8_t zombie;
    int8_t nice;
    uint64_t flags;
    uint32_t uid;
    uint32_t gid;
    uint32_t pid;
    uint32_t ppid;
    uint32_t pgrp;
    uint32_t sid;
    char name[17];
    char arguments[81];
} xx_elf_note_core_prpsinfo;

/** Decode a known Linux i386/x86-64 PRSTATUS layout; unsupported stays raw. */
XXFC_API bool xx_elf_note_decode_core_prstatus(const struct xx_elf *elf, const xx_elf_note *note, xx_elf_note_core_prstatus *result, xx_pd_struct *pd);
/** Decode a known Linux i386/x86-64 PRPSINFO layout; unsupported stays raw. */
XXFC_API bool xx_elf_note_decode_core_prpsinfo(const struct xx_elf *elf, const xx_elf_note *note, xx_elf_note_core_prpsinfo *result, xx_pd_struct *pd);

/** One NT_FILE mapping triple and its corresponding NUL-delimited pathname. */
typedef struct xx_elf_note_file_entry {
    uint64_t index;
    uint64_t offset; /* File mapping triple. */
    uint64_t start;
    uint64_t end;
    uint64_t file_offset_pages;
    uint64_t file_offset; /* Valid when file_offset_valid is true. */
    bool file_offset_valid;
    uint64_t name_offset;
    uint64_t name_size; /* Excludes terminating NUL. */
    char name[256];
    bool name_truncated;
} xx_elf_note_file_entry;

/** Lazy NT_FILE mapping walker; owns no pathname or payload arrays. */
typedef struct xx_elf_note_file_cursor xx_elf_note_file_cursor;
/** NT_FILE and AUXV use the ELF class word size and byte order. NT_FILE
 * pathnames are bounded by the descriptor; missing NUL invalidates the cursor.
 * Total pathname scanning is limited to 1048576 bytes per NT_FILE cursor. */
XXFC_API xx_elf_note_file_cursor *xx_elf_note_file_cursor_create(const struct xx_elf *elf, const xx_elf_note *note, xx_pd_struct *pd);
/** Return the declared, range-checked mapping count. */
XXFC_API uint64_t xx_elf_note_file_cursor_count(const xx_elf_note_file_cursor *cursor);
/** Return the NT_FILE page size used by file_offset_pages. */
XXFC_API uint64_t xx_elf_note_file_cursor_page_size(const xx_elf_note_file_cursor *cursor);
/** Borrow the current mapping; NULL at end or after failure. */
XXFC_API const xx_elf_note_file_entry *xx_elf_note_file_cursor_current(const xx_elf_note_file_cursor *cursor);
/** Advance one mapping and pathname, checking the descriptor and scan budget. */
XXFC_API bool xx_elf_note_file_cursor_move_next(xx_elf_note_file_cursor *cursor, xx_pd_struct *pd);
/** Return whether this mapping walk has remained valid. */
XXFC_API bool xx_elf_note_file_cursor_valid(const xx_elf_note_file_cursor *cursor);
/** Release a mapping cursor without freeing its borrowed reader. */
XXFC_API void xx_elf_note_file_cursor_free(xx_elf_note_file_cursor *cursor);

/** One native-word auxiliary-vector type/value pair. */
typedef struct xx_elf_note_auxv_entry {
    uint64_t index;
    uint64_t offset;
    uint64_t type;
    uint64_t value;
} xx_elf_note_auxv_entry;

/** Lazy auxiliary-vector walker ending after the first AT_NULL pair. */
typedef struct xx_elf_note_auxv_cursor xx_elf_note_auxv_cursor;
/** AT_NULL is returned once and terminates the cursor. A descriptor without a
 * complete AT_NULL pair, or with a partial trailing pair, is malformed. */
XXFC_API xx_elf_note_auxv_cursor *xx_elf_note_auxv_cursor_create(const struct xx_elf *elf, const xx_elf_note *note, xx_pd_struct *pd);
/** Borrow the current pair, including AT_NULL once; NULL at end. */
XXFC_API const xx_elf_note_auxv_entry *xx_elf_note_auxv_cursor_current(const xx_elf_note_auxv_cursor *cursor);
/** Advance one complete pair; missing AT_NULL invalidates the cursor. */
XXFC_API bool xx_elf_note_auxv_cursor_move_next(xx_elf_note_auxv_cursor *cursor, xx_pd_struct *pd);
/** Return whether this auxiliary-vector walk has remained valid. */
XXFC_API bool xx_elf_note_auxv_cursor_valid(const xx_elf_note_auxv_cursor *cursor);
/** Release an auxiliary-vector cursor without freeing its borrowed reader. */
XXFC_API void xx_elf_note_auxv_cursor_free(xx_elf_note_auxv_cursor *cursor);

#ifdef __cplusplus
}
#endif
#endif /* XXFCLIB_ELF_NOTES_H */
