/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

#include "xxfclib/formats/executable/pe/xx_pe_records.h"
#include "xxfclib/data/xx_data.h"
#include "xxfclib/rt/xx_rt.h"

#define PE_MACHINE_I386 0x014cu
#define PE_MACHINE_ARMNT 0x01c4u
#define PE_MACHINE_ARM64 0xaa64u

/* The file offset of a range one section backs wholly, -1 for any other. */
static int64_t records_offset(const xx_pe_inspection *pe, xx_io_device *device, uint64_t rva, uint64_t size)
{
    const int64_t file_size = xx_io_total_size(device);
    int i;
    if (size == 0 || file_size <= 0) return -1;
    for (i = 0; i < pe->nSectionCount; ++i) {
        const xx_pe_inspect_section *section = pe->pSections + i;
        uint64_t relative;
        if (rva < section->nVirtualAddress || section->nMappedSize <= 0 || section->nMappedOffset < 0) continue;
        relative = rva - section->nVirtualAddress;
        if (relative >= (uint64_t)section->nMappedSize || size > (uint64_t)section->nMappedSize - relative) continue;
        if ((uint64_t)section->nMappedOffset + relative + size > (uint64_t)file_size) return -1;
        return section->nMappedOffset + (int64_t)relative;
    }
    return -1;
}

static int records_usable(const xx_pe_inspection *pe, xx_io_device *device, unsigned directory)
{
    return pe != NULL && device != NULL && pe->bValid && pe->nSectionCount > 0 && pe->pSections != NULL && directory < 16 && pe->nNumberOfRvaAndSizes > directory &&
           pe->pDirRVA[directory] != 0;
}

static uint64_t config_field(const unsigned char *bytes, uint32_t size, uint32_t at, uint32_t width)
{
    if (at > size || width > size - at) return 0;
    return width == 8 ? xx_data_get_le64(bytes + at) : xx_data_get_le32(bytes + at);
}

int xx_pe_inspect_load_config(const xx_pe_inspection *pe, xx_io_device *device, xx_pe_load_config *config)
{
    unsigned char bytes[148];
    uint32_t size;
    int64_t offset;
    if (config == NULL) return 0;
    xx_rt_memset(config, 0, sizeof(*config));
    if (!records_usable(pe, device, XX_PE_INSPECT_DIR_LOADCONFIG)) return 0;
    offset = records_offset(pe, device, pe->pDirRVA[XX_PE_INSPECT_DIR_LOADCONFIG], 4);
    if (offset < 0 || !xx_io_read_at(device, offset, bytes, 4)) return 0;
    size = xx_data_get_le32(bytes);
    /* Old linkers leave the size 0; the directory entry then states it. */
    if (size == 0) size = pe->pDirSize[XX_PE_INSPECT_DIR_LOADCONFIG];
    config->size = size;
    if (size > sizeof(bytes)) size = sizeof(bytes);
    if (size < 4) return 0;
    offset = records_offset(pe, device, pe->pDirRVA[XX_PE_INSPECT_DIR_LOADCONFIG], size);
    if (offset < 0 || !xx_io_read_at(device, offset, bytes, size)) return 0;
    if (pe->bIs64) {
        config->security_cookie = config_field(bytes, size, 88, 8);
        config->guard_check_pointer = config_field(bytes, size, 112, 8);
        config->guard_dispatch_pointer = config_field(bytes, size, 120, 8);
        config->guard_function_table = config_field(bytes, size, 128, 8);
        config->guard_function_count = config_field(bytes, size, 136, 8);
        config->guard_flags = (uint32_t)config_field(bytes, size, 144, 4);
    } else {
        config->security_cookie = config_field(bytes, size, 60, 4);
        if (pe->nMachine == PE_MACHINE_I386) {
            config->se_handler_table = config_field(bytes, size, 64, 4);
            config->se_handler_count = config_field(bytes, size, 68, 4);
        }
        config->guard_check_pointer = config_field(bytes, size, 72, 4);
        config->guard_dispatch_pointer = config_field(bytes, size, 76, 4);
        config->guard_function_table = config_field(bytes, size, 80, 4);
        config->guard_function_count = config_field(bytes, size, 84, 4);
        config->guard_flags = (uint32_t)config_field(bytes, size, 88, 4);
    }
    return 1;
}

