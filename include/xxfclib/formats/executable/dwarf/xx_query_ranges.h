/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT */
#ifndef XX_QUERY_RANGES_H
#define XX_QUERY_RANGES_H
#include "xxfclib/formats/executable/elf/xx_query_elf_symbols.h"
typedef bool (*xx_query_address_fn)(void *, uint64_t, uint64_t *);

typedef struct xx_query_ranges
{
    const uint8_t *data;
    size_t size;
    size_t position;
    size_t end;
    uint64_t base;
    uint8_t address_size;
    bool big_endian;
    bool legacy;
    bool finished;
    xx_query_address_fn address;
    void *user;
} xx_query_ranges;

/* A list offset or index is resolved within its own contribution. End-of-list
 * is 1; each returned range is 0; malformed/unresolved input is -1. */
XXFC_API int xx_query_rnglist_offset(const void *, size_t, bool, uint64_t, uint64_t, uint64_t *);
XXFC_API int xx_query_ranges_init(xx_query_ranges *, const void *, size_t, bool, bool, uint8_t, uint64_t, uint64_t, xx_query_address_fn,
                                  void *);
XXFC_API int xx_query_ranges_next(xx_query_ranges *, uint64_t *, uint64_t *);
#endif
