/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */
#ifndef XX_PE_MAPPING_INTERNAL_H
#define XX_PE_MAPPING_INTERNAL_H

#include "xxfclib/formats/xx_format.h"

/* Return the device offset only when the entire RVA range is physically mapped. */
static inline int64_t xx_pe_relative_range_to_offset(const xx_memory_map *map, uint64_t rva, uint64_t size)
{
    uint64_t address;
    if (!map || !size || rva > INT64_MAX || size > INT64_MAX) return -1;
    address = xx_memory_map_relative_address_to_address(map, (int64_t)rva);
    if (address == XX_INVALID_ADDRESS || !xx_memory_map_is_physical_address_range(map, address, (int64_t)size)) return -1;
    return xx_memory_map_relative_address_to_offset(map, (int64_t)rva);
}

/* A physical map may describe bytes beyond the available device. */
static inline int64_t xx_pe_rva_to_file_offset(const xx_memory_map *map, uint64_t rva, uint64_t size, int64_t file_end)
{
    int64_t offset = xx_pe_relative_range_to_offset(map, rva, size);
    if (offset < 0 || offset > file_end || size > (uint64_t)(file_end - offset)) return -1;
    return offset;
}

#endif
