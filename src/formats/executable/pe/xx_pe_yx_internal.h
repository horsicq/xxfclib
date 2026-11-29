/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT */
/* Shared internal helpers for the YARA-X-exact PE translation units
 * (xx_pe_yx.c and xx_pe_yx_authenticode.c). Each includer gets its own
 * copy; the functions are tiny and free-standing. */
#ifndef XX_PE_YX_INTERNAL_H
#define XX_PE_YX_INTERNAL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

static inline uint64_t xx_pe_yx_read(const uint8_t *data, size_t offset, unsigned width)
{
    uint64_t value = 0;
    for (unsigned i = 0; i < width; ++i) value |= (uint64_t)data[offset + i] << (8 * i);
    return value;
}

/* Mirrors the reference module's PE test: 'MZ', e_lfanew inside the buffer,
 * and the NT signature at e_lfanew. */
static inline bool xx_pe_yx_is_pe(const uint8_t *data, size_t size)
{
    uint32_t pe_offset;
    const uint8_t *pe;
    if (!data || size < 64 || data[0] != 'M' || data[1] != 'Z') return false;
    pe_offset = (uint32_t)xx_pe_yx_read(data, 60, 4);
    if ((uint64_t)pe_offset > size || size - (size_t)pe_offset < 24) return false;
    pe = data + (size_t)pe_offset;
    return pe[0] == 'P' && pe[1] == 'E' && pe[2] == 0 && pe[3] == 0;
}

enum xx_pe_yx_directory_index {
    XX_PE_YX_DIR_EXPORT = 0,
    XX_PE_YX_DIR_IMPORT = 1,
    XX_PE_YX_DIR_RESOURCE = 2,
    XX_PE_YX_DIR_SECURITY = 4,
    XX_PE_YX_DIR_DELAY_IMPORT = 13
};

typedef struct {
    size_t optional_offset;
    size_t entry_offset;
    bool is_64bit;
} xx_pe_yx_directory_location;

/* Callers have checked the NT signature and COFF header. The reference
 * uses the bytes available in the file, even when the declared optional
 * header size or directory count would exclude this entry. */
static inline bool xx_pe_yx_locate_directory(const uint8_t *data, size_t size, enum xx_pe_yx_directory_index index,
                                            xx_pe_yx_directory_location *location)
{
    size_t optional = (size_t)xx_pe_yx_read(data, 60, 4) + 24;
    size_t available = size - optional;
    size_t relative;
    bool is_64bit;
    if (available < 2) return false;
    is_64bit = xx_pe_yx_read(data, optional, 2) == 0x20b;
    relative = (is_64bit ? 112u : 96u) + (size_t)index * 8;
    if (relative + 8 > available) return false;
    location->optional_offset = optional;
    location->entry_offset = optional + relative;
    location->is_64bit = is_64bit;
    return true;
}

/* Section table location and clamped count (96 sections, file-bounded), as
 * the reference module computes them. */
static inline size_t xx_pe_yx_sections(const uint8_t *data, size_t size, size_t *sections_offset)
{
    size_t pe_offset = (size_t)xx_pe_yx_read(data, 60, 4);
    size_t offset = pe_offset + 24;
    size_t count;
    uint64_t optional_size = xx_pe_yx_read(data, pe_offset + 20, 2);
    if (optional_size > size - offset) return 0;
    offset += (size_t)optional_size;
    count = (size_t)xx_pe_yx_read(data, pe_offset + 6, 2);
    if (count > 96) count = 96;
    if (count > (size - offset) / 40) count = (size - offset) / 40;
    if (sections_offset) *sections_offset = offset;
    return count;
}

/* Reads a 4-byte optional-header field with the reference module's rules: 0
 * when the optional header is truncated, false only when the input is not a
 * PE. The fields used here have the same offset in PE32 and PE32+. */
static inline bool xx_pe_yx_optional_field32(const uint8_t *data, size_t size, unsigned field_offset, uint64_t *value)
{
    size_t pe_offset, optional_offset, offset;
    uint16_t magic = 0;
    bool is_64bit, optional_valid;
    if (!value || !xx_pe_yx_is_pe(data, size)) return false;
    pe_offset = (size_t)xx_pe_yx_read(data, 60, 4);
    optional_offset = pe_offset + 24;
    if (size - optional_offset >= 2) magic = (uint16_t)xx_pe_yx_read(data, optional_offset, 2);
    is_64bit = magic == 0x20b;
    optional_valid = size - optional_offset >= (is_64bit ? 112u : 96u);
    if (!optional_valid) {
        *value = 0;
        return true;
    }
    offset = optional_offset + field_offset;
    if (offset > size || 4u > size - offset) return false;
    *value = xx_pe_yx_read(data, offset, 4);
    return true;
}

#endif /* XX_PE_YX_INTERNAL_H */
