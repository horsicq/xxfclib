/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT */
#ifndef XX_QUERY_MACHO_SYMBOLS_H
#define XX_QUERY_MACHO_SYMBOLS_H
#include "xxfclib/formats/executable/elf/xx_query_elf_symbols.h"
XXFC_API int xx_query_macho_open(const void *, size_t, uint32_t, xx_query_image *);
XXFC_API int xx_query_macho_symbols(const xx_query_image *, size_t, xx_query_symbol_fn, void *);
#endif
