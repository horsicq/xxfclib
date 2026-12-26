/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * Header and symbols of a 32-bit little-endian a.out file with page-aligned
 * text (ZMAGIC), as it also stands inside the programs emxbind makes.
 * Every read is checked against the file and leaves the device's position. */
#ifndef XXFCLIB_AOUT_RECORDS_H
#define XXFCLIB_AOUT_RECORDS_H

#include "xxfclib/io/xx_io.h"

#ifdef __cplusplus
extern "C" {
#endif

#define XX_AOUT_ZMAGIC UINT16_C(0x010b)

/* Symbol types: the bits of XX_AOUT_SYMBOL_TYPE_MASK. */
#define XX_AOUT_SYMBOL_EXTERNAL UINT8_C(0x01)
#define XX_AOUT_SYMBOL_TEXT UINT8_C(0x04)
#define XX_AOUT_SYMBOL_DATA UINT8_C(0x06)
#define XX_AOUT_SYMBOL_BSS UINT8_C(0x08)
#define XX_AOUT_SYMBOL_DEBUG_MASK UINT8_C(0xe0)

typedef struct xx_aout_header_s {
    uint16_t magic;
    uint16_t machine_flags;
    uint32_t text_size, data_size, bss_size;
    uint32_t symbols_size;
    uint32_t entry_point;
    uint32_t text_relocations_size, data_relocations_size;
    int64_t text_offset; /* absolute device offsets */
    int64_t symbols_offset;
    int64_t strings_offset;
    uint32_t symbol_count;
} xx_aout_header;

typedef struct xx_aout_symbol_s {
    char name[256]; /* longer names are cut */
    size_t name_length;
    uint8_t type;
    uint8_t other;
    uint16_t description;
    uint32_t value;
} xx_aout_symbol;

/* Reads the header at header_offset; the text starts at text_offset (0x400
 * behind the header in EMX files). False without ZMAGIC, or when the symbols
 * or the size word of the string table lie outside the file. */
XXFC_API bool xx_aout_read_header(xx_io_device *device, int64_t header_offset, int64_t text_offset, xx_aout_header *header);

/* Symbol `index`, 0-based. A symbol without a name, or whose name does not end
 * in the file, has the name length 0. */
XXFC_API bool xx_aout_read_symbol(xx_io_device *device, const xx_aout_header *header, uint32_t index, xx_aout_symbol *symbol);

#ifdef __cplusplus
}
#endif

#endif /* XXFCLIB_AOUT_RECORDS_H */
