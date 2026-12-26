/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * Decoded records of LE and LX files: fixups, entry points and names, and the
 * place of a linear program behind a bound DOS extender.
 *
 * Like the raw layout accessors of xx_le.h these read from the reader's
 * device, need no successful parse, never move the device position and check
 * every range against the file. Positions are relative to the reader's base. */
#ifndef XXFCLIB_LINEAR_RECORDS_H
#define XXFCLIB_LINEAR_RECORDS_H

#include "xxfclib/formats/executable/le/xx_le.h"

#ifdef __cplusplus
extern "C" {
#endif

/* What a fixup writes: the low four bits of its source byte. */
typedef enum xx_linear_fixup_source_e {
    XX_LINEAR_FIXUP_SOURCE_BYTE = 0,
    XX_LINEAR_FIXUP_SOURCE_SELECTOR = 2,
    XX_LINEAR_FIXUP_SOURCE_POINTER16 = 3, /* 16:16 */
    XX_LINEAR_FIXUP_SOURCE_OFFSET16 = 5,
    XX_LINEAR_FIXUP_SOURCE_POINTER32 = 6, /* 16:32 */
    XX_LINEAR_FIXUP_SOURCE_OFFSET32 = 7,
    XX_LINEAR_FIXUP_SOURCE_RELATIVE32 = 8 /* from the end of the field */
} xx_linear_fixup_source_t;

/* What it refers to: the low two bits of its flags. */
typedef enum xx_linear_fixup_target_e {
    XX_LINEAR_FIXUP_TARGET_INTERNAL = 0,        /* index: object, target: offset in it (none for a selector) */
    XX_LINEAR_FIXUP_TARGET_IMPORT_ORDINAL = 1,  /* index: module, target: ordinal */
    XX_LINEAR_FIXUP_TARGET_IMPORT_NAME = 2,     /* index: module, target: offset in the procedure name table */
    XX_LINEAR_FIXUP_TARGET_ENTRY = 3            /* index: ordinal in this module's entry table */
} xx_linear_fixup_target_t;

/* One record of the fixup record table. */
typedef struct xx_linear_fixup_s {
    uint64_t position;    /* of the record, from the base */
    uint32_t record_size; /* with its source list */
    uint8_t raw_source;   /* the source byte as stored */
    uint8_t raw_flags;    /* the target flags as stored */
    xx_linear_fixup_source_t source_type;
    xx_linear_fixup_target_t target_type;
    uint32_t source_size; /* bytes written at each source */
    bool alias;           /* 0x10: the selector is a 16:16 alias */
    bool chained;         /* flag 0x08: the 32-bit field links to the next source */
    uint32_t index;       /* 1-based object, module or ordinal, see the target type */
    uint32_t target;
    uint32_t addend;      /* 0 without the additive flag */
    uint32_t source_count;
    int16_t source_offset;      /* in the page, when there is no list */
    uint64_t sources_position;  /* of the source list, 0 when there is none */
} xx_linear_fixup;

/* Reads the record at *position, which must end before `end` (both from the
 * base), and moves *position behind it. False, with *position unchanged, for
 * a truncated record or an undefined source type. The indexes are not checked
 * against their tables. */
XXFC_API bool xx_linear_read_fixup(const xx_linear_executable *linear, uint64_t *position, uint64_t end, xx_linear_fixup *fixup);

/* The place of source `index` (0-based) in the page. It is negative where the
 * field begins in the page before. */
XXFC_API bool xx_linear_get_fixup_source(const xx_linear_executable *linear, const xx_linear_fixup *fixup, uint32_t index, int16_t *offset);

/* Bundle types of the entry table. */
typedef enum xx_linear_entry_type_e {
    XX_LINEAR_ENTRY_TYPE_UNUSED = 0,
    XX_LINEAR_ENTRY_TYPE_16 = 1,
    XX_LINEAR_ENTRY_TYPE_CALL_GATE = 2,
    XX_LINEAR_ENTRY_TYPE_32 = 3,
    XX_LINEAR_ENTRY_TYPE_FORWARDER = 4
} xx_linear_entry_type_t;

/* One entry point. */
typedef struct xx_linear_entry_s {
    uint32_t ordinal;
    xx_linear_entry_type_t type;
    uint32_t object;    /* 1-based, as stored; reserved for a forwarder */
    uint8_t flags;      /* 0x01: exported, 0x02: shared data, forwarder 0x01: by ordinal */
    uint32_t offset;    /* in the object; forwarder: ordinal or procedure name offset */
    uint16_t call_gate; /* call gate selector */
    uint16_t module;    /* forwarder: import module ordinal */
} xx_linear_entry;

/* Where a walk of the entry table stands. */
typedef struct xx_linear_entry_cursor_s {
    uint64_t position;
    uint32_t ordinal;
    uint32_t object;
    uint8_t type;
    uint8_t left;
    bool complete; /* the table's end mark was reached */
} xx_linear_entry_cursor;

/* Starts a walk; false when the file has no entry table. */
XXFC_API bool xx_linear_first_entry(const xx_linear_executable *linear, xx_linear_entry_cursor *cursor);

/* The next used entry, in the order of the ordinals; unused ones are skipped.
 * False at the end (cursor->complete) and at damaged data. */
XXFC_API bool xx_linear_next_entry(const xx_linear_executable *linear, xx_linear_entry_cursor *cursor, xx_linear_entry *entry);

/* A length byte and that many characters: the import module, import procedure,
 * resident and nonresident name tables. */
typedef struct xx_linear_name_s {
    uint8_t length;
    char text[256]; /* zero-terminated; a stored zero byte is kept */
} xx_linear_name;

/* Reads the name at *position, which must end before `end`, and moves
 * *position behind it. An empty name is read too (length 0): it ends the
 * resident and nonresident tables. */
XXFC_API bool xx_linear_read_name(const xx_linear_executable *linear, uint64_t *position, uint64_t end, xx_linear_name *name);

/* The same with the ordinal that follows it in the resident and nonresident
 * tables. Ordinal 0 is the module's own name or description. False at the
 * empty name that ends the table. */
XXFC_API bool xx_linear_read_exported_name(const xx_linear_executable *linear, uint64_t *position, uint64_t end, xx_linear_name *name, uint16_t *ordinal);

/* Finds the linear program in a file: at the base address, behind its own
 * MS-DOS stub, or behind a bound extender, whose MS-DOS images and DOS/4G "BW"
 * modules each state where the next one starts. *start is where the program's
 * own file begins (its stub, when it has one): a base address for xx_le_init
 * or xx_lx_init. *signature is XX_LE_SIGNATURE or XX_LX_SIGNATURE. */
XXFC_API bool xx_linear_find_program(xx_io_device *device, int64_t base_address, int64_t *start, uint16_t *signature);

#ifdef __cplusplus
}
#endif

#endif /* XXFCLIB_LINEAR_RECORDS_H */