/* A table of RVAs, each followed by stride - 4 bytes of something else. */
static int records_rvas(const xx_pe_inspection *pe, xx_io_device *device, uint64_t table, uint64_t count, uint32_t stride, uint32_t *rvas, uint32_t capacity, uint32_t *total)
{
    unsigned char bytes[4];
    uint32_t i;
    if (total == NULL) return 0;
    *total = 0;
    if (pe == NULL || device == NULL || (capacity != 0 && rvas == NULL)) return 0;
    if (table < pe->nImageBase || table - pe->nImageBase > UINT32_MAX || count == 0 || count > XX_PE_RECORDS_LIMIT) return 0;
    if (records_offset(pe, device, table - pe->nImageBase, count * stride) < 0) return 0;
    for (i = 0; i < count && i < capacity; ++i) {
        const int64_t offset = records_offset(pe, device, table - pe->nImageBase + (uint64_t)i * stride, 4);
        if (offset < 0 || !xx_io_read_at(device, offset, bytes, 4)) return 0;
        rvas[i] = xx_data_get_le32(bytes);
    }
    *total = (uint32_t)count;
    return 1;
}

int xx_pe_inspect_safe_handlers(const xx_pe_inspection *pe, xx_io_device *device, const xx_pe_load_config *config, uint32_t *rvas, uint32_t capacity, uint32_t *total)
{
    if (total != NULL) *total = 0;
    if (config == NULL) return 0;
    return records_rvas(pe, device, config->se_handler_table, config->se_handler_count, 4, rvas, capacity, total);
}

int xx_pe_inspect_guard_functions(const xx_pe_inspection *pe, xx_io_device *device, const xx_pe_load_config *config, uint32_t *rvas, uint32_t capacity, uint32_t *total)
{
    if (total != NULL) *total = 0;
    if (config == NULL || (config->guard_flags & 0x400u) == 0) return 0; /* IMAGE_GUARD_CF_FUNCTION_TABLE_PRESENT */
    return records_rvas(pe, device, config->guard_function_table, config->guard_function_count, 4 + (config->guard_flags >> 28), rvas, capacity, total);
}

int xx_pe_inspect_base_relocations(const xx_pe_inspection *pe, xx_io_device *device, xx_pe_base_relocation *relocations, uint32_t capacity, uint32_t *total)
{
    uint64_t at, end;
    uint32_t count = 0;
    if (total == NULL) return 0;
    *total = 0;
    if (!records_usable(pe, device, XX_PE_INSPECT_DIR_BASERELOC) || (capacity != 0 && relocations == NULL)) return 0;
    at = pe->pDirRVA[XX_PE_INSPECT_DIR_BASERELOC];
    end = at + pe->pDirSize[XX_PE_INSPECT_DIR_BASERELOC];
    while (end - at >= 8) {
        unsigned char bytes[512];
        uint32_t page, size, position;
        int64_t offset = records_offset(pe, device, at, 8);
        if (offset < 0 || !xx_io_read_at(device, offset, bytes, 8)) return 0;
        page = xx_data_get_le32(bytes);
        size = xx_data_get_le32(bytes + 4);
        if (size == 0) break; /* Padding behind the last block. */
        if (size < 8 || (size & 1u) != 0 || size > end - at) return 0;
        offset = records_offset(pe, device, at, size);
        if (offset < 0) return 0;
        for (position = 8; position < size;) {
            uint32_t chunk = size - position < sizeof(bytes) ? size - position : (uint32_t)sizeof(bytes), i;
            if (!xx_io_read_at(device, offset + position, bytes, chunk)) return 0;
            for (i = 0; i + 2 <= chunk; i += 2) {
                const uint16_t entry = xx_data_get_le16(bytes + i);
                if (entry >> 12 == 0) continue;
                if (count >= XX_PE_RECORDS_LIMIT) return 0;
                if (count < capacity) {
                    relocations[count].rva = page + (entry & 0xfffu);
                    relocations[count].type = (uint8_t)(entry >> 12);
                }
                ++count;
                if (entry >> 12 == 4) i += 2; /* HIGHADJ: the next entry is its other half. */
            }
            position += chunk;
        }
        at += size;
    }
    *total = count;
    return 1;
}

