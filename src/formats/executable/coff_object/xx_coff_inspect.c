/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */
#include "xxfclib/formats/executable/coff_object/xx_coff_inspect.h"
#include "xxfclib/data/xx_data.h"
#include "xxfclib/memory/xx_memory.h"

#define COFF_HEADER_SIZE 20U
#define COFF_AOUT_HEADER_SIZE 28U
#define COFF_SECTION_SIZE 40U
#define COFF_RELOCATION_SIZE 10U
#define COFF_SYMBOL_SIZE 18U
#define BIGOBJ_HEADER_SIZE 56U
#define BIGOBJ_SYMBOL_SIZE 20U

static bool coff_read(xx_io_device *device, const xx_coff_header *header, uint64_t offset, void *bytes, size_t size)
{
    return device && offset <= header->file_size && size <= header->file_size - offset && xx_io_read_at(device, header->base_address + (int64_t)offset, bytes, size);
}

bool xx_coff_read_header(xx_io_device *device, int64_t base_address, xx_coff_header *header)
{
    static const uint8_t bigobj_class[] = {0xc7, 0xa1, 0xba, 0xd1, 0xee, 0xba, 0xa9, 0x4b, 0xaf, 0x20, 0xfa, 0xf6, 0x6a, 0xa4, 0xdc, 0xb8};
    uint8_t h[BIGOBJ_HEADER_SIZE];
    int64_t total;
    if (!header) return false;
    xx_mem_zero(header, sizeof(*header));
    total = device ? xx_io_total_size(device) : -1;
    if (base_address < 0 || total < base_address) return false;
    header->base_address = base_address;
    header->file_size = (uint64_t)(total - base_address);
    if (!coff_read(device, header, 0, h, COFF_HEADER_SIZE)) return false;
    header->machine = xx_data_get_le16(h);
    header->section_count = xx_data_get_le16(h + 2);
    if (!header->machine && header->section_count == 0xffffU) {
        /* Import records and /GL objects have the same two signature words. */
        if (xx_data_get_le16(h + 4) != 2 || !coff_read(device, header, 0, h, sizeof(h)) || xx_mem_compare(h + 12, bigobj_class, sizeof(bigobj_class))) return false;
        header->bigobj = true;
        header->machine = xx_data_get_le16(h + 6);
        header->timestamp = xx_data_get_le32(h + 8);
        header->section_count = xx_data_get_le32(h + 44);
        header->symbol_table_offset = xx_data_get_le32(h + 48);
        header->symbol_count = xx_data_get_le32(h + 52);
        header->sections_offset = BIGOBJ_HEADER_SIZE;
    } else {
        header->timestamp = xx_data_get_le32(h + 4);
        header->symbol_table_offset = xx_data_get_le32(h + 8);
        header->symbol_count = xx_data_get_le32(h + 12);
        header->optional_header_size = xx_data_get_le16(h + 16);
        header->flags = xx_data_get_le16(h + 18);
        header->sections_offset = (uint64_t)COFF_HEADER_SIZE + header->optional_header_size;
    }
    if (header->sections_offset + (uint64_t)header->section_count * COFF_SECTION_SIZE > header->file_size) return false;
    if (header->optional_header_size == COFF_AOUT_HEADER_SIZE) {
        if (!coff_read(device, header, COFF_HEADER_SIZE, h, COFF_AOUT_HEADER_SIZE)) return false;
        header->has_aout_header = true;
        header->aout_magic = xx_data_get_le16(h);
        header->aout_version = xx_data_get_le16(h + 2);
        header->text_size = xx_data_get_le32(h + 4);
        header->data_size = xx_data_get_le32(h + 8);
        header->bss_size = xx_data_get_le32(h + 12);
        header->entry_point = xx_data_get_le32(h + 16);
        header->text_address = xx_data_get_le32(h + 20);
        header->data_address = xx_data_get_le32(h + 24);
    }
    if (header->symbol_table_offset && header->symbol_count) {
        header->strings_offset = (uint64_t)header->symbol_table_offset + (uint64_t)header->symbol_count * (header->bigobj ? BIGOBJ_SYMBOL_SIZE : COFF_SYMBOL_SIZE);
        header->symbols_in_file = header->strings_offset <= header->file_size;
    } else {
        header->symbol_count = 0;
        header->symbols_in_file = true;
    }
    return true;
}

