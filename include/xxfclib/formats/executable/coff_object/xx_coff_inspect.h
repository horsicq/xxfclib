/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * Records of COFF and bigobj files: header, sections, relocations and symbols, of
 * objects and of executable images (DJGPP's program behind the go32 stub).
 * xx_coff_object is the extraction view of objects only.
 *
 * Little-endian. Every function reads from the device without moving its
 * position and checks its range against the file; offsets in the file are
 * relative to the base address, as COFF states them. */
#ifndef XXFCLIB_COFF_INSPECT_H
#define XXFCLIB_COFF_INSPECT_H

#include "xxfclib/io/xx_io.h"

#ifdef __cplusplus
extern "C" {
#endif

#define XX_COFF_FLAG_RELOCATIONS_STRIPPED UINT16_C(0x0001)
#define XX_COFF_FLAG_EXECUTABLE UINT16_C(0x0002)
#define XX_COFF_FLAG_32BIT UINT16_C(0x0100)

#define XX_COFF_SECTION_CODE UINT32_C(0x20)
#define XX_COFF_SECTION_DATA UINT32_C(0x40)
#define XX_COFF_SECTION_BSS UINT32_C(0x80)
/* Microsoft's: 65535 relocations or more, the first entry holds the count. */
#define XX_COFF_SECTION_MANY_RELOCATIONS UINT32_C(0x01000000)

typedef struct xx_coff_header_s {
    int64_t base_address; /* of the COFF header in the device */
    uint64_t file_size;   /* bytes from there on */
    uint16_t machine;
    bool bigobj; /* anonymous v2 header and 20-byte symbol records */
    uint32_t section_count;
    uint32_t timestamp;
    uint32_t symbol_table_offset;
    uint32_t symbol_count;
    uint16_t optional_header_size;
    uint16_t flags;
    bool has_aout_header;    /* a 28-byte optional header: the fields below */
    uint16_t aout_magic;     /* 0x10b: ZMAGIC */
    uint16_t aout_version;
    uint32_t text_size, data_size, bss_size;
    uint32_t entry_point;
    uint32_t text_address, data_address;
    uint64_t sections_offset;
    uint64_t strings_offset; /* behind the symbols, 0 without symbols */
    bool symbols_in_file;    /* the whole symbol table is, or there is none; no symbol is read when false */
} xx_coff_header;

typedef struct xx_coff_section_s {
    char name[9]; /* the 8 bytes as stored; "/4" is a string table offset */
    uint32_t physical_address;
    uint32_t virtual_address;
    uint32_t size;
    uint32_t data_offset;
    uint32_t relocations_offset;
    uint32_t line_numbers_offset;
    uint32_t relocation_count; /* the real one; its first entry is that count under MANY_RELOCATIONS */
    uint16_t line_number_count;
    uint32_t flags;
    bool data_in_file;
} xx_coff_section;

typedef struct xx_coff_relocation_s {
    uint32_t address; /* as stored: the section's own address is included */
    uint32_t symbol;  /* index in the symbol table */
    uint16_t type;
} xx_coff_relocation;

typedef struct xx_coff_symbol_s {
    char name[256]; /* For longer names use xx_coff_read_symbol_name. */
    size_t name_length;
    uint32_t value;
    int32_t section; /* 1-based; 0: external or common, -1: absolute, -2: debug */
    uint16_t type;
    uint8_t storage_class;
    uint8_t auxiliary_count; /* records behind this one that are no symbols */
    uint32_t weak_default; /* storage class 105 with an auxiliary record: fallback symbol index */
} xx_coff_symbol;

/* Reads the header. False when it, its optional header or its section table
 * lies outside the file. The machine is not judged. */
XXFC_API bool xx_coff_read_header(xx_io_device *device, int64_t base_address, xx_coff_header *header);

/* Section `index`, 0-based. */
XXFC_API bool xx_coff_read_section(xx_io_device *device, const xx_coff_header *header, uint32_t index, xx_coff_section *section);

/* Relocation `index` of a section, 0-based. */
XXFC_API bool xx_coff_read_relocation(xx_io_device *device, const xx_coff_header *header, const xx_coff_section *section, uint32_t index, xx_coff_relocation *relocation);

/* Symbol table record `index`, 0-based. The caller steps over the auxiliary
 * records. A name outside the string table is read as empty. */
XXFC_API bool xx_coff_read_symbol(xx_io_device *device, const xx_coff_header *header, uint32_t index, xx_coff_symbol *symbol);

/* Read the symbol spelling separately, including names longer than the inline
 * buffer in xx_coff_symbol. On success name is terminated within capacity. */
XXFC_API bool xx_coff_read_symbol_name(xx_io_device *device, const xx_coff_header *header, uint32_t index, char *name, size_t capacity);

#ifdef __cplusplus
}
#endif

#endif /* XXFCLIB_COFF_INSPECT_H */
