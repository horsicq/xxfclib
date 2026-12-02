/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT */
#ifndef XX_QUERY_DEBUGLINK_H
#define XX_QUERY_DEBUGLINK_H
#include "xx_query_elf_symbols.h"

typedef struct xx_query_debuglink
{
    const char *name;
    uint32_t crc;
} xx_query_debuglink;

XXFC_API int xx_query_elf_debuglink(const xx_query_image *, xx_query_debuglink *);
XXFC_API uint32_t xx_query_debuglink_crc(const void *, size_t);
#endif