bool xx_coff_read_section(xx_io_device *device, const xx_coff_header *header, uint32_t index, xx_coff_section *section)
{
    uint8_t s[COFF_SECTION_SIZE];
    if (!section) return false;
    xx_mem_zero(section, sizeof(*section));
    if (!header || index >= header->section_count || !coff_read(device, header, header->sections_offset + (uint64_t)index * COFF_SECTION_SIZE, s, sizeof(s))) return false;
    xx_mem_copy(section->name, s, 8);
    section->physical_address = xx_data_get_le32(s + 8);
    section->virtual_address = xx_data_get_le32(s + 12);
    section->size = xx_data_get_le32(s + 16);
    section->data_offset = xx_data_get_le32(s + 20);
    section->relocations_offset = xx_data_get_le32(s + 24);
    section->line_numbers_offset = xx_data_get_le32(s + 28);
    section->relocation_count = xx_data_get_le16(s + 32);
    section->line_number_count = xx_data_get_le16(s + 34);
    section->flags = xx_data_get_le32(s + 36);
    if ((section->flags & XX_COFF_SECTION_MANY_RELOCATIONS) && section->relocation_count == 0xffffU) {
        uint8_t first[COFF_RELOCATION_SIZE];
        if (coff_read(device, header, section->relocations_offset, first, sizeof(first))) section->relocation_count = xx_data_get_le32(first);
    }
    section->data_in_file = !(section->flags & XX_COFF_SECTION_BSS) && (uint64_t)section->data_offset + section->size <= header->file_size;
    return true;
}

bool xx_coff_read_relocation(xx_io_device *device, const xx_coff_header *header, const xx_coff_section *section, uint32_t index, xx_coff_relocation *relocation)
{
    uint8_t r[COFF_RELOCATION_SIZE];
    if (!relocation) return false;
    xx_mem_zero(relocation, sizeof(*relocation));
    if (!header || !section || index >= section->relocation_count || !coff_read(device, header, (uint64_t)section->relocations_offset + (uint64_t)index * COFF_RELOCATION_SIZE, r, sizeof(r)))
        return false;
    relocation->address = xx_data_get_le32(r);
    relocation->symbol = xx_data_get_le32(r + 4);
    relocation->type = xx_data_get_le16(r + 8);
    return true;
}

static bool coff_symbol_name(xx_io_device *device, const xx_coff_header *header, const uint8_t *s, char *name, size_t capacity)
{
    size_t count = capacity - 1;
    if (xx_data_get_le32(s)) {
        if (count > 8) count = 8;
        xx_mem_copy(name, s, count);
    } else {
        const uint64_t at = header->strings_offset + xx_data_get_le32(s + 4);
        const uint64_t room = at < header->file_size ? header->file_size - at : 0;
        if (count > room) count = (size_t)room;
        if (count && !coff_read(device, header, at, name, count)) return false;
    }
    name[count] = 0;
    return true;
}

bool xx_coff_read_symbol_name(xx_io_device *device, const xx_coff_header *header, uint32_t index, char *name, size_t capacity)
{
    uint8_t s[8];
    const unsigned size = header && header->bigobj ? BIGOBJ_SYMBOL_SIZE : COFF_SYMBOL_SIZE;
    if (!name || !capacity || !header || !header->symbols_in_file || index >= header->symbol_count) return false;
    return coff_read(device, header, header->symbol_table_offset + (uint64_t)index * size, s, sizeof(s)) &&
           coff_symbol_name(device, header, s, name, capacity);
}

bool xx_coff_read_symbol(xx_io_device *device, const xx_coff_header *header, uint32_t index, xx_coff_symbol *symbol)
{
    uint8_t s[BIGOBJ_SYMBOL_SIZE];
    const unsigned size = header && header->bigobj ? BIGOBJ_SYMBOL_SIZE : COFF_SYMBOL_SIZE;
    if (!symbol) return false;
    xx_mem_zero(symbol, sizeof(*symbol));
    if (!header || !header->symbols_in_file || index >= header->symbol_count || !coff_read(device, header, header->symbol_table_offset + (uint64_t)index * size, s, size)) return false;
    if (!coff_symbol_name(device, header, s, symbol->name, sizeof(symbol->name))) return false;
    while (symbol->name[symbol->name_length]) ++symbol->name_length;
    xx_mem_zero(symbol->name + symbol->name_length, sizeof(symbol->name) - symbol->name_length);
    symbol->value = xx_data_get_le32(s + 8);
    symbol->section = header->bigobj ? (int32_t)xx_data_get_le32(s + 12) : (int16_t)xx_data_get_le16(s + 12);
    symbol->type = xx_data_get_le16(s + size - 4);
    symbol->storage_class = s[size - 2];
    symbol->auxiliary_count = s[size - 1];
    if (symbol->storage_class == 105 && symbol->auxiliary_count) {
        if (index + 1 >= header->symbol_count || !coff_read(device, header, header->symbol_table_offset + (uint64_t)(index + 1) * size, s, 4)) return false;
        symbol->weak_default = xx_data_get_le32(s);
    }
    return true;
}
