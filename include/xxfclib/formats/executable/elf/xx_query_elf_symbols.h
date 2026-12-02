/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT */
#ifndef XX_QUERY_ELF_SYMBOLS_H
#define XX_QUERY_ELF_SYMBOLS_H
#include "xxfclib/xxfc_defs.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Nonowning, bounded format views. 0 success, 1 unrelated, -1 malformed,
 * -2 budget exhausted, positive callback status is propagated. */
typedef struct xx_query_image
{
    const uint8_t *data;
    size_t size;
    uint64_t base;
    uint64_t image_size;
    uint64_t section_offset;
    uint64_t section_count;
    uint64_t names_index;
    uint32_t machine;
    uint32_t file_type;
    uint16_t section_stride;
    uint8_t address_size;
    bool big_endian;
} xx_query_image;

typedef struct xx_query_section
{
    const char *name;
    uint64_t address;
    uint64_t size;
    uint64_t offset;
    uint64_t flags;
    uint64_t entry_size;
    uint64_t link;
    uint32_t type;
} xx_query_section;

typedef struct xx_query_symbol
{
    const char *name;
    uint64_t value;
    uint64_t size;
    uint64_t section_start;
    uint64_t section_end;
    uint64_t index;
    uint32_t section;
    uint8_t type;
    uint8_t binding;
    bool dynamic;
    bool absolute;
} xx_query_symbol;

typedef int (*xx_query_symbol_fn)(void *, const xx_query_symbol *);
XXFC_API uint64_t xx_query_read_uint(const uint8_t *, unsigned, bool);
XXFC_API bool xx_query_span(size_t, uint64_t, uint64_t);
XXFC_API int xx_query_elf_open(const void *, size_t, xx_query_image *);
XXFC_API int xx_query_elf_section(const xx_query_image *, uint64_t, xx_query_section *);
XXFC_API int xx_query_elf_symbols(const xx_query_image *, size_t, xx_query_symbol_fn, void *);
XXFC_API int xx_query_coff_open(const void *, size_t, xx_query_image *);
XXFC_API int xx_query_coff_symbols(const xx_query_image *, size_t, xx_query_symbol_fn, void *);
#endif