int xx_pe_inspect_tls_callbacks(const xx_pe_inspection *pe, xx_io_device *device, uint64_t *addresses, uint32_t capacity, uint32_t *total)
{
    unsigned char bytes[8];
    uint32_t width, count = 0;
    uint64_t table;
    int64_t offset;
    if (total == NULL) return 0;
    *total = 0;
    if (!records_usable(pe, device, XX_PE_INSPECT_DIR_TLS) || (capacity != 0 && addresses == NULL)) return 0;
    width = pe->bIs64 ? 8u : 4u;
    offset = records_offset(pe, device, (uint64_t)pe->pDirRVA[XX_PE_INSPECT_DIR_TLS] + 3u * width, width); /* AddressOfCallBacks */
    if (offset < 0 || !xx_io_read_at(device, offset, bytes, width)) return 0;
    table = width == 8 ? xx_data_get_le64(bytes) : xx_data_get_le32(bytes);
    if (table < pe->nImageBase || table - pe->nImageBase > UINT32_MAX) return 0;
    for (; count < 65536u; ++count) { /* A zero ends it. */
        uint64_t address;
        offset = records_offset(pe, device, table - pe->nImageBase + (uint64_t)count * width, width);
        if (offset < 0 || !xx_io_read_at(device, offset, bytes, width)) return 0;
        address = width == 8 ? xx_data_get_le64(bytes) : xx_data_get_le32(bytes);
        if (address == 0) break;
        if (count < capacity) addresses[count] = address;
    }
    *total = count;
    return 1;
}

/* The prologue's unwind codes of an ARM64 fragment go on, behind end_c, with
 * those of the function's own prologue; a whole function's reach end first. */
static uint8_t arm64_chained(const xx_pe_inspection *pe, xx_io_device *device, uint64_t rva)
{
    unsigned step;
    for (step = 0; step < 256; ++step) {
        unsigned char code;
        const int64_t offset = records_offset(pe, device, rva, 1);
        if (offset < 0 || !xx_io_read_at(device, offset, &code, 1) || code == 0xe4) return 0;
        if (code == 0xe5) return 1;
        rva += code < 0xc0 ? 1u : code < 0xe0 ? 2u : code == 0xe0 ? 4u : code == 0xe2 ? 2u : code == 0xe7 ? 3u : 1u;
    }
    return 0;
}

/* The exception handler an .xdata record names after its epilogue scopes and
 * its codes (X, bit 20), and the first of its data. */
