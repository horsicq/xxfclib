/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */
#include "xxfclib/formats/executable/aout/xx_aout_records.h"
#include "xxfclib/data/xx_data.h"
#include "xxfclib/memory/xx_memory.h"

#define AOUT_HEADER_SIZE 32U
#define AOUT_SYMBOL_SIZE 12U

bool xx_aout_read_header(xx_io_device *device, int64_t header_offset, int64_t text_offset, xx_aout_header *header)
{
    uint8_t h[AOUT_HEADER_SIZE];
    uint64_t symbols, strings;
    int64_t total;
    if (!header) return false;
    xx_mem_zero(header, sizeof(*header));
    total = device ? xx_io_total_size(device) : -1;
    if (header_offset < 0 || text_offset < 0 || !xx_io_check(device, header_offset, sizeof(h)) || !xx_io_read_at(device, header_offset, h, sizeof(h))) return false;
    header->magic = xx_data_get_le16(h);
    if (header->magic != XX_AOUT_ZMAGIC) return false;
    header->machine_flags = xx_data_get_le16(h + 2);
    header->text_size = xx_data_get_le32(h + 4);
    header->data_size = xx_data_get_le32(h + 8);
    header->bss_size = xx_data_get_le32(h + 12);
    header->symbols_size = xx_data_get_le32(h + 16);
    header->entry_point = xx_data_get_le32(h + 20);
    header->text_relocations_size = xx_data_get_le32(h + 24);
    header->data_relocations_size = xx_data_get_le32(h + 28);
    if (header->symbols_size % AOUT_SYMBOL_SIZE) return false;
    symbols = (uint64_t)header->text_size + header->data_size + header->text_relocations_size + header->data_relocations_size;
    strings = symbols + header->symbols_size;
    if (text_offset > total || strings + 4U > (uint64_t)(total - text_offset)) return false;
    header->text_offset = text_offset;
    header->symbols_offset = text_offset + (int64_t)symbols;
    header->strings_offset = text_offset + (int64_t)strings;
    header->symbol_count = header->symbols_size / AOUT_SYMBOL_SIZE;
    return true;
}

bool xx_aout_read_symbol(xx_io_device *device, const xx_aout_header *header, uint32_t index, xx_aout_symbol *symbol)
{
    uint8_t s[AOUT_SYMBOL_SIZE];
    uint32_t name;
    int64_t room;
    if (!symbol) return false;
    xx_mem_zero(symbol, sizeof(*symbol));
    if (!device || !header || index >= header->symbol_count || !xx_io_read_at(device, header->symbols_offset + (int64_t)index * AOUT_SYMBOL_SIZE, s, sizeof(s))) return false;
    name = xx_data_get_le32(s);
    symbol->type = s[4];
    symbol->other = s[5];
    symbol->description = xx_data_get_le16(s + 6);
    symbol->value = xx_data_get_le32(s + 8);
    room = xx_io_total_size(device) - header->strings_offset - (int64_t)name;
    if (name < 4U || room <= 0) return true; /* The string table begins with its size. */
    const bool all = room < (int64_t)sizeof(symbol->name);
    if (!all) room = (int64_t)sizeof(symbol->name) - 1;
    if (!xx_io_read_at(device, header->strings_offset + (int64_t)name, symbol->name, (size_t)room)) return false;
    while (symbol->name_length < (size_t)room && symbol->name[symbol->name_length]) ++symbol->name_length;
    if (all && symbol->name_length == (size_t)room) symbol->name_length = 0; /* It runs out of the file. */
    xx_mem_zero(symbol->name + symbol->name_length, sizeof(symbol->name) - symbol->name_length);
    return true;
}