static void arm_handler(const xx_pe_inspection *pe, xx_io_device *device, uint32_t unwind, uint32_t header, int wide, xx_pe_arm_function *out)
{
    unsigned char bytes[16];
    uint64_t at = (uint64_t)unwind + 4;
    uint32_t words = wide ? header >> 27 : header >> 28, epilogs = wide ? header >> 22 & 31u : header >> 23 & 31u, count, i;
    int64_t offset;
    if ((header >> 20 & 1u) == 0) return;
    if (words == 0 && epilogs == 0) { /* Both counts are in a second word. */
        offset = records_offset(pe, device, at, 4);
        if (offset < 0 || !xx_io_read_at(device, offset, bytes, 4)) return;
        epilogs = xx_data_get_le32(bytes) & 0xffffu;
        words = xx_data_get_le32(bytes) >> 16 & 0xffu;
        at += 4;
    }
    if ((header >> 21 & 1u) == 0) at += (uint64_t)epilogs * 4;
    at += (uint64_t)words * 4;
    offset = records_offset(pe, device, at, 8);
    if (offset < 0 || !xx_io_read_at(device, offset, bytes, 8)) return;
    out->handler_rva = xx_data_get_le32(bytes);
    out->handler_word = count = xx_data_get_le32(bytes + 4);
    if (count == 0 || count > 4096u) return;
    for (i = 0; i < count; ++i) {
        offset = records_offset(pe, device, at + 8 + (uint64_t)i * 16, 16);
        if (offset < 0 || !xx_io_read_at(device, offset, bytes, 16)) return;
        if ((xx_data_get_le32(bytes) & ~1u) >= (xx_data_get_le32(bytes + 4) & ~1u) || (xx_data_get_le32(bytes) & ~1u) < out->begin_rva ||
            (xx_data_get_le32(bytes + 4) & ~1u) > (uint64_t)out->begin_rva + out->size)
            return;
    }
    out->handler_scopes = 1;
}
int xx_pe_inspect_arm_functions(const xx_pe_inspection *pe, xx_io_device *device, xx_pe_arm_function *functions, uint32_t capacity, uint32_t *total)
{
    uint32_t count, i, stored = 0;
    int wide;
    if (total == NULL) return 0;
    *total = 0;
    if (!records_usable(pe, device, XX_PE_INSPECT_DIR_EXCEPTION) || (pe->nMachine != PE_MACHINE_ARMNT && pe->nMachine != PE_MACHINE_ARM64) || (capacity != 0 && functions == NULL)) return 0;
    wide = pe->nMachine == PE_MACHINE_ARM64;
    count = pe->pDirSize[XX_PE_INSPECT_DIR_EXCEPTION] / 8;
    if (count == 0 || count > XX_PE_RECORDS_LIMIT || records_offset(pe, device, pe->pDirRVA[XX_PE_INSPECT_DIR_EXCEPTION], (uint64_t)count * 8) < 0) return 0;
    for (i = 0; i < count; ++i) {
        unsigned char bytes[8];
        uint32_t begin, unwind, size = 0;
        uint8_t fragment = 0;
        int64_t offset = records_offset(pe, device, (uint64_t)pe->pDirRVA[XX_PE_INSPECT_DIR_EXCEPTION] + (uint64_t)i * 8, 8);
        if (offset < 0 || !xx_io_read_at(device, offset, bytes, 8)) return 0;
        begin = xx_data_get_le32(bytes);
        unwind = xx_data_get_le32(bytes + 4);
        if (begin == 0) break; /* A padded tail ends the table. */
        if ((unwind & 3u) != 0) { /* Packed: 1 a function, 2 a fragment. */
            size = (unwind >> 2 & 0x7ffu) * (wide ? 4u : 2u);
            fragment = (unwind & 3u) != 1;
        } else if ((offset = records_offset(pe, device, unwind, 4)) >= 0 && xx_io_read_at(device, offset, bytes, 4)) {
            const uint32_t header = xx_data_get_le32(bytes);
            size = (header & 0x3ffffu) * (wide ? 4u : 2u);
            fragment = !wide && (header >> 22 & 1u); /* F: ARM only. */
            if (wide) { /* ARM64 */
                uint64_t codes = (uint64_t)unwind + 4;
                uint32_t epilogs = header >> 22 & 31u;
                if ((header >> 22) == 0 && records_offset(pe, device, codes, 4) >= 0 && xx_io_read_at(device, records_offset(pe, device, codes, 4), bytes, 4)) {
                    epilogs = xx_data_get_le32(bytes) & 0xffffu; /* Both counts are 0: they are in a second word. */
                    codes += 4;
                }
                if ((header >> 21 & 1u) == 0) codes += (uint64_t)epilogs * 4;
                fragment = arm64_chained(pe, device, codes);
            }
        }
        if (stored < capacity) {
            functions[stored].begin_rva = begin & ~(wide ? 0u : 1u);
            functions[stored].size = size;
            functions[stored].thumb = (uint8_t)(!wide && (begin & 1u));
            functions[stored].fragment = fragment;
            functions[stored].handler_scopes = 0;
            functions[stored].handler_rva = functions[stored].handler_word = 0;
            if ((unwind & 3u) == 0 && (offset = records_offset(pe, device, unwind, 4)) >= 0 && xx_io_read_at(device, offset, bytes, 4))
                arm_handler(pe, device, unwind, xx_data_get_le32(bytes), wide, functions + stored);
        }
        ++stored;
    }
    *total = stored;
    return 1;
}
