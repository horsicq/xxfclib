/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

#include "../../xx_archive_reader_templates.h"
#include "xxfclib/formats/executable/elf/xx_elf.h"
#include "xx_elf_status_private.h"

#include "xxfclib/data/xx_data.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/rt/xx_rt.h"

#include <limits.h>

#define XX_ELF_IDENT_SIZE 16U
#define XX_ELF_HEADER32_SIZE 52U
#define XX_ELF_HEADER64_SIZE 64U
#define XX_ELF_PROGRAM32_SIZE 32U
#define XX_ELF_PROGRAM64_SIZE 56U
#define XX_ELF_SECTION32_SIZE 40U
#define XX_ELF_SECTION64_SIZE 64U
#define XX_ELF_PROGRAM_FLAG_EXECUTE UINT32_C(1)
#define XX_ELF_SECTION_FLAG_EXECUTE UINT64_C(4)
#define XX_ELF_SECTION_NAME_NONE UINT16_C(0)
#define XX_ELF_SECTION_NAME_EXTENDED UINT16_C(0xffff)
#define XX_ELF_PROGRAM_COUNT_EXTENDED UINT16_C(0xffff)

typedef struct xx_elf_parsed {
    uint8_t elf_class;
    uint8_t data_encoding;
    uint8_t ident_version;
    uint8_t os_abi;
    uint8_t abi_version;
    uint16_t type;
    uint16_t machine;
    uint32_t version;
    uint64_t entry_point;
    uint64_t program_header_offset;
    uint64_t section_header_offset;
    uint32_t flags;
    uint16_t header_size;
    uint16_t program_header_entry_size;
    uint64_t program_header_count;
    uint16_t section_header_entry_size;
    uint64_t section_header_count;
    uint64_t section_name_index;
    xx_elf_program_header *program_headers;
    xx_elf_section_header *section_headers;
    int64_t format_size;
} xx_elf_parsed;

static void xx_elf_vtable_destroy(Abstractformat *format);

static bool xx_elf_range_is_valid(int64_t available, uint64_t offset, uint64_t size)
{
    return available >= 0 && offset <= (uint64_t)available && size <= (uint64_t)available - offset;
}

static bool xx_elf_table_is_valid(int64_t available, uint64_t offset, uint16_t entry_size, uint64_t count)
{
    uint64_t size;
    if (count == 0U) return true;
    if (entry_size == 0U || count > UINT64_MAX / entry_size) return false;
    size = (uint64_t)entry_size * count;
    return xx_elf_range_is_valid(available, offset, size);
}

static bool xx_elf_product_is_valid(uint64_t left, uint64_t right, uint64_t *result)
{
    if (!result || (right != 0U && left > UINT64_MAX / right)) return false;
    *result = left * right;
    return true;
}

static bool xx_elf_absolute_offset(int64_t base, uint64_t relative, int64_t *result)
{
    if (!result || base < 0 || relative > (uint64_t)(INT64_MAX - base)) return false;
    *result = base + (int64_t)relative;
    return true;
}

static bool xx_elf_relocate_address(uint64_t address, uint64_t preferred, uint64_t module, uint64_t *result)
{
    uint64_t relative;
    if (!result || address < preferred || module == XX_INVALID_ADDRESS) return false;
    relative = address - preferred;
    if (relative >= XX_INVALID_ADDRESS - module) return false;
    *result = module + relative;
    return *result != XX_INVALID_ADDRESS;
}

static void xx_elf_parsed_cleanup(xx_elf_parsed *parsed)
{
    if (!parsed) return;
    if (parsed->program_headers) xx_mem_free(parsed->program_headers);
    if (parsed->section_headers) xx_mem_free(parsed->section_headers);
    xx_mem_zero(parsed, sizeof(*parsed));
}

static bool xx_elf_read_section_header(Abstractformat *format, uint8_t elf_class, bool big_endian, uint64_t relative, xx_elf_section_header *section)
{
    int64_t offset;
    if (!format || !section || !xx_elf_absolute_offset(format->base_address, relative, &offset)) {
        return false;
    }
    xx_mem_zero(section, sizeof(*section));
    section->name_offset = xx_io_get_u32(format->device, offset, big_endian);
    section->type = xx_io_get_u32(format->device, offset + 4, big_endian);
    if (elf_class == XX_ELF_CLASS_64) {
        section->flags = xx_io_get_u64(format->device, offset + 8, big_endian);
        section->address = xx_io_get_u64(format->device, offset + 16, big_endian);
        section->offset = xx_io_get_u64(format->device, offset + 24, big_endian);
        section->size = xx_io_get_u64(format->device, offset + 32, big_endian);
        section->link = xx_io_get_u32(format->device, offset + 40, big_endian);
        section->info = xx_io_get_u32(format->device, offset + 44, big_endian);
        section->address_alignment = xx_io_get_u64(format->device, offset + 48, big_endian);
        section->entry_size = xx_io_get_u64(format->device, offset + 56, big_endian);
    } else {
        section->flags = xx_io_get_u32(format->device, offset + 8, big_endian);
        section->address = xx_io_get_u32(format->device, offset + 12, big_endian);
        section->offset = xx_io_get_u32(format->device, offset + 16, big_endian);
        section->size = xx_io_get_u32(format->device, offset + 20, big_endian);
        section->link = xx_io_get_u32(format->device, offset + 24, big_endian);
        section->info = xx_io_get_u32(format->device, offset + 28, big_endian);
        section->address_alignment = xx_io_get_u32(format->device, offset + 32, big_endian);
        section->entry_size = xx_io_get_u32(format->device, offset + 36, big_endian);
    }
    return true;
}

static bool xx_elf_parse_program_headers(Abstractformat *format, xx_elf_parsed *parsed, int64_t available, bool big_endian, uint64_t *extent, xx_pd_struct *pd, bool *out_of_memory)
{
    uint64_t index;
    uint16_t canonical_size = parsed->elf_class == XX_ELF_CLASS_64 ? XX_ELF_PROGRAM64_SIZE : XX_ELF_PROGRAM32_SIZE;
    if (parsed->program_header_count == 0U) return true;
    if (parsed->program_header_entry_size < canonical_size ||
        !xx_elf_table_is_valid(available, parsed->program_header_offset, parsed->program_header_entry_size, parsed->program_header_count)) {
        return false;
    }
    if (parsed->program_header_count > (uint64_t)(SIZE_MAX / sizeof(*parsed->program_headers))) {
        return false;
    }
    parsed->program_headers = (xx_elf_program_header *)xx_mem_alloc((size_t)parsed->program_header_count * sizeof(*parsed->program_headers));
    if (!parsed->program_headers) { if (out_of_memory) *out_of_memory = true; return false; }
    xx_mem_zero(parsed->program_headers, (size_t)parsed->program_header_count * sizeof(*parsed->program_headers));
    for (index = 0U; index < parsed->program_header_count; ++index) {
        xx_elf_program_header *program = &parsed->program_headers[index];
        uint64_t relative = parsed->program_header_offset + (uint64_t)index * parsed->program_header_entry_size;
        int64_t offset;
        uint64_t end;
        if (xx_pd_is_stopped(pd) || !xx_elf_absolute_offset(format->base_address, relative, &offset)) return false;
        if (parsed->elf_class == XX_ELF_CLASS_64) {
            program->type = xx_io_get_u32(format->device, offset, big_endian);
            program->flags = xx_io_get_u32(format->device, offset + 4, big_endian);
            program->offset = xx_io_get_u64(format->device, offset + 8, big_endian);
            program->virtual_address = xx_io_get_u64(format->device, offset + 16, big_endian);
            program->physical_address = xx_io_get_u64(format->device, offset + 24, big_endian);
            program->file_size = xx_io_get_u64(format->device, offset + 32, big_endian);
            program->memory_size = xx_io_get_u64(format->device, offset + 40, big_endian);
            program->alignment = xx_io_get_u64(format->device, offset + 48, big_endian);
        } else {
            program->type = xx_io_get_u32(format->device, offset, big_endian);
            program->offset = xx_io_get_u32(format->device, offset + 4, big_endian);
            program->virtual_address = xx_io_get_u32(format->device, offset + 8, big_endian);
            program->physical_address = xx_io_get_u32(format->device, offset + 12, big_endian);
            program->file_size = xx_io_get_u32(format->device, offset + 16, big_endian);
            program->memory_size = xx_io_get_u32(format->device, offset + 20, big_endian);
            program->flags = xx_io_get_u32(format->device, offset + 24, big_endian);
            program->alignment = xx_io_get_u32(format->device, offset + 28, big_endian);
        }
        /* A segment with no bytes in the file (only .bss) has nothing at its
         * offset, which a linker may put past the end of the file. */
        if (program->offset > (uint64_t)available && program->file_size) return false;
        /* A UPX-packed ELF rounds its first PT_LOAD's p_filesz up to a page,
         * so it can name a few bytes past the physical end of file; the kernel
         * simply zero-fills the tail of the final page. Clamp p_filesz to what
         * the file actually holds instead of rejecting the image - no consumer
         * can read past EOF anyway, so this only narrows an impossible read. */
        if (program->file_size && program->file_size > (uint64_t)available - program->offset) program->file_size = (uint64_t)available - program->offset;
        if ((program->type == XX_ELF_PROGRAM_LOAD && (program->memory_size < program->file_size || program->memory_size > INT64_MAX ||
                                                      (program->memory_size > 0U && program->virtual_address > XX_INVALID_ADDRESS - program->memory_size)))) {
            return false;
        }
        end = program->offset + program->file_size;
        if (end <= (uint64_t)available && end > *extent) *extent = end;
    }
    return true;
}

static bool xx_elf_parse_section_headers(Abstractformat *format, xx_elf_parsed *parsed, int64_t available, bool big_endian, uint64_t *extent, xx_pd_struct *pd, bool *out_of_memory)
{
    uint64_t index;
    uint16_t canonical_size = parsed->elf_class == XX_ELF_CLASS_64 ? XX_ELF_SECTION64_SIZE : XX_ELF_SECTION32_SIZE;
    if (parsed->section_header_count == 0U) {
        return parsed->section_name_index == XX_ELF_SECTION_NAME_NONE;
    }
    if (parsed->section_header_entry_size < canonical_size ||
        !xx_elf_table_is_valid(available, parsed->section_header_offset, parsed->section_header_entry_size, parsed->section_header_count) ||
        (parsed->section_name_index != XX_ELF_SECTION_NAME_NONE && parsed->section_name_index >= parsed->section_header_count)) {
        return false;
    }
    if (parsed->section_header_count > (uint64_t)(SIZE_MAX / sizeof(*parsed->section_headers))) {
        return false;
    }
    parsed->section_headers = (xx_elf_section_header *)xx_mem_alloc((size_t)parsed->section_header_count * sizeof(*parsed->section_headers));
    if (!parsed->section_headers) { if (out_of_memory) *out_of_memory = true; return false; }
    xx_mem_zero(parsed->section_headers, (size_t)parsed->section_header_count * sizeof(*parsed->section_headers));
    for (index = 0U; index < parsed->section_header_count; ++index) {
        xx_elf_section_header *section = &parsed->section_headers[index];
        uint64_t relative = parsed->section_header_offset + (uint64_t)index * parsed->section_header_entry_size;
        uint64_t end;
        if (xx_pd_is_stopped(pd) || !xx_elf_read_section_header(format, parsed->elf_class, big_endian, relative, section)) return false;
        if (section->size > INT64_MAX ||
            (((section->flags & XX_ELF_SECTION_FLAG_ALLOC) != 0U) && section->size > 0U && section->address > XX_INVALID_ADDRESS - section->size)) {
            return false;
        }
        if (section->type != XX_ELF_SECTION_NOBITS) {
            if (!xx_elf_range_is_valid(available, section->offset, section->size)) {
                return false;
            }
            end = section->offset + section->size;
            if (end > *extent) *extent = end;
        }
    }
    return true;
}

/* programs_only: whatever the section fields say is left out. */
static bool xx_elf_parse_tables(Abstractformat *format, xx_elf_parsed *parsed, xx_pd_struct *pd, bool *out_of_memory, bool programs_only)
{
    int64_t total;
    int64_t available;
    int64_t base;
    uint16_t canonical_header;
    uint16_t canonical_section;
    uint16_t raw_program_header_count;
    uint16_t raw_section_header_count;
    uint16_t raw_section_name_index;
    uint64_t extent;
    bool big_endian;
    if (!format || !format->device || !parsed || format->base_address < 0 || xx_pd_is_stopped(pd)) {
        return false;
    }
    xx_mem_zero(parsed, sizeof(*parsed));
    total = xx_io_total_size(format->device);
    if (total < format->base_address) return false;
    available = total - format->base_address;
    if (available < XX_ELF_IDENT_SIZE) return false;
    base = format->base_address;
    if (xx_io_get_u8(format->device, base) != UINT8_C(0x7f) || xx_io_get_u8(format->device, base + 1) != (uint8_t)'E' ||
        xx_io_get_u8(format->device, base + 2) != (uint8_t)'L' || xx_io_get_u8(format->device, base + 3) != (uint8_t)'F') {
        return false;
    }
    parsed->elf_class = xx_io_get_u8(format->device, base + 4);
    parsed->data_encoding = xx_io_get_u8(format->device, base + 5);
    parsed->ident_version = xx_io_get_u8(format->device, base + 6);
    parsed->os_abi = xx_io_get_u8(format->device, base + 7);
    parsed->abi_version = xx_io_get_u8(format->device, base + 8);
    if ((parsed->elf_class != XX_ELF_CLASS_32 && parsed->elf_class != XX_ELF_CLASS_64) ||
        (parsed->data_encoding != XX_ELF_DATA_LSB && parsed->data_encoding != XX_ELF_DATA_MSB) || parsed->ident_version != 1U) {
        return false;
    }
    canonical_header = parsed->elf_class == XX_ELF_CLASS_64 ? XX_ELF_HEADER64_SIZE : XX_ELF_HEADER32_SIZE;
    canonical_section = parsed->elf_class == XX_ELF_CLASS_64 ? XX_ELF_SECTION64_SIZE : XX_ELF_SECTION32_SIZE;
    if (available < canonical_header) return false;
    big_endian = parsed->data_encoding == XX_ELF_DATA_MSB;
    parsed->type = xx_io_get_u16(format->device, base + 16, big_endian);
    parsed->machine = xx_io_get_u16(format->device, base + 18, big_endian);
    parsed->version = xx_io_get_u32(format->device, base + 20, big_endian);
    if (parsed->version != 1U) return false;
    if (parsed->elf_class == XX_ELF_CLASS_64) {
        parsed->entry_point = xx_io_get_u64(format->device, base + 24, big_endian);
        parsed->program_header_offset = xx_io_get_u64(format->device, base + 32, big_endian);
        parsed->section_header_offset = xx_io_get_u64(format->device, base + 40, big_endian);
        parsed->flags = xx_io_get_u32(format->device, base + 48, big_endian);
        parsed->header_size = xx_io_get_u16(format->device, base + 52, big_endian);
        parsed->program_header_entry_size = xx_io_get_u16(format->device, base + 54, big_endian);
        raw_program_header_count = xx_io_get_u16(format->device, base + 56, big_endian);
        parsed->section_header_entry_size = xx_io_get_u16(format->device, base + 58, big_endian);
        raw_section_header_count = xx_io_get_u16(format->device, base + 60, big_endian);
        raw_section_name_index = xx_io_get_u16(format->device, base + 62, big_endian);
    } else {
        parsed->entry_point = xx_io_get_u32(format->device, base + 24, big_endian);
        parsed->program_header_offset = xx_io_get_u32(format->device, base + 28, big_endian);
        parsed->section_header_offset = xx_io_get_u32(format->device, base + 32, big_endian);
        parsed->flags = xx_io_get_u32(format->device, base + 36, big_endian);
        parsed->header_size = xx_io_get_u16(format->device, base + 40, big_endian);
        parsed->program_header_entry_size = xx_io_get_u16(format->device, base + 42, big_endian);
        raw_program_header_count = xx_io_get_u16(format->device, base + 44, big_endian);
        parsed->section_header_entry_size = xx_io_get_u16(format->device, base + 46, big_endian);
        raw_section_header_count = xx_io_get_u16(format->device, base + 48, big_endian);
        raw_section_name_index = xx_io_get_u16(format->device, base + 50, big_endian);
    }
    if (parsed->header_size < canonical_header || parsed->header_size > (uint64_t)available) {
        return false;
    }
    parsed->program_header_count = raw_program_header_count;
    parsed->section_header_count = raw_section_header_count;
    parsed->section_name_index = raw_section_name_index;
    if (programs_only) {
        /* An extended program header count stands in section zero. */
        if (raw_program_header_count == XX_ELF_PROGRAM_COUNT_EXTENDED) return false;
        parsed->section_header_offset = 0U;
        parsed->section_header_count = 0U;
        parsed->section_name_index = XX_ELF_SECTION_NAME_NONE;
    } else if (parsed->section_header_offset == 0U) {
        if (raw_section_header_count != 0U || raw_section_name_index != XX_ELF_SECTION_NAME_NONE || raw_program_header_count == XX_ELF_PROGRAM_COUNT_EXTENDED) {
            return false;
        }
        parsed->section_header_count = 0U;
        parsed->section_name_index = XX_ELF_SECTION_NAME_NONE;
    } else {
        xx_elf_section_header section_zero;
        if (parsed->section_header_entry_size < canonical_section ||
            !xx_elf_range_is_valid(available, parsed->section_header_offset, parsed->section_header_entry_size) ||
            !xx_elf_read_section_header(format, parsed->elf_class, big_endian, parsed->section_header_offset, &section_zero)) {
            return false;
        }
        if (raw_section_header_count == 0U) parsed->section_header_count = section_zero.size;
        if (raw_program_header_count == XX_ELF_PROGRAM_COUNT_EXTENDED) parsed->program_header_count = section_zero.info;
        if (raw_section_name_index == XX_ELF_SECTION_NAME_EXTENDED) parsed->section_name_index = section_zero.link;
        if (parsed->section_header_count == 0U) return false;
    }
    if ((parsed->program_header_count != 0U && parsed->program_header_offset == 0U) || (parsed->section_header_count != 0U && parsed->section_header_offset == 0U)) {
        return false;
    }
    extent = parsed->header_size;
    if (parsed->program_header_count != 0U) {
        uint64_t table_size;
        uint64_t table_end;
        if (!xx_elf_product_is_valid(parsed->program_header_count, parsed->program_header_entry_size, &table_size) ||
            !xx_elf_range_is_valid(available, parsed->program_header_offset, table_size)) {
            return false;
        }
        table_end = parsed->program_header_offset + table_size;
        if (table_end > extent) extent = table_end;
    }
    if (!xx_elf_parse_program_headers(format, parsed, available, big_endian, &extent, pd, out_of_memory)) {
        xx_elf_parsed_cleanup(parsed);
        return false;
    }
    if (parsed->section_header_count != 0U) {
        uint64_t table_size;
        uint64_t table_end;
        if (!xx_elf_product_is_valid(parsed->section_header_count, parsed->section_header_entry_size, &table_size) ||
            !xx_elf_range_is_valid(available, parsed->section_header_offset, table_size)) {
            xx_elf_parsed_cleanup(parsed);
            return false;
        }
        table_end = parsed->section_header_offset + table_size;
        if (table_end > extent) extent = table_end;
    }
    if (!xx_elf_parse_section_headers(format, parsed, available, big_endian, &extent, pd, out_of_memory) || extent > (uint64_t)available || extent > INT64_MAX) {
        xx_elf_parsed_cleanup(parsed);
        return false;
    }
    parsed->format_size = (int64_t)extent;
    return true;
}

static bool xx_elf_parse(Abstractformat *format, xx_elf_parsed *parsed, xx_pd_struct *pd, bool *out_of_memory)
{
    return xx_elf_parse_tables(format, parsed, pd, out_of_memory, false);
}

static xx_arch_t xx_elf_machine_to_arch(uint16_t machine, bool is_64)
{
    switch (machine) {
        case 3U: return XX_ARCH_X86;
        case 62U: return XX_ARCH_X86_64;
        case 40U: return XX_ARCH_ARM;
        case 183U: return XX_ARCH_ARM64;
        case 8U:
        case 10U: return is_64 ? XX_ARCH_MIPS64 : XX_ARCH_MIPS;
        case 20U: return XX_ARCH_PPC;
        case 21U: return XX_ARCH_PPC64;
        case 243U: return is_64 ? XX_ARCH_RISCV64 : XX_ARCH_RISCV;
        case 2U: return XX_ARCH_SPARC;
        case 43U: return XX_ARCH_SPARC64;
        case 4U: return XX_ARCH_M68K;
        case 83U: return XX_ARCH_AVR;
        case 42U: return XX_ARCH_SH;
        default: return XX_ARCH_UNKNOWN;
    }
}

static xx_os_t xx_elf_abi_to_os(uint8_t os_abi)
{
    switch (os_abi) {
        case 3U: return XX_OS_LINUX;
        case 9U: return XX_OS_FREEBSD;
        default: return XX_OS_UNIX;
    }
}

static bool xx_elf_has_program_type(const xx_elf_parsed *parsed, uint32_t type)
{
    uint64_t index;
    if (!parsed) return false;
    for (index = 0U; index < parsed->program_header_count; ++index) {
        if (parsed->program_headers[index].type == type) return true;
    }
    return false;
}

static xx_format_type_t xx_elf_classify(const xx_elf_parsed *parsed)
{
    if (!parsed) return XX_TYPE_UNKNOWN;
    switch (parsed->type) {
        case XX_ELF_TYPE_REL: return XX_TYPE_OBJECT;
        case XX_ELF_TYPE_EXEC: return XX_TYPE_CONSOLE_APPLICATION;
        case XX_ELF_TYPE_DYN: return xx_elf_has_program_type(parsed, XX_ELF_PROGRAM_INTERP) ? XX_TYPE_CONSOLE_APPLICATION : XX_TYPE_LIBRARY;
        default: return XX_TYPE_UNKNOWN;
    }
}

void xx_elf_init(xx_elf *elf, xx_io_device *device, int64_t base_address)
{
    if (!elf) return;
    xx_mem_zero(elf, sizeof(*elf));
    xx_format_init(&elf->format, device, base_address);
    elf->format.os = XX_OS_UNIX;
    xx_format_set_mime_type(&elf->format, "application/x-elf");
    xx_format_set_extension(&elf->format, "elf");
    elf->format.check_is_valid = xx_elf_check_is_valid;
    elf->format.handle_base_info = xx_elf_handle_base_info;
    elf->format.get_format_size = xx_elf_get_format_size;
    elf->format.get_memory_map = xx_elf_get_memory_map;
    elf->format.destroy = xx_elf_vtable_destroy;
}

xx_elf *xx_elf_create(xx_io_device *device, int64_t base_address)
XX_ARCHIVE_CREATE_BODY(xx_elf, elf, xx_elf_init, device, base_address)

void xx_elf_destroy(xx_elf *elf)
{
    if (!elf) return;
    if (elf->program_headers) {
        xx_mem_free(elf->program_headers);
        elf->program_headers = NULL;
    }
    if (elf->section_headers) {
        xx_mem_free(elf->section_headers);
        elf->section_headers = NULL;
    }
    xx_format_cleanup_extra_parameters(&elf->format);
}

static void xx_elf_vtable_destroy(Abstractformat *format)
{
    xx_elf_destroy((xx_elf *)format);
}

void xx_elf_free(xx_elf *elf)
{
    if (!elf) return;
    xx_elf_destroy(elf);
    xx_mem_free(elf);
}

bool xx_elf_check_is_valid(Abstractformat *format, xx_pd_struct *pd)
{
    xx_elf_parsed parsed;
    bool result = xx_elf_parse(format, &parsed, pd, NULL);
    if (result) xx_elf_parsed_cleanup(&parsed);
    return result;
}

bool xx_elf_handle_base_info(Abstractformat *format, xx_pd_struct *pd)
{
    return xx_elf_handle_base_info_status(format, pd, NULL);
}

static bool xx_elf_handle_info(Abstractformat *format, xx_pd_struct *pd, bool *out_of_memory, bool programs_only)
{
    xx_elf_parsed parsed;
    xx_elf *elf;
    int64_t total;
    xx_format_type_t format_type;
    if (out_of_memory) *out_of_memory = false;
    if (!format || !xx_elf_parse_tables(format, &parsed, pd, out_of_memory, programs_only)) {
        if (format) {
            format->is_valid = false;
            format->base_info_handled = false;
            xx_format_invalidate_memory_map(format);
        }
        return false;
    }
    elf = (xx_elf *)format;
    format_type = xx_elf_classify(&parsed);
    xx_format_invalidate_memory_map(format);
    if (elf->program_headers) xx_mem_free(elf->program_headers);
    if (elf->section_headers) xx_mem_free(elf->section_headers);
    elf->elf_class = parsed.elf_class;
    elf->data_encoding = parsed.data_encoding;
    elf->ident_version = parsed.ident_version;
    elf->os_abi = parsed.os_abi;
    elf->abi_version = parsed.abi_version;
    elf->type = parsed.type;
    elf->machine = parsed.machine;
    elf->version = parsed.version;
    elf->entry_point = parsed.entry_point;
    elf->program_header_offset = parsed.program_header_offset;
    elf->section_header_offset = parsed.section_header_offset;
    elf->flags = parsed.flags;
    elf->header_size = parsed.header_size;
    elf->program_header_entry_size = parsed.program_header_entry_size;
    elf->program_header_count = parsed.program_header_count;
    elf->section_header_entry_size = parsed.section_header_entry_size;
    elf->section_header_count = parsed.section_header_count;
    elf->section_name_index = parsed.section_name_index;
    elf->program_headers = parsed.program_headers;
    elf->section_headers = parsed.section_headers;
    parsed.program_headers = NULL;
    parsed.section_headers = NULL;
    format->file_type = elf->elf_class == XX_ELF_CLASS_64 ? XX_FILE_TYPE_ELF64 : XX_FILE_TYPE_ELF32;
    format->endian = elf->data_encoding == XX_ELF_DATA_MSB ? XX_ENDIAN_BIG : XX_ENDIAN_LITTLE;
    format->os = xx_elf_abi_to_os(elf->os_abi);
    format->arch = xx_elf_machine_to_arch(elf->machine, elf->elf_class == XX_ELF_CLASS_64);
    format->format_type = format_type;
    format->is_executable = elf->type == XX_ELF_TYPE_EXEC || elf->type == XX_ELF_TYPE_DYN;
    if (elf->type == XX_ELF_TYPE_DYN) xx_format_set_extension(format, "so");
    else if (elf->type == XX_ELF_TYPE_REL) xx_format_set_extension(format, "o");
    else xx_format_set_extension(format, "elf");
    format->format_size = parsed.format_size;
    total = xx_io_total_size(format->device);
    if (total < format->base_address) {
        xx_elf_parsed_cleanup(&parsed);
        return false;
    }
    if (format->format_size < total - format->base_address) {
        format->overlay_offset = format->base_address + format->format_size;
        format->overlay_size = total - format->base_address - format->format_size;
    } else {
        format->overlay_offset = -1;
        format->overlay_size = 0;
    }
    format->is_valid = true;
    format->base_info_handled = true;
    xx_elf_parsed_cleanup(&parsed);
    return true;
}

bool xx_elf_handle_base_info_status(Abstractformat *format, xx_pd_struct *pd, bool *out_of_memory)
{
    return xx_elf_handle_info(format, pd, out_of_memory, false);
}

bool xx_elf_handle_program_info(Abstractformat *format, xx_pd_struct *pd)
{
    return xx_elf_handle_info(format, pd, NULL, true);
}

int64_t xx_elf_get_format_size(Abstractformat *format, xx_pd_struct *pd)
{
    return format && (format->base_info_handled || xx_elf_handle_base_info(format, pd)) ? format->format_size : -1;
}

static void xx_elf_get_section_name(const xx_elf *elf, const xx_elf_section_header *section, uint64_t section_index, char name[XX_MEMORY_RECORD_NAME_SIZE])
{
    const xx_elf_section_header *names;
    uint64_t index;
    size_t length = 0U;
    int64_t offset;
    name[0] = '\0';
    if (elf && section && elf->section_headers && elf->section_name_index != XX_ELF_SECTION_NAME_NONE && elf->section_name_index < elf->section_header_count) {
        names = &elf->section_headers[elf->section_name_index];
        if (names->type != XX_ELF_SECTION_NOBITS && section->name_offset < names->size) {
            index = section->name_offset;
            if (xx_elf_absolute_offset(elf->format.base_address, names->offset + index, &offset)) {
                while (index < names->size && length + 1U < XX_MEMORY_RECORD_NAME_SIZE) {
                    uint8_t value = xx_io_get_u8(elf->format.device, offset + (int64_t)length);
                    if (value == 0U) break;
                    name[length++] = (char)value;
                    ++index;
                }
                name[length] = '\0';
            }
        }
    }
    if (name[0] == '\0') {
        (void)xx_rt_snprintf(name, XX_MEMORY_RECORD_NAME_SIZE, "Section(%llu)", (unsigned long long)section_index);
    }
}

static bool xx_elf_map_segments(xx_elf *elf, xx_memory_map *output, uint64_t module_address, uint64_t preferred_address, xx_pd_struct *pd)
{
    uint64_t index;
    for (index = 0U; index < elf->program_header_count; ++index) {
        const xx_elf_program_header *program = &elf->program_headers[index];
        uint64_t address;
        int64_t offset;
        char name[XX_MEMORY_RECORD_NAME_SIZE];
        if (program->type != XX_ELF_PROGRAM_LOAD) continue;
        if (xx_pd_is_stopped(pd) || program->file_size > INT64_MAX || program->memory_size > INT64_MAX ||
            !xx_elf_absolute_offset(elf->format.base_address, program->offset, &offset) ||
            !xx_elf_relocate_address(program->virtual_address, preferred_address, module_address, &address)) {
            return false;
        }
        (void)xx_rt_snprintf(name, sizeof(name), "PT_LOAD(%llu)", (unsigned long long)index);
        if (!xx_memory_map_add_part(output, offset, (int64_t)program->file_size, address, (int64_t)program->memory_size, XX_FILE_PART_SEGMENT,
                                    index <= INT32_MAX ? (int32_t)index : -1, name, false)) {
            return false;
        }
        if (program->file_size > 0U && (output->start_load_offset < 0 || offset < output->start_load_offset)) {
            output->start_load_offset = offset;
        }
        if ((program->flags & XX_ELF_PROGRAM_FLAG_EXECUTE) != 0U && output->code_base < 0 && address <= INT64_MAX) {
            output->code_base = (int64_t)address;
        }
    }
    return true;
}

static bool xx_elf_map_sections(xx_elf *elf, xx_memory_map *output, uint64_t module_address, uint64_t preferred_address, xx_pd_struct *pd)
{
    uint64_t index;
    for (index = 0U; index < elf->section_header_count; ++index) {
        const xx_elf_section_header *section = &elf->section_headers[index];
        bool allocated = (section->flags & XX_ELF_SECTION_FLAG_ALLOC) != 0U;
        bool no_bits = section->type == XX_ELF_SECTION_NOBITS;
        uint64_t address = XX_INVALID_ADDRESS;
        int64_t offset = -1;
        int64_t file_size = no_bits ? 0 : (int64_t)section->size;
        int64_t virtual_size = (int64_t)section->size;
        char name[XX_MEMORY_RECORD_NAME_SIZE];
        if (section->size == 0U) continue;
        if (xx_pd_is_stopped(pd)) return false;
        if (!no_bits && !xx_elf_absolute_offset(elf->format.base_address, section->offset, &offset)) {
            return false;
        }
        if (allocated && !xx_elf_relocate_address(section->address, preferred_address, module_address, &address)) {
            return false;
        }
        xx_elf_get_section_name(elf, section, index, name);
        if (!xx_memory_map_add_part(output, offset, file_size, address, virtual_size, XX_FILE_PART_SECTION, index <= INT32_MAX ? (int32_t)index : -1, name, false)) {
            return false;
        }
        if (file_size > 0 && (output->start_load_offset < 0 || offset < output->start_load_offset)) {
            output->start_load_offset = offset;
        }
        if (allocated && (section->flags & XX_ELF_SECTION_FLAG_EXECUTE) != 0U && output->code_base < 0 && address <= INT64_MAX) {
            output->code_base = (int64_t)address;
        }
    }
    return true;
}

/* ---- XX_MEMORY_MAP_MODE_DATA: the data structures of the file ----------------- */

#define XX_ELF_DATA_MAX_SECTIONS UINT64_C(65536)

/* Records are ordered by file offset; equal offsets keep the order they were added in. */
static int xx_elf_compare_data_records(const void *left, const void *right, void *context)
{
    const xx_memory_record *a = (const xx_memory_record *)left;
    const xx_memory_record *b = (const xx_memory_record *)right;
    (void)context;
    if (a->offset != b->offset) return a->offset < b->offset ? -1 : 1;
    return a->index < b->index ? -1 : (a->index > b->index ? 1 : 0);
}

/* Add one structure given by its offset inside the binary. The range is clamped
 * to the binary; a range outside it is skipped, which is not an error. */
static bool xx_elf_data_add(xx_memory_map *output, uint64_t relative_offset, uint64_t size, uint64_t address, xx_file_part_t file_part, int32_t file_part_number,
                            const char *name)
{
    uint64_t available = (uint64_t)output->binary_size;
    int64_t offset;
    if (size == 0U || relative_offset >= available) return true;
    if (size > available - relative_offset) size = available - relative_offset;
    if (!xx_elf_absolute_offset(output->binary_offset, relative_offset, &offset)) return true;
    if (address != XX_INVALID_ADDRESS && size > XX_INVALID_ADDRESS - address) address = XX_INVALID_ADDRESS;
    return xx_memory_map_add_part(output, offset, (int64_t)size, address, (int64_t)size, file_part, file_part_number, name, false);
}

/* The address of a file range that lies inside the file bytes of one PT_LOAD segment. */
static uint64_t xx_elf_data_range_address(const xx_elf *elf, uint64_t relative_offset, uint64_t size, uint64_t preferred, uint64_t module)
{
    uint64_t index;
    for (index = 0U; index < elf->program_header_count; ++index) {
        const xx_elf_program_header *program = &elf->program_headers[index];
        uint64_t delta;
        uint64_t address;
        if (program->type != XX_ELF_PROGRAM_LOAD || relative_offset < program->offset) continue;
        delta = relative_offset - program->offset;
        if (delta >= program->file_size || size > program->file_size - delta || delta > UINT64_MAX - program->virtual_address) continue;
        if (xx_elf_relocate_address(program->virtual_address + delta, preferred, module, &address)) return address;
    }
    return XX_INVALID_ADDRESS;
}

static bool xx_elf_name_has_prefix(const char *name, const char *prefix)
{
    while (*prefix) {
        if (*name++ != *prefix++) return false;
    }
    return true;
}

static xx_file_part_t xx_elf_data_section_part(const xx_elf_section_header *section, const char *name)
{
    switch (section->type) {
        case XX_ELF_SECTION_SYMTAB:
        case XX_ELF_SECTION_DYNSYM:
        case XX_ELF_SECTION_RELA:
        case XX_ELF_SECTION_REL:
        case XX_ELF_SECTION_RELR:
        case XX_ELF_SECTION_HASH:
        case XX_ELF_SECTION_GNU_HASH:
        case XX_ELF_SECTION_DYNAMIC:
        case XX_ELF_SECTION_INIT_ARRAY:
        case XX_ELF_SECTION_FINI_ARRAY:
        case XX_ELF_SECTION_PREINIT_ARRAY: return XX_FILE_PART_TABLE;
        case XX_ELF_SECTION_PROGBITS: return xx_elf_name_has_prefix(name, ".debug") ? XX_FILE_PART_DEBUG : XX_FILE_PART_DATA;
        default: return XX_FILE_PART_DATA;
    }
}

static bool xx_elf_data_finish(xx_memory_map *output)
{
    uint64_t minimum = XX_INVALID_ADDRESS;
    uint64_t maximum = 0U;
    size_t i;
    xx_sort_context(output->records, output->record_count, sizeof(*output->records), xx_elf_compare_data_records, NULL);
    for (i = 0U; i < output->record_count; ++i) {
        const xx_memory_record *record = &output->records[i];
        if (record->address == XX_INVALID_ADDRESS) continue;
        if (record->address < minimum) minimum = record->address;
        if (record->address + (uint64_t)record->size > maximum) maximum = record->address + (uint64_t)record->size;
    }
    /* An address span the map cannot describe: keep the offsets, drop the addresses. */
    if (minimum != XX_INVALID_ADDRESS && maximum - minimum > (uint64_t)INT64_MAX) {
        for (i = 0U; i < output->record_count; ++i) output->records[i].address = XX_INVALID_ADDRESS;
    }
    return xx_memory_map_finalize(output);
}

static bool xx_elf_get_data_memory_map(Abstractformat *format, xx_memory_map *output, xx_pd_struct *pd)
{
    xx_elf *elf = (xx_elf *)format;
    int64_t total;
    int64_t binary_size;
    uint64_t preferred = XX_INVALID_ADDRESS;
    uint64_t module;
    uint64_t entry;
    uint64_t table_size;
    uint64_t section_count;
    uint64_t index;
    total = xx_io_total_size(format->device);
    if (total < format->base_address) return false;
    binary_size = total - format->base_address;
    /* The image base of the segment view; of the section view when nothing is loaded. */
    for (index = 0U; index < elf->program_header_count; ++index) {
        const xx_elf_program_header *program = &elf->program_headers[index];
        if (program->type == XX_ELF_PROGRAM_LOAD && program->memory_size > 0U && (preferred == XX_INVALID_ADDRESS || program->virtual_address < preferred)) {
            preferred = program->virtual_address;
        }
    }
    if (preferred == XX_INVALID_ADDRESS) {
        for (index = 0U; index < elf->section_header_count; ++index) {
            const xx_elf_section_header *section = &elf->section_headers[index];
            if ((section->flags & XX_ELF_SECTION_FLAG_ALLOC) != 0U && section->size > 0U && (preferred == XX_INVALID_ADDRESS || section->address < preferred)) {
                preferred = section->address;
            }
        }
    }
    if (preferred == XX_INVALID_ADDRESS) preferred = 0U;
    module = format->module_address != XX_INVALID_ADDRESS ? format->module_address : preferred;
    output->binary_offset = format->base_address;
    output->module_address = module;
    output->is_image = format->is_mapped;
    output->binary_size = binary_size;
    output->entry_point_address = XX_INVALID_ADDRESS;
    output->code_base = -1;
    output->start_load_offset = -1;
    output->file_type = format->file_type;
    output->format_type = format->format_type;
    output->endian = format->endian;
    output->arch = format->arch;
    output->mode = XX_MEMORY_MAP_MODE_DATA;

    table_size = elf->elf_class == XX_ELF_CLASS_64 ? XX_ELF_HEADER64_SIZE : XX_ELF_HEADER32_SIZE;
    if (!xx_elf_data_add(output, 0U, table_size, xx_elf_data_range_address(elf, 0U, table_size, preferred, module), XX_FILE_PART_HEADER, -1, "ELF header")) return false;
    if (elf->program_header_count != 0U && xx_elf_product_is_valid(elf->program_header_count, elf->program_header_entry_size, &table_size) &&
        !xx_elf_data_add(output, elf->program_header_offset, table_size, xx_elf_data_range_address(elf, elf->program_header_offset, table_size, preferred, module),
                         XX_FILE_PART_TABLE, -1, "Program headers")) {
        return false;
    }
    if (elf->section_header_count != 0U && xx_elf_product_is_valid(elf->section_header_count, elf->section_header_entry_size, &table_size) &&
        !xx_elf_data_add(output, elf->section_header_offset, table_size, xx_elf_data_range_address(elf, elf->section_header_offset, table_size, preferred, module),
                         XX_FILE_PART_TABLE, -1, "Section headers")) {
        return false;
    }
    section_count = elf->section_header_count < XX_ELF_DATA_MAX_SECTIONS ? elf->section_header_count : XX_ELF_DATA_MAX_SECTIONS;
    for (index = 0U; index < section_count; ++index) {
        const xx_elf_section_header *section = &elf->section_headers[index];
        uint64_t address = XX_INVALID_ADDRESS;
        char name[XX_MEMORY_RECORD_NAME_SIZE];
        if (section->type == XX_ELF_SECTION_NULL || section->type == XX_ELF_SECTION_NOBITS || section->size == 0U) continue;
        if (xx_pd_is_stopped(pd)) return false;
        if ((section->flags & XX_ELF_SECTION_FLAG_ALLOC) != 0U && !xx_elf_relocate_address(section->address, preferred, module, &address)) {
            address = XX_INVALID_ADDRESS;
        }
        xx_elf_get_section_name(elf, section, index, name);
        if (!xx_elf_data_add(output, section->offset, section->size, address, xx_elf_data_section_part(section, name), (int32_t)index, name)) return false;
    }
    if (!xx_elf_data_finish(output)) return false;
    /* The entry point is kept when a listed structure or a loaded segment holds it. */
    if (xx_elf_relocate_address(elf->entry_point, preferred, module, &entry)) {
        bool mapped = xx_memory_map_record_by_address(output, entry) != NULL;
        for (index = 0U; !mapped && index < elf->program_header_count; ++index) {
            const xx_elf_program_header *program = &elf->program_headers[index];
            mapped = program->type == XX_ELF_PROGRAM_LOAD && elf->entry_point >= program->virtual_address &&
                     elf->entry_point - program->virtual_address < program->memory_size;
        }
        if (mapped) output->entry_point_address = entry;
    }
    return !xx_pd_is_stopped(pd);
}

bool xx_elf_get_memory_map(Abstractformat *format, xx_memory_map_mode_t mode, xx_memory_map *output, xx_pd_struct *pd)
{
    xx_elf *elf = (xx_elf *)format;
    int64_t total;
    int64_t binary_size;
    uint64_t preferred = XX_INVALID_ADDRESS;
    uint64_t module;
    uint64_t entry;
    uint64_t index;
    bool success;
    if (!format || !output || !format->device || !format->base_info_handled || format->base_address < 0 || xx_pd_is_stopped(pd)) {
        return false;
    }
    if (mode == XX_MEMORY_MAP_MODE_DATA) return xx_elf_get_data_memory_map(format, output, pd);
    if (mode == XX_MEMORY_MAP_MODE_UNKNOWN) mode = XX_MEMORY_MAP_MODE_SEGMENTS;
    if (mode != XX_MEMORY_MAP_MODE_SEGMENTS && mode != XX_MEMORY_MAP_MODE_SECTIONS) {
        return false;
    }
    total = xx_io_total_size(format->device);
    if (total < format->base_address) return false;
    binary_size = total - format->base_address;
    if (mode == XX_MEMORY_MAP_MODE_SEGMENTS) {
        for (index = 0U; index < elf->program_header_count; ++index) {
            const xx_elf_program_header *program = &elf->program_headers[index];
            if (program->type == XX_ELF_PROGRAM_LOAD && program->memory_size > 0U && (preferred == XX_INVALID_ADDRESS || program->virtual_address < preferred)) {
                preferred = program->virtual_address;
            }
        }
    } else {
        for (index = 0U; index < elf->section_header_count; ++index) {
            const xx_elf_section_header *section = &elf->section_headers[index];
            if ((section->flags & XX_ELF_SECTION_FLAG_ALLOC) != 0U && section->size > 0U && (preferred == XX_INVALID_ADDRESS || section->address < preferred)) {
                preferred = section->address;
            }
        }
    }
    if (preferred == XX_INVALID_ADDRESS) preferred = 0U;
    module = format->module_address != XX_INVALID_ADDRESS ? format->module_address : preferred;
    output->binary_offset = format->base_address;
    output->module_address = module;
    output->is_image = format->is_mapped;
    output->binary_size = binary_size;
    output->entry_point_address = XX_INVALID_ADDRESS;
    output->code_base = -1;
    output->start_load_offset = -1;
    output->file_type = format->file_type;
    output->format_type = format->format_type;
    output->endian = format->endian;
    output->arch = format->arch;
    output->mode = mode;
    success = mode == XX_MEMORY_MAP_MODE_SEGMENTS ? xx_elf_map_segments(elf, output, module, preferred, pd) : xx_elf_map_sections(elf, output, module, preferred, pd);
    if (!success) return false;
    if (format->format_size < binary_size && !xx_memory_map_add_part(output, format->base_address + format->format_size, binary_size - format->format_size,
                                                                     XX_INVALID_ADDRESS, 0, XX_FILE_PART_OVERLAY, -1, "Overlay", false)) {
        return false;
    }
    if (!xx_memory_map_finalize(output)) return false;
    if (xx_elf_relocate_address(elf->entry_point, preferred, module, &entry) && xx_memory_map_record_by_address(output, entry) != NULL) {
        output->entry_point_address = entry;
    }
    return !xx_pd_is_stopped(pd);
}

bool xx_elf_is_64(const xx_elf *elf)
{
    return elf && elf->elf_class == XX_ELF_CLASS_64;
}

uint16_t xx_elf_get_machine(const xx_elf *elf)
{
    return elf ? elf->machine : 0U;
}

uint16_t xx_elf_get_type(const xx_elf *elf)
{
    return elf ? elf->type : 0U;
}

uint64_t xx_elf_get_entry_point(const xx_elf *elf)
{
    return elf ? elf->entry_point : 0U;
}

uint64_t xx_elf_get_number_of_program_headers(const xx_elf *elf)
{
    return elf ? elf->program_header_count : 0U;
}

uint64_t xx_elf_get_number_of_section_headers(const xx_elf *elf)
{
    return elf ? elf->section_header_count : 0U;
}

const xx_elf_program_header *xx_elf_get_program_header(const xx_elf *elf, uint64_t index)
{
    return elf && elf->program_headers && index < elf->program_header_count ? &elf->program_headers[index] : NULL;
}

const xx_elf_section_header *xx_elf_get_section_header(const xx_elf *elf, uint64_t index)
{
    return elf && elf->section_headers && index < elf->section_header_count ? &elf->section_headers[index] : NULL;
}

/* Native ELF table APIs. Shared metadata decoding above is also used by the
 * optional import/export providers; these APIs are always part of the reader. */
#define ELF_IE_METADATA_ONLY 1
#include "xx_elf_import_export_private.h"

/** Processor tag mapper generated beside the public generic names. */
static const char *elf_dynamic_machine_tag_name(uint16_t machine, uint64_t tag);

static bool elf_tables_init(elf_ie_cursor *c, xx_elf *elf, xx_pd_struct *pd)
{
    int64_t total, saved;
    bool ready;
    if (!c || !elf || !elf->format.device) return elf_ie_error(pd, "Invalid ELF table reader");
    xx_mem_zero(c, sizeof(*c));
    c->elf = elf;
    saved = xx_io_tell(elf->format.device);
    total = xx_io_total_size(elf->format.device);
    ready = saved >= 0 && elf_ie_running(pd) &&
            (elf->format.base_info_handled || xx_format_handle_base_info(&elf->format, pd)) &&
            elf->format.is_valid && elf->format.base_address >= 0 && total >= elf->format.base_address;
    if (saved >= 0 && xx_io_seek64(elf->format.device, saved, 0) != 0) ready = false;
    if (!ready) return elf_ie_error(pd, "Invalid ELF table input");
    c->available = (uint64_t)(total - elf->format.base_address);
    c->wide = elf->elf_class == XX_ELF_CLASS_64;
    c->big = elf->data_encoding == XX_ELF_DATA_MSB;
    return true;
}

static bool elf_tables_program_alias(elf_ie_cursor *c, uint64_t offset, uint64_t size, uint32_t type, xx_pd_struct *pd)
{
    uint64_t i;
    for (i = 0U; i < c->elf->section_header_count; ++i) {
        const xx_elf_section_header *s = &c->elf->section_headers[i];
        if (!elf_ie_work(c, pd)) return true;
        if (s->type == type && s->offset == offset && s->size == size) return true;
    }
    return false;
}

/** Identify ABI string offsets, including processor-specific MIPS strings. */
static bool elf_tables_string_tag(uint16_t machine, uint64_t tag)
{
    return tag == 1U || tag == 14U || tag == 15U || tag == 29U ||
           tag == UINT64_C(0x6000000d) || tag == UINT64_C(0x6000000f) ||
           tag == UINT64_C(0x6ffffefa) || tag == UINT64_C(0x6ffffefb) ||
           tag == UINT64_C(0x6ffffefc) || tag == UINT64_C(0x7ffffffd) || tag == UINT64_C(0x7fffffff) ||
           ((machine == 8U || machine == 10U) &&
            (tag == UINT64_C(0x70000004) || tag == UINT64_C(0x7000002e)));
}

struct xx_elf_dynamic_state {
    elf_ie_cursor io;
    xx_elf_dynamic_record current;
    elf_ie_range table, strings;
    uint64_t selector, section, program, table_index, at, stride, emitted;
    bool selected, terminated, has_record, failed, finished;
};

static bool elf_dynamic_setup(xx_elf_dynamic_state *s, uint64_t index, xx_pd_struct *pd)
{
    uint64_t at, canonical = s->io.wide ? 16U : 8U;
    s->table_index = index;
    s->stride = canonical;
    s->at = 0U;
    s->terminated = false;
    s->strings.offset = s->strings.size = 0U;
    if (index & XX_ELF_TABLE_PROGRAM) {
        const xx_elf_program_header *p = xx_elf_get_program_header(s->io.elf, index & ~XX_ELF_TABLE_PROGRAM);
        uint64_t address = 0U, size = 0U;
        bool have_address = false, have_size = false;
        if (!p || p->type != XX_ELF_PROGRAM_DYNAMIC) return elf_ie_error(pd, "Not an ELF dynamic segment");
        s->table.offset = p->offset; s->table.size = p->file_size;
        if (!elf_ie_range_valid(&s->io, s->table)) return elf_ie_error(pd, "ELF dynamic segment outside input");
        for (at = 0U; at <= s->table.size && canonical <= s->table.size - at; at += canonical) {
            uint8_t b[16]; uint64_t tag, value;
            if (!elf_ie_work(&s->io, pd) || !elf_ie_read(&s->io, s->table, at, b, (size_t)canonical, pd)) return false;
            tag = s->io.wide ? elf_ie_u64(&s->io, b) : elf_ie_u32(&s->io, b);
            value = s->io.wide ? elf_ie_u64(&s->io, b + 8U) : elf_ie_u32(&s->io, b + 4U);
            if (!tag) break;
            if (tag == 5U) { address = value; have_address = true; }
            if (tag == 10U) { size = value; have_size = true; }
        }
        if (have_address != have_size) return elf_ie_error(pd, "Incomplete ELF dynamic string table");
        if (size && !elf_ie_dynamic_range(&s->io, address, size, &s->strings, pd)) return false;
    } else {
        const xx_elf_section_header *h = xx_elf_get_section_header(s->io.elf, index);
        if (!h || h->type != XX_ELF_SECTION_DYNAMIC) return elf_ie_error(pd, "Not an ELF dynamic section");
        s->table = elf_ie_section(h);
        if (h->entry_size) s->stride = h->entry_size;
        if (h->link < s->io.elf->section_header_count && s->io.elf->section_headers[h->link].type == XX_ELF_SECTION_STRTAB)
            s->strings = elf_ie_section(&s->io.elf->section_headers[h->link]);
    }
    return (s->stride >= canonical && elf_ie_range_valid(&s->io, s->table) && s->table.size % s->stride == 0U) ||
           elf_ie_error(pd, "Invalid ELF dynamic table layout");
}

static bool elf_dynamic_table_next(xx_elf_dynamic_state *s, xx_pd_struct *pd)
{
    if (s->selector != XX_ELF_TABLE_ALL) {
        if (s->selected) { s->finished = true; return true; }
        s->selected = true;
        return elf_dynamic_setup(s, s->selector, pd);
    }
    while (s->section < s->io.elf->section_header_count) {
        uint64_t i = s->section++;
        if (!elf_ie_work(&s->io, pd)) return false;
        if (s->io.elf->section_headers[i].type == XX_ELF_SECTION_DYNAMIC) return elf_dynamic_setup(s, i, pd);
    }
    while (s->program < s->io.elf->program_header_count) {
        uint64_t i = s->program++;
        const xx_elf_program_header *p = &s->io.elf->program_headers[i];
        if (!elf_ie_work(&s->io, pd)) return false;
        if (p->type == XX_ELF_PROGRAM_DYNAMIC && !elf_tables_program_alias(&s->io, p->offset, p->file_size, XX_ELF_SECTION_DYNAMIC, pd))
            return elf_dynamic_setup(s, i | XX_ELF_TABLE_PROGRAM, pd);
    }
    s->finished = true;
    return true;
}

bool xx_elf_dynamic_move_to_next(xx_elf *elf, xx_elf_dynamic_state *s, xx_pd_struct *pd)
{
    uint8_t b[16]; uint64_t canonical;
    if (!s || s->io.elf != elf || s->failed || s->finished) return false;
    xx_mem_free(s->current.string); xx_mem_zero(&s->current, sizeof(s->current)); s->has_record = false;
    canonical = s->io.wide ? 16U : 8U;
    for (;;) {
        if (!elf_ie_work(&s->io, pd)) goto failed;
        if (!s->table.size || s->terminated) {
            if (!elf_dynamic_table_next(s, pd)) goto failed;
            if (s->finished) return false;
            if (!s->table.size) continue;
        }
        if (s->at > s->table.size || canonical > s->table.size - s->at) {
            elf_ie_error(pd, "Unterminated or truncated ELF dynamic table"); goto failed;
        }
        if (++s->emitted > ELF_IE_LIMIT || !elf_ie_read(&s->io, s->table, s->at, b, (size_t)canonical, pd)) goto failed;
        s->current.table_index = s->table_index;
        s->current.index = s->at / s->stride;
        s->current.record_offset = s->table.offset + s->at;
        s->current.record_size = canonical;
        s->current.tag = s->io.wide ? elf_ie_u64(&s->io, b) : elf_ie_u32(&s->io, b);
        s->current.value = s->io.wide ? elf_ie_u64(&s->io, b + 8U) : elf_ie_u32(&s->io, b + 4U);
        s->current.tag_name = elf_dynamic_machine_tag_name(s->io.elf->machine, s->current.tag);
        if (elf_tables_string_tag(s->io.elf->machine, s->current.tag)) {
            s->current.string = elf_ie_string(&s->io, s->strings, s->current.value, pd);
            if (!s->current.string) goto failed;
        }
        s->terminated = s->current.tag == 0U;
        /* A stride beyond the remaining table is diagnosed on the next step. */
        if (s->stride > s->table.size - s->at) s->at = s->table.size;
        else s->at += s->stride;
        s->has_record = true;
        return true;
    }
failed:
    if (pd && !pd->last_error) elf_ie_error(pd, "ELF dynamic cursor budget exceeded");
    xx_mem_free(s->current.string); s->current.string = NULL;
    s->failed = true; return false;
}

xx_elf_dynamic_state *xx_elf_create_dynamic_reading(xx_elf *elf, uint64_t table, xx_pd_struct *pd)
{
    xx_elf_dynamic_state *s = (xx_elf_dynamic_state *)xx_mem_calloc(1U, sizeof(*s));
    if (!s) { xx_pd_set_error(pd, XXFC_ERR_OUT_OF_MEMORY, "Cannot allocate ELF dynamic cursor"); return NULL; }
    s->selector = table;
    if (!elf_tables_init(&s->io, elf, pd)) s->failed = true;
    else (void)xx_elf_dynamic_move_to_next(elf, s, pd);
    return s;
}

const xx_elf_dynamic_record *xx_elf_get_current_dynamic(xx_elf *elf, xx_elf_dynamic_state *s)
{
    return s && s->io.elf == elf && s->has_record && !s->failed ? &s->current : NULL;
}

void xx_elf_free_dynamic_reading(xx_elf *elf, xx_elf_dynamic_state *s)
{
    (void)elf;
    if (!s) return;
    xx_mem_free(s->current.string); xx_mem_free(s);
}

void xx_elf_symbol_details_cleanup(xx_elf_symbol_details *r)
{
    if (!r) return;
    xx_mem_free(r->name); xx_mem_free(r->version_name); xx_mem_zero(r, sizeof(*r));
}

static bool elf_details_read(elf_ie_cursor *c, uint64_t table, uint64_t index, xx_elf_symbol_details *r, xx_pd_struct *pd)
{
    uint8_t b[24]; uint16_t version;
    xx_mem_zero(r, sizeof(*r));
    if (index >= c->symbol_count || !elf_ie_work(c, pd) ||
        !elf_ie_read(c, c->symbols, index * c->stride, b, c->wide ? 24U : 16U, pd))
        return elf_ie_error(pd, "ELF symbol index outside table");
    r->table_index = table; r->index = index;
    r->record_offset = c->symbols.offset + index * c->stride; r->record_size = c->wide ? 24U : 16U;
    r->name_offset = elf_ie_u32(c, b);
    r->info = b[c->wide ? 4U : 12U]; r->other = b[c->wide ? 5U : 13U];
    r->binding = r->info >> 4U; r->type = r->info & 15U; r->visibility = r->other & 3U;
    r->raw_section_index = elf_ie_u16(c, b + (c->wide ? 6U : 14U)); r->section_index = r->raw_section_index;
    r->value = c->wide ? elf_ie_u64(c, b + 8U) : elf_ie_u32(c, b + 4U);
    r->size = c->wide ? elf_ie_u64(c, b + 16U) : elf_ie_u32(c, b + 8U);
    if (r->raw_section_index == 0xffffU) {
        if (!c->xindex.size || !elf_ie_read(c, c->xindex, index * c->xindex_stride, b, 4U, pd))
            return elf_ie_error(pd, "Missing ELF extended symbol section index");
        r->section_index = elf_ie_u32(c, b);
    }
    r->name = elf_ie_string(c, c->strings, r->name_offset, pd);
    if (!r->name) return false;
    if (c->versym.size) {
        if (!elf_ie_read(c, c->versym, index * 2U, b, 2U, pd)) goto failed;
        r->version_index = elf_ie_u16(c, b); r->version_hidden = (r->version_index & 0x8000U) != 0U;
        version = r->version_index & 0x7fffU;
        if (version > 1U) {
            if (!c->versions || !c->versions[version].present) { elf_ie_error(pd, "Unresolved ELF symbol version index"); goto failed; }
            r->version_name = elf_ie_string(c, c->versions[version].strings, c->versions[version].name, pd);
            if (!r->version_name) goto failed;
        }
    }
    return true;
failed:
    xx_elf_symbol_details_cleanup(r); return false;
}

struct xx_elf_symbol_details_state {
    elf_ie_cursor io;
    xx_elf_symbol_details current;
    uint64_t selector, section, table_index, index, emitted;
    bool selected, have_sections, dynamic_used, has_record, failed, finished;
};

static bool elf_details_setup(elf_ie_cursor *c, uint64_t table, xx_pd_struct *pd)
{
    elf_ie_clear_table(c);
    c->done = false;
    if (table == XX_ELF_TABLE_DYNAMIC) return elf_ie_dynamic_table(c, pd);
    if (table >= c->elf->section_header_count ||
        (c->elf->section_headers[table].type != XX_ELF_SECTION_SYMTAB && c->elf->section_headers[table].type != XX_ELF_SECTION_DYNSYM))
        return elf_ie_error(pd, "Not an ELF symbol table");
    return elf_ie_section_table(c, table, pd);
}

static bool elf_details_table_next(xx_elf_symbol_details_state *s, xx_pd_struct *pd)
{
    uint64_t table;
    s->index = 0U;
    if (s->selector != XX_ELF_TABLE_ALL) {
        if (s->selected) { s->finished = true; return true; }
        s->selected = true; table = s->selector;
    } else {
        for (;;) {
            if (s->section >= s->io.elf->section_header_count) {
                if (s->have_sections || s->dynamic_used) { s->finished = true; return true; }
                s->dynamic_used = true; table = XX_ELF_TABLE_DYNAMIC; break;
            }
            table = s->section++;
            if (!elf_ie_work(&s->io, pd)) return false;
            if (s->io.elf->section_headers[table].type == XX_ELF_SECTION_SYMTAB || s->io.elf->section_headers[table].type == XX_ELF_SECTION_DYNSYM) {
                s->have_sections = true; break;
            }
        }
    }
    s->table_index = table;
    return elf_details_setup(&s->io, table, pd);
}

bool xx_elf_symbol_details_move_to_next(xx_elf *elf, xx_elf_symbol_details_state *s, xx_pd_struct *pd)
{
    if (!s || s->io.elf != elf || s->failed || s->finished) return false;
    xx_elf_symbol_details_cleanup(&s->current); s->has_record = false;
    for (;;) {
        if (!elf_ie_work(&s->io, pd)) goto failed;
        if (s->index >= s->io.symbol_count) {
            if (!elf_details_table_next(s, pd)) goto failed;
            if (s->finished) return false;
            if (!s->io.symbol_count) continue;
        }
        if (++s->emitted > ELF_IE_LIMIT) { elf_ie_error(pd, "ELF raw symbol record budget exceeded"); goto failed; }
        if (!elf_details_read(&s->io, s->table_index, s->index++, &s->current, pd)) goto failed;
        s->has_record = true; return true;
    }
failed:
    s->failed = true; return false;
}

xx_elf_symbol_details_state *xx_elf_create_symbol_details_reading(xx_elf *elf, uint64_t table, xx_pd_struct *pd)
{
    xx_elf_symbol_details_state *s = (xx_elf_symbol_details_state *)xx_mem_calloc(1U, sizeof(*s));
    if (!s) { xx_pd_set_error(pd, XXFC_ERR_OUT_OF_MEMORY, "Cannot allocate ELF raw symbol cursor"); return NULL; }
    s->selector = table;
    if (!elf_tables_init(&s->io, elf, pd)) s->failed = true;
    else (void)xx_elf_symbol_details_move_to_next(elf, s, pd);
    return s;
}

const xx_elf_symbol_details *xx_elf_get_current_symbol_details(xx_elf *elf, xx_elf_symbol_details_state *s)
{
    return s && s->io.elf == elf && s->has_record && !s->failed ? &s->current : NULL;
}

void xx_elf_free_symbol_details_reading(xx_elf *elf, xx_elf_symbol_details_state *s)
{
    (void)elf;
    if (!s) return;
    xx_elf_symbol_details_cleanup(&s->current); elf_ie_clear_table(&s->io); xx_mem_free(s);
}

bool xx_elf_read_symbol_details(xx_elf *elf, uint64_t table, uint64_t index, xx_elf_symbol_details *output, xx_pd_struct *pd)
{
    elf_ie_cursor io;
    bool result;
    if (!output || table == XX_ELF_TABLE_ALL) return elf_ie_error(pd, "Invalid ELF raw symbol request");
    if (!elf_tables_init(&io, elf, pd)) return false;
    result = elf_details_setup(&io, table, pd) && elf_details_read(&io, table, index, output, pd);
    elf_ie_clear_table(&io);
    return result;
}

bool xx_elf_get_interpreter(xx_elf *elf, char *buffer, size_t capacity, uint64_t *length, xx_pd_struct *pd)
{
    elf_ie_cursor c; uint64_t i;
    if (buffer && capacity) buffer[0] = '\0';
    if (length) *length = 0U;
    if (!buffer && capacity) return elf_ie_error(pd, "Invalid ELF interpreter buffer");
    if (!elf_tables_init(&c, elf, pd)) return false;
    for (i = 0U; i < elf->program_header_count; ++i) {
        const xx_elf_program_header *p = &elf->program_headers[i];
        elf_ie_range r; uint64_t at;
        if (!elf_ie_work(&c, pd)) return false;
        if (p->type != XX_ELF_PROGRAM_INTERP) continue;
        r.offset = p->offset; r.size = p->file_size;
        if (!elf_ie_range_valid(&c, r) || !r.size) return elf_ie_error(pd, "Invalid ELF interpreter range");
        for (at = 0U; at < r.size && at <= UINT64_C(65536);) {
            uint8_t b[256]; size_t j, amount = (size_t)(r.size - at > sizeof(b) ? sizeof(b) : r.size - at);
            if (amount > UINT64_C(65537) - at) amount = (size_t)(UINT64_C(65537) - at);
            if (!elf_ie_read(&c, r, at, b, amount, pd)) return false;
            for (j = 0U; j < amount; ++j) {
                if (buffer && capacity && at + j < capacity - 1U) { buffer[(size_t)at + j] = (char)b[j]; buffer[(size_t)at + j + 1U] = '\0'; }
                if (!b[j]) { if (length) *length = at + j; return true; }
            }
            at += amount;
        }
        return elf_ie_error(pd, "Unterminated or oversized ELF interpreter");
    }
    return elf_ie_error(pd, "ELF interpreter is absent");
}

typedef struct elf_reloc_table {
    elf_ie_range range;
    uint64_t stride, selector, symbols, target;
    uint32_t kind;
} elf_reloc_table;

struct xx_elf_relocation_state {
    elf_ie_cursor io, symbols;
    xx_elf_relocation_record current;
    elf_reloc_table table, dynamic[4];
    uint64_t selector, section, program, at, emitted, symbol_table;
    uint64_t relr_base, bitmap_base, bitmap, bitmap_record, bitmap_index, bitmap_word;
    unsigned dynamic_count, dynamic_next, bit;
    bool selected, have_sections, symbol_ready, have_base, has_record, failed, finished;
};

static bool elf_reloc_layout(xx_elf_relocation_state *s, elf_reloc_table *t, xx_pd_struct *pd)
{
    uint64_t minimum = (s->io.wide ? 8U : 4U) * (t->kind == XX_ELF_SECTION_RELA ? 3U : t->kind == XX_ELF_SECTION_REL ? 2U : 1U);
    if (!t->stride) t->stride = minimum;
    return (t->stride >= minimum && elf_ie_range_valid(&s->io, t->range) && t->range.size % t->stride == 0U &&
            t->range.size / t->stride <= ELF_IE_LIMIT) || elf_ie_error(pd, "Invalid ELF relocation table layout");
}

static bool elf_reloc_add_dynamic(xx_elf_relocation_state *s, uint64_t address, uint64_t size, uint64_t stride, uint32_t kind, uint64_t selector,
                                  bool have_address, bool have_size, xx_pd_struct *pd)
{
    elf_reloc_table *t;
    unsigned j;
    if (!have_address && !have_size) return true;
    if (have_address != have_size) return elf_ie_error(pd, "Incomplete ELF dynamic relocation table");
    if (!size) return true;
    if (s->dynamic_count >= 4U) return elf_ie_error(pd, "Invalid ELF dynamic relocation table");
    t = &s->dynamic[s->dynamic_count]; xx_mem_zero(t, sizeof(*t));
    if (!elf_ie_dynamic_range(&s->io, address, size, &t->range, pd)) return false;
    t->stride = stride; t->kind = kind; t->selector = selector; t->symbols = XX_ELF_TABLE_DYNAMIC; t->target = UINT64_MAX;
    if (!elf_reloc_layout(s, t, pd)) return false;
    for (j = 0U; j < s->dynamic_count; ++j) {
        const elf_reloc_table *p = &s->dynamic[j];
        if (p->range.offset < t->range.offset + t->range.size && t->range.offset < p->range.offset + p->range.size &&
            (p->kind != t->kind || p->stride != t->stride || (p->range.offset > t->range.offset ? p->range.offset - t->range.offset : t->range.offset - p->range.offset) % t->stride))
            return elf_ie_error(pd, "Conflicting overlapping ELF relocation tables");
    }
    ++s->dynamic_count; return true;
}

static bool elf_reloc_dynamic(xx_elf_relocation_state *s, uint64_t program, xx_pd_struct *pd)
{
    xx_elf_dynamic_state *d;
    const xx_elf_dynamic_record *r;
    uint64_t rel = 0U, relsz = 0U, relent = 0U, rela = 0U, relasz = 0U, relaent = 0U;
    uint64_t relr = 0U, relrsz = 0U, relrent = 0U, jmprel = 0U, pltsz = 0U, pltrel = 0U;
    uint64_t selector = XX_ELF_TABLE_PROGRAM | program, width = s->io.wide ? 8U : 4U;
    bool terminated = false;
    bool have_rel = false, have_relsz = false, have_rela = false, have_relasz = false;
    bool have_relr = false, have_relrsz = false, have_jmprel = false, have_pltsz = false;
    s->dynamic_count = s->dynamic_next = 0U;
    d = xx_elf_create_dynamic_reading(s->io.elf, selector, pd);
    if (!d) return false;
    while ((r = xx_elf_get_current_dynamic(s->io.elf, d)) != NULL) {
        if (!elf_ie_work(&s->io, pd)) break;
        switch (r->tag) {
            case 0U: terminated = true; break;
            case 2U: pltsz = r->value; have_pltsz = true; break;
            case 7U: rela = r->value; have_rela = true; break;
            case 8U: relasz = r->value; have_relasz = true; break;
            case 9U: relaent = r->value; break;
            case 17U: rel = r->value; have_rel = true; break;
            case 18U: relsz = r->value; have_relsz = true; break;
            case 19U: relent = r->value; break;
            case 20U: pltrel = r->value; break;
            case 23U: jmprel = r->value; have_jmprel = true; break;
            case 35U: relrsz = r->value; have_relrsz = true; break;
            case 36U: relr = r->value; have_relr = true; break;
            case 37U: relrent = r->value; break;
            default: break;
        }
        if (!xx_elf_dynamic_move_to_next(s->io.elf, d, pd)) break;
    }
    if (d->failed) terminated = false;
    xx_elf_free_dynamic_reading(s->io.elf, d);
    if (!terminated) return elf_ie_error(pd, "Invalid ELF relocation dynamic segment");
    if (!elf_reloc_add_dynamic(s, rel, relsz, relent, XX_ELF_SECTION_REL, selector, have_rel, have_relsz, pd) ||
        !elf_reloc_add_dynamic(s, rela, relasz, relaent, XX_ELF_SECTION_RELA, selector, have_rela, have_relasz, pd) ||
        !elf_reloc_add_dynamic(s, relr, relrsz, relrent, XX_ELF_SECTION_RELR, selector, have_relr, have_relrsz, pd)) return false;
    if (have_jmprel || have_pltsz) {
        if (pltrel != 7U && pltrel != 17U) return elf_ie_error(pd, "Invalid ELF DT_PLTREL");
        if (!elf_reloc_add_dynamic(s, jmprel, pltsz, width * (pltrel == 7U ? 3U : 2U), pltrel == 7U ? XX_ELF_SECTION_RELA : XX_ELF_SECTION_REL,
                                   selector, have_jmprel, have_pltsz, pd)) return false;
    }
    return true;
}

static bool elf_reloc_next_table(xx_elf_relocation_state *s, xx_pd_struct *pd)
{
    s->at = 0U; s->bitmap = 0U; s->have_base = false;
    for (;;) {
        uint64_t i;
        if (s->dynamic_next < s->dynamic_count) { s->table = s->dynamic[s->dynamic_next++]; return true; }
        if (s->selector != XX_ELF_TABLE_ALL) {
            if (s->selected) { s->finished = true; return true; }
            s->selected = true;
            if (s->selector & XX_ELF_TABLE_PROGRAM) {
                if (!elf_reloc_dynamic(s, s->selector & ~XX_ELF_TABLE_PROGRAM, pd)) return false;
                continue;
            }
            i = s->selector;
        } else {
            while (s->section < s->io.elf->section_header_count) {
                uint32_t type;
                i = s->section++;
                if (!elf_ie_work(&s->io, pd)) return false;
                type = s->io.elf->section_headers[i].type;
                if (type == XX_ELF_SECTION_REL || type == XX_ELF_SECTION_RELA || type == XX_ELF_SECTION_RELR) { s->have_sections = true; goto section_table; }
            }
            if (s->have_sections) { s->finished = true; return true; }
            while (s->program < s->io.elf->program_header_count) {
                i = s->program++;
                if (!elf_ie_work(&s->io, pd)) return false;
                if (s->io.elf->program_headers[i].type == XX_ELF_PROGRAM_DYNAMIC) {
                    if (!elf_reloc_dynamic(s, i, pd)) return false;
                    if (s->dynamic_count) break;
                }
            }
            if (s->dynamic_next < s->dynamic_count) continue;
            s->finished = true; return true;
        }
section_table:
        {
            const xx_elf_section_header *h = xx_elf_get_section_header(s->io.elf, i);
            if (!h || (h->type != XX_ELF_SECTION_REL && h->type != XX_ELF_SECTION_RELA && h->type != XX_ELF_SECTION_RELR))
                return elf_ie_error(pd, "Not an ELF relocation section");
            s->table.range = elf_ie_section(h); s->table.stride = h->entry_size; s->table.kind = h->type;
            s->table.selector = i; s->table.symbols = h->link; s->table.target = h->info ? h->info : UINT64_MAX;
            if (s->table.target != UINT64_MAX && s->table.target >= s->io.elf->section_header_count)
                return elf_ie_error(pd, "Invalid ELF relocation target section");
            return elf_reloc_layout(s, &s->table, pd);
        }
    }
}

static uint32_t elf_reloc_relative_type(uint16_t machine, bool wide)
{
    switch (machine) {
        case 3U: case 62U: return 8U;
        case 40U: return 23U;
        case 183U: return wide ? 1027U : 183U;
        case 8U: case 10U: case 243U: return 3U;
        case 2U: case 43U: case 4U: case 20U: case 21U: return 22U;
        case 42U: return 165U;
        default: return 0U;
    }
}

static bool elf_reloc_finish(xx_elf_relocation_state *s, xx_pd_struct *pd)
{
    xx_elf_relocation_record *r = &s->current;
    uint64_t i;
    if (++s->emitted > ELF_IE_LIMIT) return elf_ie_error(pd, "ELF relocation output budget exceeded");
    r->table_index = s->table.selector; r->kind = s->table.kind; r->target_section = s->table.target;
    r->type_name = xx_elf_relocation_type_name(s->io.elf->machine, r->type);
    /* RELR has no stored r_info/type. Synthesize the ABI relative type when
     * available; an unsupported architecture still has a named RELR record. */
    if (r->kind == XX_ELF_SECTION_RELR && !r->type) r->type_name = "RELR";
    if (r->target_section == UINT64_MAX && s->io.elf->type != XX_ELF_TYPE_REL) {
        for (i = 0U; i < s->io.elf->section_header_count; ++i) {
            const xx_elf_section_header *h = &s->io.elf->section_headers[i];
            if (!elf_ie_work(&s->io, pd)) return false;
            if ((h->flags & XX_ELF_SECTION_FLAG_ALLOC) && r->offset >= h->address && r->offset - h->address < h->size) {
                r->target_section = i; break;
            }
        }
    }
    if (r->symbol_index) {
        xx_elf_symbol_details symbol;
        if (!s->symbol_ready || s->symbol_table != s->table.symbols) {
            if (!elf_details_setup(&s->symbols, s->table.symbols, pd)) return false;
            s->symbol_ready = true; s->symbol_table = s->table.symbols;
        }
        if (!elf_details_read(&s->symbols, s->table.symbols, r->symbol_index, &symbol, pd)) return false;
        r->symbol_name = symbol.name; symbol.name = NULL; xx_elf_symbol_details_cleanup(&symbol);
    }
    s->has_record = true; return true;
}

bool xx_elf_relocation_move_to_next(xx_elf *elf, xx_elf_relocation_state *s, xx_pd_struct *pd)
{
    uint64_t width, maximum;
    if (!s || s->io.elf != elf || s->failed || s->finished) return false;
    xx_mem_free(s->current.symbol_name); xx_mem_zero(&s->current, sizeof(s->current)); s->has_record = false;
    width = s->io.wide ? 8U : 4U; maximum = s->io.wide ? UINT64_MAX : UINT32_MAX;
    for (;;) {
        uint8_t b[24]; uint64_t minimum, info, raw;
        xx_elf_relocation_record *r = &s->current;
        if (!elf_ie_work(&s->io, pd)) goto failed;
        if (s->bitmap) {
            while (!(s->bitmap & 1U)) { s->bitmap >>= 1U; ++s->bit; }
            r->offset = s->bitmap_base + (uint64_t)s->bit * width;
            s->bitmap >>= 1U; ++s->bit;
            r->record_offset = s->bitmap_record; r->index = s->bitmap_index; r->record_size = width;
            r->raw_word = s->bitmap_word; r->from_bitmap = true; r->type = elf_reloc_relative_type(elf->machine, s->io.wide);
            if (!elf_reloc_finish(s, pd)) goto failed;
            return true;
        }
        if (!s->table.range.size || s->at >= s->table.range.size) {
            if (!elf_reloc_next_table(s, pd)) goto failed;
            if (s->finished) return false;
            if (!s->table.range.size) continue;
        }
        /* Same-kind aligned overlaps of DT_JMPREL and DT_REL[A] describe the
         * same physical records. Only the first range emits those entries. */
        if (s->table.selector & XX_ELF_TABLE_PROGRAM) {
            unsigned j; bool duplicate = false;
            for (j = 0U; j + 1U < s->dynamic_next; ++j) {
                const elf_reloc_table *p = &s->dynamic[j]; uint64_t at = s->table.range.offset + s->at;
                if (at >= p->range.offset && at - p->range.offset < p->range.size) { duplicate = true; break; }
            }
            if (duplicate) { s->at += s->table.stride; continue; }
        }
        minimum = width * (s->table.kind == XX_ELF_SECTION_RELA ? 3U : s->table.kind == XX_ELF_SECTION_REL ? 2U : 1U);
        if (!elf_ie_read(&s->io, s->table.range, s->at, b, (size_t)minimum, pd)) goto failed;
        r->record_offset = s->table.range.offset + s->at; r->index = s->at / s->table.stride; r->record_size = minimum;
        r->offset = s->io.wide ? elf_ie_u64(&s->io, b) : elf_ie_u32(&s->io, b);
        s->at += s->table.stride;
        if (s->table.kind == XX_ELF_SECTION_RELR) {
            r->raw_word = r->offset; r->type = elf_reloc_relative_type(elf->machine, s->io.wide);
            if (r->offset & 1U) {
                uint64_t span = (width * 8U - 1U) * width;
                if (!s->have_base || span > maximum - s->relr_base) { elf_ie_error(pd, "Invalid or overflowing ELF RELR bitmap"); goto failed; }
                s->bitmap_base = s->relr_base; s->relr_base += span;
                s->bitmap = r->offset >> 1U; s->bit = 0U;
                s->bitmap_record = r->record_offset; s->bitmap_index = r->index; s->bitmap_word = r->offset;
                xx_mem_zero(r, sizeof(*r)); continue;
            }
            if (r->offset % width || r->offset > maximum - width) { elf_ie_error(pd, "Invalid or overflowing ELF RELR address"); goto failed; }
            s->relr_base = r->offset + width; s->have_base = true;
        } else {
            info = s->io.wide ? elf_ie_u64(&s->io, b + width) : elf_ie_u32(&s->io, b + width);
            r->info = info; r->symbol_index = s->io.wide ? info >> 32U : info >> 8U;
            r->type = s->io.wide ? (uint32_t)info : (uint32_t)(info & 255U);
            /* SPARC V9 stores a 24-bit type-data field above its 8-bit ID. */
            if (s->io.wide && elf->machine == 43U) r->type = (uint32_t)(info & 255U);
            if (s->io.wide && elf->machine == 8U) {
                r->symbol_index = elf_ie_u32(&s->io, b + 8U); r->special_symbol = b[12]; r->type3 = b[13]; r->type2 = b[14]; r->type = b[15];
            }
            if (s->table.kind == XX_ELF_SECTION_RELA) {
                raw = s->io.wide ? elf_ie_u64(&s->io, b + 2U * width) : elf_ie_u32(&s->io, b + 2U * width);
                r->addend = !s->io.wide ? (int64_t)(int32_t)(uint32_t)raw : raw <= INT64_MAX ? (int64_t)raw : -1 - (int64_t)(UINT64_MAX - raw);
                r->has_addend = true;
            }
        }
        if (!elf_reloc_finish(s, pd)) goto failed;
        return true;
    }
failed:
    xx_mem_free(s->current.symbol_name); s->current.symbol_name = NULL; s->failed = true; return false;
}

xx_elf_relocation_state *xx_elf_create_relocations_reading(xx_elf *elf, uint64_t table, xx_pd_struct *pd)
{
    xx_elf_relocation_state *s = (xx_elf_relocation_state *)xx_mem_calloc(1U, sizeof(*s));
    if (!s) { xx_pd_set_error(pd, XXFC_ERR_OUT_OF_MEMORY, "Cannot allocate ELF relocation cursor"); return NULL; }
    s->selector = table;
    if (!elf_tables_init(&s->io, elf, pd) || !elf_tables_init(&s->symbols, elf, pd)) s->failed = true;
    else (void)xx_elf_relocation_move_to_next(elf, s, pd);
    return s;
}

const xx_elf_relocation_record *xx_elf_get_current_relocation(xx_elf *elf, xx_elf_relocation_state *s)
{
    return s && s->io.elf == elf && s->has_record && !s->failed ? &s->current : NULL;
}

void xx_elf_free_relocations_reading(xx_elf *elf, xx_elf_relocation_state *s)
{
    (void)elf;
    if (!s) return;
    xx_mem_free(s->current.symbol_name); elf_ie_clear_table(&s->symbols); xx_mem_free(s);
}

/* The unwind index as the program header table states it, or its section. */
static bool elf_exidx_range(xx_elf *elf, elf_ie_range *range, uint64_t *address)
{
    uint64_t i;
    if (elf->machine != 40U || elf->elf_class != XX_ELF_CLASS_32) return false;
    for (i = 0U; i < elf->program_header_count; ++i) {
        const xx_elf_program_header *p = &elf->program_headers[i];
        if (p->type != XX_ELF_PROGRAM_ARM_EXIDX) continue;
        range->offset = p->offset; range->size = p->file_size; *address = p->virtual_address;
        return true;
    }
    if (elf->type == XX_ELF_TYPE_REL) return false; /* Its words wait for relocations. */
    for (i = 0U; i < elf->section_header_count; ++i) {
        const xx_elf_section_header *h = &elf->section_headers[i];
        if (h->type != XX_ELF_SECTION_ARM_EXIDX) continue;
        *range = elf_ie_section(h); *address = h->address;
        return true;
    }
    return false;
}

uint64_t xx_elf_get_number_of_arm_exidx(xx_elf *elf, xx_pd_struct *pd)
{
    elf_ie_cursor io;
    elf_ie_range range;
    uint64_t address;
    if (!elf_tables_init(&io, elf, pd) || !elf_exidx_range(elf, &range, &address) || !elf_ie_range_valid(&io, range)) return 0U;
    return range.size / 8U;
}

bool xx_elf_read_arm_exidx(xx_elf *elf, uint64_t index, xx_elf_arm_exidx_record *output, xx_pd_struct *pd)
{
    elf_ie_cursor io;
    elf_ie_range range;
    uint64_t address;
    uint8_t b[8];
    uint32_t place;
    if (!output) return elf_ie_error(pd, "Invalid ARM unwind index request");
    xx_mem_zero(output, sizeof(*output));
    if (!elf_tables_init(&io, elf, pd)) return false;
    if (!elf_exidx_range(elf, &range, &address) || !elf_ie_range_valid(&io, range) || index >= range.size / 8U)
        return elf_ie_error(pd, "ARM unwind index record outside table");
    if (!elf_ie_read(&io, range, index * 8U, b, 8U, pd)) return false;
    place = (uint32_t)(address + index * 8U);
    output->index = index;
    output->record_offset = range.offset + index * 8U;
    output->address = place;
    output->raw_function = elf_ie_u32(&io, b);
    output->raw_content = elf_ie_u32(&io, b + 4U);
    if (output->raw_function & UINT32_C(0x80000000)) return elf_ie_error(pd, "Invalid ARM unwind index function offset");
    /* prel31: bit 30 is the sign of a place-relative offset. */
    output->function = place + (output->raw_function | ((output->raw_function & UINT32_C(0x40000000)) << 1U));
    output->cannot_unwind = output->raw_content == 1U;
    output->is_inline = (output->raw_content & UINT32_C(0x80000000)) != 0U;
    if (!output->cannot_unwind && !output->is_inline)
        output->table = place + 4U + (output->raw_content | ((output->raw_content & UINT32_C(0x40000000)) << 1U));
    return true;
}

/* Names generated from the installed ELF ABI definitions. Numeric values
 * remain available for unknown/reserved or future relocations. */
const char *xx_elf_relocation_type_name(uint16_t machine, uint32_t type)
{
    switch (machine) {
        case 3U:
            switch (type) {
                case 0U: return "R_386_NONE";
                case 1U: return "R_386_32";
                case 2U: return "R_386_PC32";
                case 3U: return "R_386_GOT32";
                case 4U: return "R_386_PLT32";
                case 5U: return "R_386_COPY";
                case 6U: return "R_386_GLOB_DAT";
                case 7U: return "R_386_JMP_SLOT";
                case 8U: return "R_386_RELATIVE";
                case 9U: return "R_386_GOTOFF";
                case 10U: return "R_386_GOTPC";
                case 11U: return "R_386_32PLT";
                case 14U: return "R_386_TLS_TPOFF";
                case 15U: return "R_386_TLS_IE";
                case 16U: return "R_386_TLS_GOTIE";
                case 17U: return "R_386_TLS_LE";
                case 18U: return "R_386_TLS_GD";
                case 19U: return "R_386_TLS_LDM";
                case 20U: return "R_386_16";
                case 21U: return "R_386_PC16";
                case 22U: return "R_386_8";
                case 23U: return "R_386_PC8";
                case 24U: return "R_386_TLS_GD_32";
                case 25U: return "R_386_TLS_GD_PUSH";
                case 26U: return "R_386_TLS_GD_CALL";
                case 27U: return "R_386_TLS_GD_POP";
                case 28U: return "R_386_TLS_LDM_32";
                case 29U: return "R_386_TLS_LDM_PUSH";
                case 30U: return "R_386_TLS_LDM_CALL";
                case 31U: return "R_386_TLS_LDM_POP";
                case 32U: return "R_386_TLS_LDO_32";
                case 33U: return "R_386_TLS_IE_32";
                case 34U: return "R_386_TLS_LE_32";
                case 35U: return "R_386_TLS_DTPMOD32";
                case 36U: return "R_386_TLS_DTPOFF32";
                case 37U: return "R_386_TLS_TPOFF32";
                case 38U: return "R_386_SIZE32";
                case 39U: return "R_386_TLS_GOTDESC";
                case 40U: return "R_386_TLS_DESC_CALL";
                case 41U: return "R_386_TLS_DESC";
                case 42U: return "R_386_IRELATIVE";
                case 43U: return "R_386_GOT32X";
                default: return "Unknown";
            }
        case 62U:
            switch (type) {
                case 0U: return "R_X86_64_NONE";
                case 1U: return "R_X86_64_64";
                case 2U: return "R_X86_64_PC32";
                case 3U: return "R_X86_64_GOT32";
                case 4U: return "R_X86_64_PLT32";
                case 5U: return "R_X86_64_COPY";
                case 6U: return "R_X86_64_GLOB_DAT";
                case 7U: return "R_X86_64_JUMP_SLOT";
                case 8U: return "R_X86_64_RELATIVE";
                case 9U: return "R_X86_64_GOTPCREL";
                case 10U: return "R_X86_64_32";
                case 11U: return "R_X86_64_32S";
                case 12U: return "R_X86_64_16";
                case 13U: return "R_X86_64_PC16";
                case 14U: return "R_X86_64_8";
                case 15U: return "R_X86_64_PC8";
                case 16U: return "R_X86_64_DTPMOD64";
                case 17U: return "R_X86_64_DTPOFF64";
                case 18U: return "R_X86_64_TPOFF64";
                case 19U: return "R_X86_64_TLSGD";
                case 20U: return "R_X86_64_TLSLD";
                case 21U: return "R_X86_64_DTPOFF32";
                case 22U: return "R_X86_64_GOTTPOFF";
                case 23U: return "R_X86_64_TPOFF32";
                case 24U: return "R_X86_64_PC64";
                case 25U: return "R_X86_64_GOTOFF64";
                case 26U: return "R_X86_64_GOTPC32";
                case 27U: return "R_X86_64_GOT64";
                case 28U: return "R_X86_64_GOTPCREL64";
                case 29U: return "R_X86_64_GOTPC64";
                case 30U: return "R_X86_64_GOTPLT64";
                case 31U: return "R_X86_64_PLTOFF64";
                case 32U: return "R_X86_64_SIZE32";
                case 33U: return "R_X86_64_SIZE64";
                case 34U: return "R_X86_64_GOTPC32_TLSDESC";
                case 35U: return "R_X86_64_TLSDESC_CALL";
                case 36U: return "R_X86_64_TLSDESC";
                case 37U: return "R_X86_64_IRELATIVE";
                case 38U: return "R_X86_64_RELATIVE64";
                case 41U: return "R_X86_64_GOTPCRELX";
                case 42U: return "R_X86_64_REX_GOTPCRELX";
                default: return "Unknown";
            }
        case 40U:
            switch (type) {
                case 0U: return "R_ARM_NONE";
                case 1U: return "R_ARM_PC24";
                case 2U: return "R_ARM_ABS32";
                case 3U: return "R_ARM_REL32";
                case 4U: return "R_ARM_PC13";
                case 5U: return "R_ARM_ABS16";
                case 6U: return "R_ARM_ABS12";
                case 7U: return "R_ARM_THM_ABS5";
                case 8U: return "R_ARM_ABS8";
                case 9U: return "R_ARM_SBREL32";
                case 10U: return "R_ARM_THM_PC22";
                case 11U: return "R_ARM_THM_PC8";
                case 12U: return "R_ARM_AMP_VCALL9";
                case 13U: return "R_ARM_SWI24";
                case 14U: return "R_ARM_THM_SWI8";
                case 15U: return "R_ARM_XPC25";
                case 16U: return "R_ARM_THM_XPC22";
                case 17U: return "R_ARM_TLS_DTPMOD32";
                case 18U: return "R_ARM_TLS_DTPOFF32";
                case 19U: return "R_ARM_TLS_TPOFF32";
                case 20U: return "R_ARM_COPY";
                case 21U: return "R_ARM_GLOB_DAT";
                case 22U: return "R_ARM_JUMP_SLOT";
                case 23U: return "R_ARM_RELATIVE";
                case 24U: return "R_ARM_GOTOFF";
                case 25U: return "R_ARM_GOTPC";
                case 26U: return "R_ARM_GOT32";
                case 27U: return "R_ARM_PLT32";
                case 28U: return "R_ARM_CALL";
                case 29U: return "R_ARM_JUMP24";
                case 30U: return "R_ARM_THM_JUMP24";
                case 31U: return "R_ARM_BASE_ABS";
                case 32U: return "R_ARM_ALU_PCREL_7_0";
                case 33U: return "R_ARM_ALU_PCREL_15_8";
                case 34U: return "R_ARM_ALU_PCREL_23_15";
                case 35U: return "R_ARM_LDR_SBREL_11_0";
                case 36U: return "R_ARM_ALU_SBREL_19_12";
                case 37U: return "R_ARM_ALU_SBREL_27_20";
                case 38U: return "R_ARM_TARGET1";
                case 39U: return "R_ARM_SBREL31";
                case 40U: return "R_ARM_V4BX";
                case 41U: return "R_ARM_TARGET2";
                case 42U: return "R_ARM_PREL31";
                case 43U: return "R_ARM_MOVW_ABS_NC";
                case 44U: return "R_ARM_MOVT_ABS";
                case 45U: return "R_ARM_MOVW_PREL_NC";
                case 46U: return "R_ARM_MOVT_PREL";
                case 47U: return "R_ARM_THM_MOVW_ABS_NC";
                case 48U: return "R_ARM_THM_MOVT_ABS";
                case 49U: return "R_ARM_THM_MOVW_PREL_NC";
                case 50U: return "R_ARM_THM_MOVT_PREL";
                case 51U: return "R_ARM_THM_JUMP19";
                case 52U: return "R_ARM_THM_JUMP6";
                case 53U: return "R_ARM_THM_ALU_PREL_11_0";
                case 54U: return "R_ARM_THM_PC12";
                case 55U: return "R_ARM_ABS32_NOI";
                case 56U: return "R_ARM_REL32_NOI";
                case 57U: return "R_ARM_ALU_PC_G0_NC";
                case 58U: return "R_ARM_ALU_PC_G0";
                case 59U: return "R_ARM_ALU_PC_G1_NC";
                case 60U: return "R_ARM_ALU_PC_G1";
                case 61U: return "R_ARM_ALU_PC_G2";
                case 62U: return "R_ARM_LDR_PC_G1";
                case 63U: return "R_ARM_LDR_PC_G2";
                case 64U: return "R_ARM_LDRS_PC_G0";
                case 65U: return "R_ARM_LDRS_PC_G1";
                case 66U: return "R_ARM_LDRS_PC_G2";
                case 67U: return "R_ARM_LDC_PC_G0";
                case 68U: return "R_ARM_LDC_PC_G1";
                case 69U: return "R_ARM_LDC_PC_G2";
                case 70U: return "R_ARM_ALU_SB_G0_NC";
                case 71U: return "R_ARM_ALU_SB_G0";
                case 72U: return "R_ARM_ALU_SB_G1_NC";
                case 73U: return "R_ARM_ALU_SB_G1";
                case 74U: return "R_ARM_ALU_SB_G2";
                case 75U: return "R_ARM_LDR_SB_G0";
                case 76U: return "R_ARM_LDR_SB_G1";
                case 77U: return "R_ARM_LDR_SB_G2";
                case 78U: return "R_ARM_LDRS_SB_G0";
                case 79U: return "R_ARM_LDRS_SB_G1";
                case 80U: return "R_ARM_LDRS_SB_G2";
                case 81U: return "R_ARM_LDC_SB_G0";
                case 82U: return "R_ARM_LDC_SB_G1";
                case 83U: return "R_ARM_LDC_SB_G2";
                case 84U: return "R_ARM_MOVW_BREL_NC";
                case 85U: return "R_ARM_MOVT_BREL";
                case 86U: return "R_ARM_MOVW_BREL";
                case 87U: return "R_ARM_THM_MOVW_BREL_NC";
                case 88U: return "R_ARM_THM_MOVT_BREL";
                case 89U: return "R_ARM_THM_MOVW_BREL";
                case 90U: return "R_ARM_TLS_GOTDESC";
                case 91U: return "R_ARM_TLS_CALL";
                case 92U: return "R_ARM_TLS_DESCSEQ";
                case 93U: return "R_ARM_THM_TLS_CALL";
                case 94U: return "R_ARM_PLT32_ABS";
                case 95U: return "R_ARM_GOT_ABS";
                case 96U: return "R_ARM_GOT_PREL";
                case 97U: return "R_ARM_GOT_BREL12";
                case 98U: return "R_ARM_GOTOFF12";
                case 99U: return "R_ARM_GOTRELAX";
                case 100U: return "R_ARM_GNU_VTENTRY";
                case 101U: return "R_ARM_GNU_VTINHERIT";
                case 102U: return "R_ARM_THM_PC11";
                case 103U: return "R_ARM_THM_PC9";
                case 104U: return "R_ARM_TLS_GD32";
                case 105U: return "R_ARM_TLS_LDM32";
                case 106U: return "R_ARM_TLS_LDO32";
                case 107U: return "R_ARM_TLS_IE32";
                case 108U: return "R_ARM_TLS_LE32";
                case 109U: return "R_ARM_TLS_LDO12";
                case 110U: return "R_ARM_TLS_LE12";
                case 111U: return "R_ARM_TLS_IE12GP";
                case 128U: return "R_ARM_ME_TOO";
                case 129U: return "R_ARM_THM_TLS_DESCSEQ";
                case 130U: return "R_ARM_THM_TLS_DESCSEQ32";
                case 131U: return "R_ARM_THM_GOT_BREL12";
                case 160U: return "R_ARM_IRELATIVE";
                case 249U: return "R_ARM_RXPC25";
                case 250U: return "R_ARM_RSBREL32";
                case 251U: return "R_ARM_THM_RPC22";
                case 252U: return "R_ARM_RREL32";
                case 253U: return "R_ARM_RABS22";
                case 254U: return "R_ARM_RPC24";
                case 255U: return "R_ARM_RBASE";
                default: return "Unknown";
            }
        case 183U:
            switch (type) {
                case 0U: return "R_AARCH64_NONE";
                case 1U: return "R_AARCH64_P32_ABS32";
                case 180U: return "R_AARCH64_P32_COPY";
                case 181U: return "R_AARCH64_P32_GLOB_DAT";
                case 182U: return "R_AARCH64_P32_JUMP_SLOT";
                case 183U: return "R_AARCH64_P32_RELATIVE";
                case 184U: return "R_AARCH64_P32_TLS_DTPMOD";
                case 185U: return "R_AARCH64_P32_TLS_DTPREL";
                case 186U: return "R_AARCH64_P32_TLS_TPREL";
                case 187U: return "R_AARCH64_P32_TLSDESC";
                case 188U: return "R_AARCH64_P32_IRELATIVE";
                case 257U: return "R_AARCH64_ABS64";
                case 258U: return "R_AARCH64_ABS32";
                case 259U: return "R_AARCH64_ABS16";
                case 260U: return "R_AARCH64_PREL64";
                case 261U: return "R_AARCH64_PREL32";
                case 262U: return "R_AARCH64_PREL16";
                case 263U: return "R_AARCH64_MOVW_UABS_G0";
                case 264U: return "R_AARCH64_MOVW_UABS_G0_NC";
                case 265U: return "R_AARCH64_MOVW_UABS_G1";
                case 266U: return "R_AARCH64_MOVW_UABS_G1_NC";
                case 267U: return "R_AARCH64_MOVW_UABS_G2";
                case 268U: return "R_AARCH64_MOVW_UABS_G2_NC";
                case 269U: return "R_AARCH64_MOVW_UABS_G3";
                case 270U: return "R_AARCH64_MOVW_SABS_G0";
                case 271U: return "R_AARCH64_MOVW_SABS_G1";
                case 272U: return "R_AARCH64_MOVW_SABS_G2";
                case 273U: return "R_AARCH64_LD_PREL_LO19";
                case 274U: return "R_AARCH64_ADR_PREL_LO21";
                case 275U: return "R_AARCH64_ADR_PREL_PG_HI21";
                case 276U: return "R_AARCH64_ADR_PREL_PG_HI21_NC";
                case 277U: return "R_AARCH64_ADD_ABS_LO12_NC";
                case 278U: return "R_AARCH64_LDST8_ABS_LO12_NC";
                case 279U: return "R_AARCH64_TSTBR14";
                case 280U: return "R_AARCH64_CONDBR19";
                case 282U: return "R_AARCH64_JUMP26";
                case 283U: return "R_AARCH64_CALL26";
                case 284U: return "R_AARCH64_LDST16_ABS_LO12_NC";
                case 285U: return "R_AARCH64_LDST32_ABS_LO12_NC";
                case 286U: return "R_AARCH64_LDST64_ABS_LO12_NC";
                case 287U: return "R_AARCH64_MOVW_PREL_G0";
                case 288U: return "R_AARCH64_MOVW_PREL_G0_NC";
                case 289U: return "R_AARCH64_MOVW_PREL_G1";
                case 290U: return "R_AARCH64_MOVW_PREL_G1_NC";
                case 291U: return "R_AARCH64_MOVW_PREL_G2";
                case 292U: return "R_AARCH64_MOVW_PREL_G2_NC";
                case 293U: return "R_AARCH64_MOVW_PREL_G3";
                case 299U: return "R_AARCH64_LDST128_ABS_LO12_NC";
                case 300U: return "R_AARCH64_MOVW_GOTOFF_G0";
                case 301U: return "R_AARCH64_MOVW_GOTOFF_G0_NC";
                case 302U: return "R_AARCH64_MOVW_GOTOFF_G1";
                case 303U: return "R_AARCH64_MOVW_GOTOFF_G1_NC";
                case 304U: return "R_AARCH64_MOVW_GOTOFF_G2";
                case 305U: return "R_AARCH64_MOVW_GOTOFF_G2_NC";
                case 306U: return "R_AARCH64_MOVW_GOTOFF_G3";
                case 307U: return "R_AARCH64_GOTREL64";
                case 308U: return "R_AARCH64_GOTREL32";
                case 309U: return "R_AARCH64_GOT_LD_PREL19";
                case 310U: return "R_AARCH64_LD64_GOTOFF_LO15";
                case 311U: return "R_AARCH64_ADR_GOT_PAGE";
                case 312U: return "R_AARCH64_LD64_GOT_LO12_NC";
                case 313U: return "R_AARCH64_LD64_GOTPAGE_LO15";
                case 512U: return "R_AARCH64_TLSGD_ADR_PREL21";
                case 513U: return "R_AARCH64_TLSGD_ADR_PAGE21";
                case 514U: return "R_AARCH64_TLSGD_ADD_LO12_NC";
                case 515U: return "R_AARCH64_TLSGD_MOVW_G1";
                case 516U: return "R_AARCH64_TLSGD_MOVW_G0_NC";
                case 517U: return "R_AARCH64_TLSLD_ADR_PREL21";
                case 518U: return "R_AARCH64_TLSLD_ADR_PAGE21";
                case 519U: return "R_AARCH64_TLSLD_ADD_LO12_NC";
                case 520U: return "R_AARCH64_TLSLD_MOVW_G1";
                case 521U: return "R_AARCH64_TLSLD_MOVW_G0_NC";
                case 522U: return "R_AARCH64_TLSLD_LD_PREL19";
                case 523U: return "R_AARCH64_TLSLD_MOVW_DTPREL_G2";
                case 524U: return "R_AARCH64_TLSLD_MOVW_DTPREL_G1";
                case 525U: return "R_AARCH64_TLSLD_MOVW_DTPREL_G1_NC";
                case 526U: return "R_AARCH64_TLSLD_MOVW_DTPREL_G0";
                case 527U: return "R_AARCH64_TLSLD_MOVW_DTPREL_G0_NC";
                case 528U: return "R_AARCH64_TLSLD_ADD_DTPREL_HI12";
                case 529U: return "R_AARCH64_TLSLD_ADD_DTPREL_LO12";
                case 530U: return "R_AARCH64_TLSLD_ADD_DTPREL_LO12_NC";
                case 531U: return "R_AARCH64_TLSLD_LDST8_DTPREL_LO12";
                case 532U: return "R_AARCH64_TLSLD_LDST8_DTPREL_LO12_NC";
                case 533U: return "R_AARCH64_TLSLD_LDST16_DTPREL_LO12";
                case 534U: return "R_AARCH64_TLSLD_LDST16_DTPREL_LO12_NC";
                case 535U: return "R_AARCH64_TLSLD_LDST32_DTPREL_LO12";
                case 536U: return "R_AARCH64_TLSLD_LDST32_DTPREL_LO12_NC";
                case 537U: return "R_AARCH64_TLSLD_LDST64_DTPREL_LO12";
                case 538U: return "R_AARCH64_TLSLD_LDST64_DTPREL_LO12_NC";
                case 539U: return "R_AARCH64_TLSIE_MOVW_GOTTPREL_G1";
                case 540U: return "R_AARCH64_TLSIE_MOVW_GOTTPREL_G0_NC";
                case 541U: return "R_AARCH64_TLSIE_ADR_GOTTPREL_PAGE21";
                case 542U: return "R_AARCH64_TLSIE_LD64_GOTTPREL_LO12_NC";
                case 543U: return "R_AARCH64_TLSIE_LD_GOTTPREL_PREL19";
                case 544U: return "R_AARCH64_TLSLE_MOVW_TPREL_G2";
                case 545U: return "R_AARCH64_TLSLE_MOVW_TPREL_G1";
                case 546U: return "R_AARCH64_TLSLE_MOVW_TPREL_G1_NC";
                case 547U: return "R_AARCH64_TLSLE_MOVW_TPREL_G0";
                case 548U: return "R_AARCH64_TLSLE_MOVW_TPREL_G0_NC";
                case 549U: return "R_AARCH64_TLSLE_ADD_TPREL_HI12";
                case 550U: return "R_AARCH64_TLSLE_ADD_TPREL_LO12";
                case 551U: return "R_AARCH64_TLSLE_ADD_TPREL_LO12_NC";
                case 552U: return "R_AARCH64_TLSLE_LDST8_TPREL_LO12";
                case 553U: return "R_AARCH64_TLSLE_LDST8_TPREL_LO12_NC";
                case 554U: return "R_AARCH64_TLSLE_LDST16_TPREL_LO12";
                case 555U: return "R_AARCH64_TLSLE_LDST16_TPREL_LO12_NC";
                case 556U: return "R_AARCH64_TLSLE_LDST32_TPREL_LO12";
                case 557U: return "R_AARCH64_TLSLE_LDST32_TPREL_LO12_NC";
                case 558U: return "R_AARCH64_TLSLE_LDST64_TPREL_LO12";
                case 559U: return "R_AARCH64_TLSLE_LDST64_TPREL_LO12_NC";
                case 560U: return "R_AARCH64_TLSDESC_LD_PREL19";
                case 561U: return "R_AARCH64_TLSDESC_ADR_PREL21";
                case 562U: return "R_AARCH64_TLSDESC_ADR_PAGE21";
                case 563U: return "R_AARCH64_TLSDESC_LD64_LO12";
                case 564U: return "R_AARCH64_TLSDESC_ADD_LO12";
                case 565U: return "R_AARCH64_TLSDESC_OFF_G1";
                case 566U: return "R_AARCH64_TLSDESC_OFF_G0_NC";
                case 567U: return "R_AARCH64_TLSDESC_LDR";
                case 568U: return "R_AARCH64_TLSDESC_ADD";
                case 569U: return "R_AARCH64_TLSDESC_CALL";
                case 570U: return "R_AARCH64_TLSLE_LDST128_TPREL_LO12";
                case 571U: return "R_AARCH64_TLSLE_LDST128_TPREL_LO12_NC";
                case 572U: return "R_AARCH64_TLSLD_LDST128_DTPREL_LO12";
                case 573U: return "R_AARCH64_TLSLD_LDST128_DTPREL_LO12_NC";
                case 1024U: return "R_AARCH64_COPY";
                case 1025U: return "R_AARCH64_GLOB_DAT";
                case 1026U: return "R_AARCH64_JUMP_SLOT";
                case 1027U: return "R_AARCH64_RELATIVE";
                case 1028U: return "R_AARCH64_TLS_DTPMOD";
                case 1029U: return "R_AARCH64_TLS_DTPREL";
                case 1030U: return "R_AARCH64_TLS_TPREL";
                case 1031U: return "R_AARCH64_TLSDESC";
                case 1032U: return "R_AARCH64_IRELATIVE";
                default: return "Unknown";
            }
        case 8U:
            switch (type) {
                case 0U: return "R_MIPS_NONE";
                case 1U: return "R_MIPS_16";
                case 2U: return "R_MIPS_32";
                case 3U: return "R_MIPS_REL32";
                case 4U: return "R_MIPS_26";
                case 5U: return "R_MIPS_HI16";
                case 6U: return "R_MIPS_LO16";
                case 7U: return "R_MIPS_GPREL16";
                case 8U: return "R_MIPS_LITERAL";
                case 9U: return "R_MIPS_GOT16";
                case 10U: return "R_MIPS_PC16";
                case 11U: return "R_MIPS_CALL16";
                case 12U: return "R_MIPS_GPREL32";
                case 16U: return "R_MIPS_SHIFT5";
                case 17U: return "R_MIPS_SHIFT6";
                case 18U: return "R_MIPS_64";
                case 19U: return "R_MIPS_GOT_DISP";
                case 20U: return "R_MIPS_GOT_PAGE";
                case 21U: return "R_MIPS_GOT_OFST";
                case 22U: return "R_MIPS_GOT_HI16";
                case 23U: return "R_MIPS_GOT_LO16";
                case 24U: return "R_MIPS_SUB";
                case 25U: return "R_MIPS_INSERT_A";
                case 26U: return "R_MIPS_INSERT_B";
                case 27U: return "R_MIPS_DELETE";
                case 28U: return "R_MIPS_HIGHER";
                case 29U: return "R_MIPS_HIGHEST";
                case 30U: return "R_MIPS_CALL_HI16";
                case 31U: return "R_MIPS_CALL_LO16";
                case 32U: return "R_MIPS_SCN_DISP";
                case 33U: return "R_MIPS_REL16";
                case 34U: return "R_MIPS_ADD_IMMEDIATE";
                case 35U: return "R_MIPS_PJUMP";
                case 36U: return "R_MIPS_RELGOT";
                case 37U: return "R_MIPS_JALR";
                case 38U: return "R_MIPS_TLS_DTPMOD32";
                case 39U: return "R_MIPS_TLS_DTPREL32";
                case 40U: return "R_MIPS_TLS_DTPMOD64";
                case 41U: return "R_MIPS_TLS_DTPREL64";
                case 42U: return "R_MIPS_TLS_GD";
                case 43U: return "R_MIPS_TLS_LDM";
                case 44U: return "R_MIPS_TLS_DTPREL_HI16";
                case 45U: return "R_MIPS_TLS_DTPREL_LO16";
                case 46U: return "R_MIPS_TLS_GOTTPREL";
                case 47U: return "R_MIPS_TLS_TPREL32";
                case 48U: return "R_MIPS_TLS_TPREL64";
                case 49U: return "R_MIPS_TLS_TPREL_HI16";
                case 50U: return "R_MIPS_TLS_TPREL_LO16";
                case 51U: return "R_MIPS_GLOB_DAT";
                case 60U: return "R_MIPS_PC21_S2";
                case 61U: return "R_MIPS_PC26_S2";
                case 62U: return "R_MIPS_PC18_S3";
                case 63U: return "R_MIPS_PC19_S2";
                case 64U: return "R_MIPS_PCHI16";
                case 65U: return "R_MIPS_PCLO16";
                case 126U: return "R_MIPS_COPY";
                case 127U: return "R_MIPS_JUMP_SLOT";
                case 128U: return "R_MIPS_RELATIVE";
                case 248U: return "R_MIPS_PC32";
                case 249U: return "R_MIPS_EH";
                case 250U: return "R_MIPS_GNU_REL16_S2";
                case 253U: return "R_MIPS_GNU_VTINHERIT";
                case 254U: return "R_MIPS_GNU_VTENTRY";
                default: return "Unknown";
            }
        case 10U:
            switch (type) {
                case 0U: return "R_MIPS_NONE";
                case 1U: return "R_MIPS_16";
                case 2U: return "R_MIPS_32";
                case 3U: return "R_MIPS_REL32";
                case 4U: return "R_MIPS_26";
                case 5U: return "R_MIPS_HI16";
                case 6U: return "R_MIPS_LO16";
                case 7U: return "R_MIPS_GPREL16";
                case 8U: return "R_MIPS_LITERAL";
                case 9U: return "R_MIPS_GOT16";
                case 10U: return "R_MIPS_PC16";
                case 11U: return "R_MIPS_CALL16";
                case 12U: return "R_MIPS_GPREL32";
                case 16U: return "R_MIPS_SHIFT5";
                case 17U: return "R_MIPS_SHIFT6";
                case 18U: return "R_MIPS_64";
                case 19U: return "R_MIPS_GOT_DISP";
                case 20U: return "R_MIPS_GOT_PAGE";
                case 21U: return "R_MIPS_GOT_OFST";
                case 22U: return "R_MIPS_GOT_HI16";
                case 23U: return "R_MIPS_GOT_LO16";
                case 24U: return "R_MIPS_SUB";
                case 25U: return "R_MIPS_INSERT_A";
                case 26U: return "R_MIPS_INSERT_B";
                case 27U: return "R_MIPS_DELETE";
                case 28U: return "R_MIPS_HIGHER";
                case 29U: return "R_MIPS_HIGHEST";
                case 30U: return "R_MIPS_CALL_HI16";
                case 31U: return "R_MIPS_CALL_LO16";
                case 32U: return "R_MIPS_SCN_DISP";
                case 33U: return "R_MIPS_REL16";
                case 34U: return "R_MIPS_ADD_IMMEDIATE";
                case 35U: return "R_MIPS_PJUMP";
                case 36U: return "R_MIPS_RELGOT";
                case 37U: return "R_MIPS_JALR";
                case 38U: return "R_MIPS_TLS_DTPMOD32";
                case 39U: return "R_MIPS_TLS_DTPREL32";
                case 40U: return "R_MIPS_TLS_DTPMOD64";
                case 41U: return "R_MIPS_TLS_DTPREL64";
                case 42U: return "R_MIPS_TLS_GD";
                case 43U: return "R_MIPS_TLS_LDM";
                case 44U: return "R_MIPS_TLS_DTPREL_HI16";
                case 45U: return "R_MIPS_TLS_DTPREL_LO16";
                case 46U: return "R_MIPS_TLS_GOTTPREL";
                case 47U: return "R_MIPS_TLS_TPREL32";
                case 48U: return "R_MIPS_TLS_TPREL64";
                case 49U: return "R_MIPS_TLS_TPREL_HI16";
                case 50U: return "R_MIPS_TLS_TPREL_LO16";
                case 51U: return "R_MIPS_GLOB_DAT";
                case 60U: return "R_MIPS_PC21_S2";
                case 61U: return "R_MIPS_PC26_S2";
                case 62U: return "R_MIPS_PC18_S3";
                case 63U: return "R_MIPS_PC19_S2";
                case 64U: return "R_MIPS_PCHI16";
                case 65U: return "R_MIPS_PCLO16";
                case 126U: return "R_MIPS_COPY";
                case 127U: return "R_MIPS_JUMP_SLOT";
                case 128U: return "R_MIPS_RELATIVE";
                case 248U: return "R_MIPS_PC32";
                case 249U: return "R_MIPS_EH";
                case 250U: return "R_MIPS_GNU_REL16_S2";
                case 253U: return "R_MIPS_GNU_VTINHERIT";
                case 254U: return "R_MIPS_GNU_VTENTRY";
                default: return "Unknown";
            }
        case 20U:
            switch (type) {
                case 0U: return "R_PPC_NONE";
                case 1U: return "R_PPC_ADDR32";
                case 2U: return "R_PPC_ADDR24";
                case 3U: return "R_PPC_ADDR16";
                case 4U: return "R_PPC_ADDR16_LO";
                case 5U: return "R_PPC_ADDR16_HI";
                case 6U: return "R_PPC_ADDR16_HA";
                case 7U: return "R_PPC_ADDR14";
                case 8U: return "R_PPC_ADDR14_BRTAKEN";
                case 9U: return "R_PPC_ADDR14_BRNTAKEN";
                case 10U: return "R_PPC_REL24";
                case 11U: return "R_PPC_REL14";
                case 12U: return "R_PPC_REL14_BRTAKEN";
                case 13U: return "R_PPC_REL14_BRNTAKEN";
                case 14U: return "R_PPC_GOT16";
                case 15U: return "R_PPC_GOT16_LO";
                case 16U: return "R_PPC_GOT16_HI";
                case 17U: return "R_PPC_GOT16_HA";
                case 18U: return "R_PPC_PLTREL24";
                case 19U: return "R_PPC_COPY";
                case 20U: return "R_PPC_GLOB_DAT";
                case 21U: return "R_PPC_JMP_SLOT";
                case 22U: return "R_PPC_RELATIVE";
                case 23U: return "R_PPC_LOCAL24PC";
                case 24U: return "R_PPC_UADDR32";
                case 25U: return "R_PPC_UADDR16";
                case 26U: return "R_PPC_REL32";
                case 27U: return "R_PPC_PLT32";
                case 28U: return "R_PPC_PLTREL32";
                case 29U: return "R_PPC_PLT16_LO";
                case 30U: return "R_PPC_PLT16_HI";
                case 31U: return "R_PPC_PLT16_HA";
                case 32U: return "R_PPC_SDAREL16";
                case 33U: return "R_PPC_SECTOFF";
                case 34U: return "R_PPC_SECTOFF_LO";
                case 35U: return "R_PPC_SECTOFF_HI";
                case 36U: return "R_PPC_SECTOFF_HA";
                case 67U: return "R_PPC_TLS";
                case 68U: return "R_PPC_DTPMOD32";
                case 69U: return "R_PPC_TPREL16";
                case 70U: return "R_PPC_TPREL16_LO";
                case 71U: return "R_PPC_TPREL16_HI";
                case 72U: return "R_PPC_TPREL16_HA";
                case 73U: return "R_PPC_TPREL32";
                case 74U: return "R_PPC_DTPREL16";
                case 75U: return "R_PPC_DTPREL16_LO";
                case 76U: return "R_PPC_DTPREL16_HI";
                case 77U: return "R_PPC_DTPREL16_HA";
                case 78U: return "R_PPC_DTPREL32";
                case 79U: return "R_PPC_GOT_TLSGD16";
                case 80U: return "R_PPC_GOT_TLSGD16_LO";
                case 81U: return "R_PPC_GOT_TLSGD16_HI";
                case 82U: return "R_PPC_GOT_TLSGD16_HA";
                case 83U: return "R_PPC_GOT_TLSLD16";
                case 84U: return "R_PPC_GOT_TLSLD16_LO";
                case 85U: return "R_PPC_GOT_TLSLD16_HI";
                case 86U: return "R_PPC_GOT_TLSLD16_HA";
                case 87U: return "R_PPC_GOT_TPREL16";
                case 88U: return "R_PPC_GOT_TPREL16_LO";
                case 89U: return "R_PPC_GOT_TPREL16_HI";
                case 90U: return "R_PPC_GOT_TPREL16_HA";
                case 91U: return "R_PPC_GOT_DTPREL16";
                case 92U: return "R_PPC_GOT_DTPREL16_LO";
                case 93U: return "R_PPC_GOT_DTPREL16_HI";
                case 94U: return "R_PPC_GOT_DTPREL16_HA";
                case 95U: return "R_PPC_TLSGD";
                case 96U: return "R_PPC_TLSLD";
                case 101U: return "R_PPC_EMB_NADDR32";
                case 102U: return "R_PPC_EMB_NADDR16";
                case 103U: return "R_PPC_EMB_NADDR16_LO";
                case 104U: return "R_PPC_EMB_NADDR16_HI";
                case 105U: return "R_PPC_EMB_NADDR16_HA";
                case 106U: return "R_PPC_EMB_SDAI16";
                case 107U: return "R_PPC_EMB_SDA2I16";
                case 108U: return "R_PPC_EMB_SDA2REL";
                case 109U: return "R_PPC_EMB_SDA21";
                case 110U: return "R_PPC_EMB_MRKREF";
                case 111U: return "R_PPC_EMB_RELSEC16";
                case 112U: return "R_PPC_EMB_RELST_LO";
                case 113U: return "R_PPC_EMB_RELST_HI";
                case 114U: return "R_PPC_EMB_RELST_HA";
                case 115U: return "R_PPC_EMB_BIT_FLD";
                case 116U: return "R_PPC_EMB_RELSDA";
                case 180U: return "R_PPC_DIAB_SDA21_LO";
                case 181U: return "R_PPC_DIAB_SDA21_HI";
                case 182U: return "R_PPC_DIAB_SDA21_HA";
                case 183U: return "R_PPC_DIAB_RELSDA_LO";
                case 184U: return "R_PPC_DIAB_RELSDA_HI";
                case 185U: return "R_PPC_DIAB_RELSDA_HA";
                case 248U: return "R_PPC_IRELATIVE";
                case 249U: return "R_PPC_REL16";
                case 250U: return "R_PPC_REL16_LO";
                case 251U: return "R_PPC_REL16_HI";
                case 252U: return "R_PPC_REL16_HA";
                case 255U: return "R_PPC_TOC16";
                default: return "Unknown";
            }
        case 21U:
            switch (type) {
                case 0U: return "R_PPC64_NONE";
                case 1U: return "R_PPC64_ADDR32";
                case 2U: return "R_PPC64_ADDR24";
                case 3U: return "R_PPC64_ADDR16";
                case 4U: return "R_PPC64_ADDR16_LO";
                case 5U: return "R_PPC64_ADDR16_HI";
                case 6U: return "R_PPC64_ADDR16_HA";
                case 7U: return "R_PPC64_ADDR14";
                case 8U: return "R_PPC64_ADDR14_BRTAKEN";
                case 9U: return "R_PPC64_ADDR14_BRNTAKEN";
                case 10U: return "R_PPC64_REL24";
                case 11U: return "R_PPC64_REL14";
                case 12U: return "R_PPC64_REL14_BRTAKEN";
                case 13U: return "R_PPC64_REL14_BRNTAKEN";
                case 14U: return "R_PPC64_GOT16";
                case 15U: return "R_PPC64_GOT16_LO";
                case 16U: return "R_PPC64_GOT16_HI";
                case 17U: return "R_PPC64_GOT16_HA";
                case 19U: return "R_PPC64_COPY";
                case 20U: return "R_PPC64_GLOB_DAT";
                case 21U: return "R_PPC64_JMP_SLOT";
                case 22U: return "R_PPC64_RELATIVE";
                case 24U: return "R_PPC64_UADDR32";
                case 25U: return "R_PPC64_UADDR16";
                case 26U: return "R_PPC64_REL32";
                case 27U: return "R_PPC64_PLT32";
                case 28U: return "R_PPC64_PLTREL32";
                case 29U: return "R_PPC64_PLT16_LO";
                case 30U: return "R_PPC64_PLT16_HI";
                case 31U: return "R_PPC64_PLT16_HA";
                case 33U: return "R_PPC64_SECTOFF";
                case 34U: return "R_PPC64_SECTOFF_LO";
                case 35U: return "R_PPC64_SECTOFF_HI";
                case 36U: return "R_PPC64_SECTOFF_HA";
                case 37U: return "R_PPC64_ADDR30";
                case 38U: return "R_PPC64_ADDR64";
                case 39U: return "R_PPC64_ADDR16_HIGHER";
                case 40U: return "R_PPC64_ADDR16_HIGHERA";
                case 41U: return "R_PPC64_ADDR16_HIGHEST";
                case 42U: return "R_PPC64_ADDR16_HIGHESTA";
                case 43U: return "R_PPC64_UADDR64";
                case 44U: return "R_PPC64_REL64";
                case 45U: return "R_PPC64_PLT64";
                case 46U: return "R_PPC64_PLTREL64";
                case 47U: return "R_PPC64_TOC16";
                case 48U: return "R_PPC64_TOC16_LO";
                case 49U: return "R_PPC64_TOC16_HI";
                case 50U: return "R_PPC64_TOC16_HA";
                case 51U: return "R_PPC64_TOC";
                case 52U: return "R_PPC64_PLTGOT16";
                case 53U: return "R_PPC64_PLTGOT16_LO";
                case 54U: return "R_PPC64_PLTGOT16_HI";
                case 55U: return "R_PPC64_PLTGOT16_HA";
                case 56U: return "R_PPC64_ADDR16_DS";
                case 57U: return "R_PPC64_ADDR16_LO_DS";
                case 58U: return "R_PPC64_GOT16_DS";
                case 59U: return "R_PPC64_GOT16_LO_DS";
                case 60U: return "R_PPC64_PLT16_LO_DS";
                case 61U: return "R_PPC64_SECTOFF_DS";
                case 62U: return "R_PPC64_SECTOFF_LO_DS";
                case 63U: return "R_PPC64_TOC16_DS";
                case 64U: return "R_PPC64_TOC16_LO_DS";
                case 65U: return "R_PPC64_PLTGOT16_DS";
                case 66U: return "R_PPC64_PLTGOT16_LO_DS";
                case 67U: return "R_PPC64_TLS";
                case 68U: return "R_PPC64_DTPMOD64";
                case 69U: return "R_PPC64_TPREL16";
                case 70U: return "R_PPC64_TPREL16_LO";
                case 71U: return "R_PPC64_TPREL16_HI";
                case 72U: return "R_PPC64_TPREL16_HA";
                case 73U: return "R_PPC64_TPREL64";
                case 74U: return "R_PPC64_DTPREL16";
                case 75U: return "R_PPC64_DTPREL16_LO";
                case 76U: return "R_PPC64_DTPREL16_HI";
                case 77U: return "R_PPC64_DTPREL16_HA";
                case 78U: return "R_PPC64_DTPREL64";
                case 79U: return "R_PPC64_GOT_TLSGD16";
                case 80U: return "R_PPC64_GOT_TLSGD16_LO";
                case 81U: return "R_PPC64_GOT_TLSGD16_HI";
                case 82U: return "R_PPC64_GOT_TLSGD16_HA";
                case 83U: return "R_PPC64_GOT_TLSLD16";
                case 84U: return "R_PPC64_GOT_TLSLD16_LO";
                case 85U: return "R_PPC64_GOT_TLSLD16_HI";
                case 86U: return "R_PPC64_GOT_TLSLD16_HA";
                case 87U: return "R_PPC64_GOT_TPREL16_DS";
                case 88U: return "R_PPC64_GOT_TPREL16_LO_DS";
                case 89U: return "R_PPC64_GOT_TPREL16_HI";
                case 90U: return "R_PPC64_GOT_TPREL16_HA";
                case 91U: return "R_PPC64_GOT_DTPREL16_DS";
                case 92U: return "R_PPC64_GOT_DTPREL16_LO_DS";
                case 93U: return "R_PPC64_GOT_DTPREL16_HI";
                case 94U: return "R_PPC64_GOT_DTPREL16_HA";
                case 95U: return "R_PPC64_TPREL16_DS";
                case 96U: return "R_PPC64_TPREL16_LO_DS";
                case 97U: return "R_PPC64_TPREL16_HIGHER";
                case 98U: return "R_PPC64_TPREL16_HIGHERA";
                case 99U: return "R_PPC64_TPREL16_HIGHEST";
                case 100U: return "R_PPC64_TPREL16_HIGHESTA";
                case 101U: return "R_PPC64_DTPREL16_DS";
                case 102U: return "R_PPC64_DTPREL16_LO_DS";
                case 103U: return "R_PPC64_DTPREL16_HIGHER";
                case 104U: return "R_PPC64_DTPREL16_HIGHERA";
                case 105U: return "R_PPC64_DTPREL16_HIGHEST";
                case 106U: return "R_PPC64_DTPREL16_HIGHESTA";
                case 107U: return "R_PPC64_TLSGD";
                case 108U: return "R_PPC64_TLSLD";
                case 109U: return "R_PPC64_TOCSAVE";
                case 110U: return "R_PPC64_ADDR16_HIGH";
                case 111U: return "R_PPC64_ADDR16_HIGHA";
                case 112U: return "R_PPC64_TPREL16_HIGH";
                case 113U: return "R_PPC64_TPREL16_HIGHA";
                case 114U: return "R_PPC64_DTPREL16_HIGH";
                case 115U: return "R_PPC64_DTPREL16_HIGHA";
                case 247U: return "R_PPC64_JMP_IREL";
                case 248U: return "R_PPC64_IRELATIVE";
                case 249U: return "R_PPC64_REL16";
                case 250U: return "R_PPC64_REL16_LO";
                case 251U: return "R_PPC64_REL16_HI";
                case 252U: return "R_PPC64_REL16_HA";
                default: return "Unknown";
            }
        case 243U:
            switch (type) {
                case 0U: return "R_RISCV_NONE";
                case 1U: return "R_RISCV_32";
                case 2U: return "R_RISCV_64";
                case 3U: return "R_RISCV_RELATIVE";
                case 4U: return "R_RISCV_COPY";
                case 5U: return "R_RISCV_JUMP_SLOT";
                case 6U: return "R_RISCV_TLS_DTPMOD32";
                case 7U: return "R_RISCV_TLS_DTPMOD64";
                case 8U: return "R_RISCV_TLS_DTPREL32";
                case 9U: return "R_RISCV_TLS_DTPREL64";
                case 10U: return "R_RISCV_TLS_TPREL32";
                case 11U: return "R_RISCV_TLS_TPREL64";
                case 12U: return "R_RISCV_TLSDESC";
                case 16U: return "R_RISCV_BRANCH";
                case 17U: return "R_RISCV_JAL";
                case 18U: return "R_RISCV_CALL";
                case 19U: return "R_RISCV_CALL_PLT";
                case 20U: return "R_RISCV_GOT_HI20";
                case 21U: return "R_RISCV_TLS_GOT_HI20";
                case 22U: return "R_RISCV_TLS_GD_HI20";
                case 23U: return "R_RISCV_PCREL_HI20";
                case 24U: return "R_RISCV_PCREL_LO12_I";
                case 25U: return "R_RISCV_PCREL_LO12_S";
                case 26U: return "R_RISCV_HI20";
                case 27U: return "R_RISCV_LO12_I";
                case 28U: return "R_RISCV_LO12_S";
                case 29U: return "R_RISCV_TPREL_HI20";
                case 30U: return "R_RISCV_TPREL_LO12_I";
                case 31U: return "R_RISCV_TPREL_LO12_S";
                case 32U: return "R_RISCV_TPREL_ADD";
                case 33U: return "R_RISCV_ADD8";
                case 34U: return "R_RISCV_ADD16";
                case 35U: return "R_RISCV_ADD32";
                case 36U: return "R_RISCV_ADD64";
                case 37U: return "R_RISCV_SUB8";
                case 38U: return "R_RISCV_SUB16";
                case 39U: return "R_RISCV_SUB32";
                case 40U: return "R_RISCV_SUB64";
                case 41U: return "R_RISCV_GOT32_PCREL";
                case 43U: return "R_RISCV_ALIGN";
                case 44U: return "R_RISCV_RVC_BRANCH";
                case 45U: return "R_RISCV_RVC_JUMP";
                case 46U: return "R_RISCV_RVC_LUI";
                case 51U: return "R_RISCV_RELAX";
                case 52U: return "R_RISCV_SUB6";
                case 53U: return "R_RISCV_SET6";
                case 54U: return "R_RISCV_SET8";
                case 55U: return "R_RISCV_SET16";
                case 56U: return "R_RISCV_SET32";
                case 57U: return "R_RISCV_32_PCREL";
                case 58U: return "R_RISCV_IRELATIVE";
                case 59U: return "R_RISCV_PLT32";
                case 60U: return "R_RISCV_SET_ULEB128";
                case 61U: return "R_RISCV_SUB_ULEB128";
                case 62U: return "R_RISCV_TLSDESC_HI20";
                case 63U: return "R_RISCV_TLSDESC_LOAD_LO12";
                case 64U: return "R_RISCV_TLSDESC_ADD_LO12";
                case 65U: return "R_RISCV_TLSDESC_CALL";
                case 191U: return "R_RISCV_VENDOR";
                default: return "Unknown";
            }
        case 2U:
            switch (type) {
                case 0U: return "R_SPARC_NONE";
                case 1U: return "R_SPARC_8";
                case 2U: return "R_SPARC_16";
                case 3U: return "R_SPARC_32";
                case 4U: return "R_SPARC_DISP8";
                case 5U: return "R_SPARC_DISP16";
                case 6U: return "R_SPARC_DISP32";
                case 7U: return "R_SPARC_WDISP30";
                case 8U: return "R_SPARC_WDISP22";
                case 9U: return "R_SPARC_HI22";
                case 10U: return "R_SPARC_22";
                case 11U: return "R_SPARC_13";
                case 12U: return "R_SPARC_LO10";
                case 13U: return "R_SPARC_GOT10";
                case 14U: return "R_SPARC_GOT13";
                case 15U: return "R_SPARC_GOT22";
                case 16U: return "R_SPARC_PC10";
                case 17U: return "R_SPARC_PC22";
                case 18U: return "R_SPARC_WPLT30";
                case 19U: return "R_SPARC_COPY";
                case 20U: return "R_SPARC_GLOB_DAT";
                case 21U: return "R_SPARC_JMP_SLOT";
                case 22U: return "R_SPARC_RELATIVE";
                case 23U: return "R_SPARC_UA32";
                case 24U: return "R_SPARC_PLT32";
                case 25U: return "R_SPARC_HIPLT22";
                case 26U: return "R_SPARC_LOPLT10";
                case 27U: return "R_SPARC_PCPLT32";
                case 28U: return "R_SPARC_PCPLT22";
                case 29U: return "R_SPARC_PCPLT10";
                case 30U: return "R_SPARC_10";
                case 31U: return "R_SPARC_11";
                case 32U: return "R_SPARC_64";
                case 33U: return "R_SPARC_OLO10";
                case 34U: return "R_SPARC_HH22";
                case 35U: return "R_SPARC_HM10";
                case 36U: return "R_SPARC_LM22";
                case 37U: return "R_SPARC_PC_HH22";
                case 38U: return "R_SPARC_PC_HM10";
                case 39U: return "R_SPARC_PC_LM22";
                case 40U: return "R_SPARC_WDISP16";
                case 41U: return "R_SPARC_WDISP19";
                case 42U: return "R_SPARC_GLOB_JMP";
                case 43U: return "R_SPARC_7";
                case 44U: return "R_SPARC_5";
                case 45U: return "R_SPARC_6";
                case 46U: return "R_SPARC_DISP64";
                case 47U: return "R_SPARC_PLT64";
                case 48U: return "R_SPARC_HIX22";
                case 49U: return "R_SPARC_LOX10";
                case 50U: return "R_SPARC_H44";
                case 51U: return "R_SPARC_M44";
                case 52U: return "R_SPARC_L44";
                case 53U: return "R_SPARC_REGISTER";
                case 54U: return "R_SPARC_UA64";
                case 55U: return "R_SPARC_UA16";
                case 56U: return "R_SPARC_TLS_GD_HI22";
                case 57U: return "R_SPARC_TLS_GD_LO10";
                case 58U: return "R_SPARC_TLS_GD_ADD";
                case 59U: return "R_SPARC_TLS_GD_CALL";
                case 60U: return "R_SPARC_TLS_LDM_HI22";
                case 61U: return "R_SPARC_TLS_LDM_LO10";
                case 62U: return "R_SPARC_TLS_LDM_ADD";
                case 63U: return "R_SPARC_TLS_LDM_CALL";
                case 64U: return "R_SPARC_TLS_LDO_HIX22";
                case 65U: return "R_SPARC_TLS_LDO_LOX10";
                case 66U: return "R_SPARC_TLS_LDO_ADD";
                case 67U: return "R_SPARC_TLS_IE_HI22";
                case 68U: return "R_SPARC_TLS_IE_LO10";
                case 69U: return "R_SPARC_TLS_IE_LD";
                case 70U: return "R_SPARC_TLS_IE_LDX";
                case 71U: return "R_SPARC_TLS_IE_ADD";
                case 72U: return "R_SPARC_TLS_LE_HIX22";
                case 73U: return "R_SPARC_TLS_LE_LOX10";
                case 74U: return "R_SPARC_TLS_DTPMOD32";
                case 75U: return "R_SPARC_TLS_DTPMOD64";
                case 76U: return "R_SPARC_TLS_DTPOFF32";
                case 77U: return "R_SPARC_TLS_DTPOFF64";
                case 78U: return "R_SPARC_TLS_TPOFF32";
                case 79U: return "R_SPARC_TLS_TPOFF64";
                case 80U: return "R_SPARC_GOTDATA_HIX22";
                case 81U: return "R_SPARC_GOTDATA_LOX10";
                case 82U: return "R_SPARC_GOTDATA_OP_HIX22";
                case 83U: return "R_SPARC_GOTDATA_OP_LOX10";
                case 84U: return "R_SPARC_GOTDATA_OP";
                case 85U: return "R_SPARC_H34";
                case 86U: return "R_SPARC_SIZE32";
                case 87U: return "R_SPARC_SIZE64";
                case 88U: return "R_SPARC_WDISP10";
                case 248U: return "R_SPARC_JMP_IREL";
                case 249U: return "R_SPARC_IRELATIVE";
                case 250U: return "R_SPARC_GNU_VTINHERIT";
                case 251U: return "R_SPARC_GNU_VTENTRY";
                case 252U: return "R_SPARC_REV32";
                default: return "Unknown";
            }
        case 43U:
            switch (type) {
                case 0U: return "R_SPARC_NONE";
                case 1U: return "R_SPARC_8";
                case 2U: return "R_SPARC_16";
                case 3U: return "R_SPARC_32";
                case 4U: return "R_SPARC_DISP8";
                case 5U: return "R_SPARC_DISP16";
                case 6U: return "R_SPARC_DISP32";
                case 7U: return "R_SPARC_WDISP30";
                case 8U: return "R_SPARC_WDISP22";
                case 9U: return "R_SPARC_HI22";
                case 10U: return "R_SPARC_22";
                case 11U: return "R_SPARC_13";
                case 12U: return "R_SPARC_LO10";
                case 13U: return "R_SPARC_GOT10";
                case 14U: return "R_SPARC_GOT13";
                case 15U: return "R_SPARC_GOT22";
                case 16U: return "R_SPARC_PC10";
                case 17U: return "R_SPARC_PC22";
                case 18U: return "R_SPARC_WPLT30";
                case 19U: return "R_SPARC_COPY";
                case 20U: return "R_SPARC_GLOB_DAT";
                case 21U: return "R_SPARC_JMP_SLOT";
                case 22U: return "R_SPARC_RELATIVE";
                case 23U: return "R_SPARC_UA32";
                case 24U: return "R_SPARC_PLT32";
                case 25U: return "R_SPARC_HIPLT22";
                case 26U: return "R_SPARC_LOPLT10";
                case 27U: return "R_SPARC_PCPLT32";
                case 28U: return "R_SPARC_PCPLT22";
                case 29U: return "R_SPARC_PCPLT10";
                case 30U: return "R_SPARC_10";
                case 31U: return "R_SPARC_11";
                case 32U: return "R_SPARC_64";
                case 33U: return "R_SPARC_OLO10";
                case 34U: return "R_SPARC_HH22";
                case 35U: return "R_SPARC_HM10";
                case 36U: return "R_SPARC_LM22";
                case 37U: return "R_SPARC_PC_HH22";
                case 38U: return "R_SPARC_PC_HM10";
                case 39U: return "R_SPARC_PC_LM22";
                case 40U: return "R_SPARC_WDISP16";
                case 41U: return "R_SPARC_WDISP19";
                case 42U: return "R_SPARC_GLOB_JMP";
                case 43U: return "R_SPARC_7";
                case 44U: return "R_SPARC_5";
                case 45U: return "R_SPARC_6";
                case 46U: return "R_SPARC_DISP64";
                case 47U: return "R_SPARC_PLT64";
                case 48U: return "R_SPARC_HIX22";
                case 49U: return "R_SPARC_LOX10";
                case 50U: return "R_SPARC_H44";
                case 51U: return "R_SPARC_M44";
                case 52U: return "R_SPARC_L44";
                case 53U: return "R_SPARC_REGISTER";
                case 54U: return "R_SPARC_UA64";
                case 55U: return "R_SPARC_UA16";
                case 56U: return "R_SPARC_TLS_GD_HI22";
                case 57U: return "R_SPARC_TLS_GD_LO10";
                case 58U: return "R_SPARC_TLS_GD_ADD";
                case 59U: return "R_SPARC_TLS_GD_CALL";
                case 60U: return "R_SPARC_TLS_LDM_HI22";
                case 61U: return "R_SPARC_TLS_LDM_LO10";
                case 62U: return "R_SPARC_TLS_LDM_ADD";
                case 63U: return "R_SPARC_TLS_LDM_CALL";
                case 64U: return "R_SPARC_TLS_LDO_HIX22";
                case 65U: return "R_SPARC_TLS_LDO_LOX10";
                case 66U: return "R_SPARC_TLS_LDO_ADD";
                case 67U: return "R_SPARC_TLS_IE_HI22";
                case 68U: return "R_SPARC_TLS_IE_LO10";
                case 69U: return "R_SPARC_TLS_IE_LD";
                case 70U: return "R_SPARC_TLS_IE_LDX";
                case 71U: return "R_SPARC_TLS_IE_ADD";
                case 72U: return "R_SPARC_TLS_LE_HIX22";
                case 73U: return "R_SPARC_TLS_LE_LOX10";
                case 74U: return "R_SPARC_TLS_DTPMOD32";
                case 75U: return "R_SPARC_TLS_DTPMOD64";
                case 76U: return "R_SPARC_TLS_DTPOFF32";
                case 77U: return "R_SPARC_TLS_DTPOFF64";
                case 78U: return "R_SPARC_TLS_TPOFF32";
                case 79U: return "R_SPARC_TLS_TPOFF64";
                case 80U: return "R_SPARC_GOTDATA_HIX22";
                case 81U: return "R_SPARC_GOTDATA_LOX10";
                case 82U: return "R_SPARC_GOTDATA_OP_HIX22";
                case 83U: return "R_SPARC_GOTDATA_OP_LOX10";
                case 84U: return "R_SPARC_GOTDATA_OP";
                case 85U: return "R_SPARC_H34";
                case 86U: return "R_SPARC_SIZE32";
                case 87U: return "R_SPARC_SIZE64";
                case 88U: return "R_SPARC_WDISP10";
                case 248U: return "R_SPARC_JMP_IREL";
                case 249U: return "R_SPARC_IRELATIVE";
                case 250U: return "R_SPARC_GNU_VTINHERIT";
                case 251U: return "R_SPARC_GNU_VTENTRY";
                case 252U: return "R_SPARC_REV32";
                default: return "Unknown";
            }
        case 4U:
            switch (type) {
                case 0U: return "R_68K_NONE";
                case 1U: return "R_68K_32";
                case 2U: return "R_68K_16";
                case 3U: return "R_68K_8";
                case 4U: return "R_68K_PC32";
                case 5U: return "R_68K_PC16";
                case 6U: return "R_68K_PC8";
                case 7U: return "R_68K_GOT32";
                case 8U: return "R_68K_GOT16";
                case 9U: return "R_68K_GOT8";
                case 10U: return "R_68K_GOT32O";
                case 11U: return "R_68K_GOT16O";
                case 12U: return "R_68K_GOT8O";
                case 13U: return "R_68K_PLT32";
                case 14U: return "R_68K_PLT16";
                case 15U: return "R_68K_PLT8";
                case 16U: return "R_68K_PLT32O";
                case 17U: return "R_68K_PLT16O";
                case 18U: return "R_68K_PLT8O";
                case 19U: return "R_68K_COPY";
                case 20U: return "R_68K_GLOB_DAT";
                case 21U: return "R_68K_JMP_SLOT";
                case 22U: return "R_68K_RELATIVE";
                case 25U: return "R_68K_TLS_GD32";
                case 26U: return "R_68K_TLS_GD16";
                case 27U: return "R_68K_TLS_GD8";
                case 28U: return "R_68K_TLS_LDM32";
                case 29U: return "R_68K_TLS_LDM16";
                case 30U: return "R_68K_TLS_LDM8";
                case 31U: return "R_68K_TLS_LDO32";
                case 32U: return "R_68K_TLS_LDO16";
                case 33U: return "R_68K_TLS_LDO8";
                case 34U: return "R_68K_TLS_IE32";
                case 35U: return "R_68K_TLS_IE16";
                case 36U: return "R_68K_TLS_IE8";
                case 37U: return "R_68K_TLS_LE32";
                case 38U: return "R_68K_TLS_LE16";
                case 39U: return "R_68K_TLS_LE8";
                case 40U: return "R_68K_TLS_DTPMOD32";
                case 41U: return "R_68K_TLS_DTPREL32";
                case 42U: return "R_68K_TLS_TPREL32";
                default: return "Unknown";
            }
        case 83U:
            switch (type) {
                case 0U: return "R_AVR_NONE";
                case 1U: return "R_AVR_32";
                case 2U: return "R_AVR_7_PCREL";
                case 3U: return "R_AVR_13_PCREL";
                case 4U: return "R_AVR_16";
                case 5U: return "R_AVR_16_PM";
                case 6U: return "R_AVR_LO8_LDI";
                case 7U: return "R_AVR_HI8_LDI";
                case 8U: return "R_AVR_HH8_LDI";
                case 9U: return "R_AVR_LO8_LDI_NEG";
                case 10U: return "R_AVR_HI8_LDI_NEG";
                case 11U: return "R_AVR_HH8_LDI_NEG";
                case 12U: return "R_AVR_LO8_LDI_PM";
                case 13U: return "R_AVR_HI8_LDI_PM";
                case 14U: return "R_AVR_HH8_LDI_PM";
                case 15U: return "R_AVR_LO8_LDI_PM_NEG";
                case 16U: return "R_AVR_HI8_LDI_PM_NEG";
                case 17U: return "R_AVR_HH8_LDI_PM_NEG";
                case 18U: return "R_AVR_CALL";
                case 19U: return "R_AVR_LDI";
                case 20U: return "R_AVR_6";
                case 21U: return "R_AVR_6_ADIW";
                case 22U: return "R_AVR_MS8_LDI";
                case 23U: return "R_AVR_MS8_LDI_NEG";
                case 24U: return "R_AVR_LO8_LDI_GS";
                case 25U: return "R_AVR_HI8_LDI_GS";
                case 26U: return "R_AVR_8";
                case 27U: return "R_AVR_8_LO8";
                case 28U: return "R_AVR_8_HI8";
                case 29U: return "R_AVR_8_HLO8";
                case 30U: return "R_AVR_DIFF8";
                case 31U: return "R_AVR_DIFF16";
                case 32U: return "R_AVR_DIFF32";
                case 33U: return "R_AVR_LDS_STS_16";
                case 34U: return "R_AVR_PORT6";
                case 35U: return "R_AVR_PORT5";
                default: return "Unknown";
            }
        case 42U:
            switch (type) {
                case 0U: return "R_SH_NONE";
                case 1U: return "R_SH_DIR32";
                case 2U: return "R_SH_REL32";
                case 3U: return "R_SH_DIR8WPN";
                case 4U: return "R_SH_IND12W";
                case 5U: return "R_SH_DIR8WPL";
                case 6U: return "R_SH_DIR8WPZ";
                case 7U: return "R_SH_DIR8BP";
                case 8U: return "R_SH_DIR8W";
                case 9U: return "R_SH_DIR8L";
                case 25U: return "R_SH_SWITCH16";
                case 26U: return "R_SH_SWITCH32";
                case 27U: return "R_SH_USES";
                case 28U: return "R_SH_COUNT";
                case 29U: return "R_SH_ALIGN";
                case 30U: return "R_SH_CODE";
                case 31U: return "R_SH_DATA";
                case 32U: return "R_SH_LABEL";
                case 33U: return "R_SH_SWITCH8";
                case 34U: return "R_SH_GNU_VTINHERIT";
                case 35U: return "R_SH_GNU_VTENTRY";
                case 144U: return "R_SH_TLS_GD_32";
                case 145U: return "R_SH_TLS_LD_32";
                case 146U: return "R_SH_TLS_LDO_32";
                case 147U: return "R_SH_TLS_IE_32";
                case 148U: return "R_SH_TLS_LE_32";
                case 149U: return "R_SH_TLS_DTPMOD32";
                case 150U: return "R_SH_TLS_DTPOFF32";
                case 151U: return "R_SH_TLS_TPOFF32";
                case 160U: return "R_SH_GOT32";
                case 161U: return "R_SH_PLT32";
                case 162U: return "R_SH_COPY";
                case 163U: return "R_SH_GLOB_DAT";
                case 164U: return "R_SH_JMP_SLOT";
                case 165U: return "R_SH_RELATIVE";
                case 166U: return "R_SH_GOTOFF";
                case 167U: return "R_SH_GOTPC";
                case 201U: return "R_SH_GOT20";
                case 202U: return "R_SH_GOTOFF20";
                case 203U: return "R_SH_GOTFUNCDESC";
                case 204U: return "R_SH_GOTFUNCDEST20";
                case 205U: return "R_SH_GOTOFFFUNCDESC";
                case 206U: return "R_SH_GOTOFFFUNCDEST20";
                case 207U: return "R_SH_FUNCDESC";
                case 208U: return "R_SH_FUNCDESC_VALUE";
                default: return "Unknown";
            }
        case 6U:
            switch (type) {
                case 0U: return "R_386_NONE";
                case 1U: return "R_386_32";
                case 2U: return "R_386_PC32";
                case 3U: return "R_386_GOT32";
                case 4U: return "R_386_PLT32";
                case 5U: return "R_386_COPY";
                case 6U: return "R_386_GLOB_DAT";
                case 7U: return "R_386_JMP_SLOT";
                case 8U: return "R_386_RELATIVE";
                case 9U: return "R_386_GOTOFF";
                case 10U: return "R_386_GOTPC";
                case 11U: return "R_386_32PLT";
                case 14U: return "R_386_TLS_TPOFF";
                case 15U: return "R_386_TLS_IE";
                case 16U: return "R_386_TLS_GOTIE";
                case 17U: return "R_386_TLS_LE";
                case 18U: return "R_386_TLS_GD";
                case 19U: return "R_386_TLS_LDM";
                case 20U: return "R_386_16";
                case 21U: return "R_386_PC16";
                case 22U: return "R_386_8";
                case 23U: return "R_386_PC8";
                case 24U: return "R_386_TLS_GD_32";
                case 25U: return "R_386_TLS_GD_PUSH";
                case 26U: return "R_386_TLS_GD_CALL";
                case 27U: return "R_386_TLS_GD_POP";
                case 28U: return "R_386_TLS_LDM_32";
                case 29U: return "R_386_TLS_LDM_PUSH";
                case 30U: return "R_386_TLS_LDM_CALL";
                case 31U: return "R_386_TLS_LDM_POP";
                case 32U: return "R_386_TLS_LDO_32";
                case 33U: return "R_386_TLS_IE_32";
                case 34U: return "R_386_TLS_LE_32";
                case 35U: return "R_386_TLS_DTPMOD32";
                case 36U: return "R_386_TLS_DTPOFF32";
                case 37U: return "R_386_TLS_TPOFF32";
                case 38U: return "R_386_SIZE32";
                case 39U: return "R_386_TLS_GOTDESC";
                case 40U: return "R_386_TLS_DESC_CALL";
                case 41U: return "R_386_TLS_DESC";
                case 42U: return "R_386_IRELATIVE";
                case 43U: return "R_386_GOT32X";
                default: return "Unknown";
            }
        case 15U:
            switch (type) {
                case 0U: return "R_PARISC_NONE";
                case 1U: return "R_PARISC_DIR32";
                case 2U: return "R_PARISC_DIR21L";
                case 3U: return "R_PARISC_DIR17R";
                case 4U: return "R_PARISC_DIR17F";
                case 6U: return "R_PARISC_DIR14R";
                case 9U: return "R_PARISC_PCREL32";
                case 10U: return "R_PARISC_PCREL21L";
                case 11U: return "R_PARISC_PCREL17R";
                case 12U: return "R_PARISC_PCREL17F";
                case 14U: return "R_PARISC_PCREL14R";
                case 18U: return "R_PARISC_DPREL21L";
                case 22U: return "R_PARISC_DPREL14R";
                case 26U: return "R_PARISC_GPREL21L";
                case 30U: return "R_PARISC_GPREL14R";
                case 34U: return "R_PARISC_LTOFF21L";
                case 38U: return "R_PARISC_LTOFF14R";
                case 41U: return "R_PARISC_SECREL32";
                case 48U: return "R_PARISC_SEGBASE";
                case 49U: return "R_PARISC_SEGREL32";
                case 50U: return "R_PARISC_PLTOFF21L";
                case 54U: return "R_PARISC_PLTOFF14R";
                case 57U: return "R_PARISC_LTOFF_FPTR32";
                case 58U: return "R_PARISC_LTOFF_FPTR21L";
                case 62U: return "R_PARISC_LTOFF_FPTR14R";
                case 64U: return "R_PARISC_FPTR64";
                case 65U: return "R_PARISC_PLABEL32";
                case 66U: return "R_PARISC_PLABEL21L";
                case 70U: return "R_PARISC_PLABEL14R";
                case 72U: return "R_PARISC_PCREL64";
                case 74U: return "R_PARISC_PCREL22F";
                case 75U: return "R_PARISC_PCREL14WR";
                case 76U: return "R_PARISC_PCREL14DR";
                case 77U: return "R_PARISC_PCREL16F";
                case 78U: return "R_PARISC_PCREL16WF";
                case 79U: return "R_PARISC_PCREL16DF";
                case 80U: return "R_PARISC_DIR64";
                case 83U: return "R_PARISC_DIR14WR";
                case 84U: return "R_PARISC_DIR14DR";
                case 85U: return "R_PARISC_DIR16F";
                case 86U: return "R_PARISC_DIR16WF";
                case 87U: return "R_PARISC_DIR16DF";
                case 88U: return "R_PARISC_GPREL64";
                case 91U: return "R_PARISC_GPREL14WR";
                case 92U: return "R_PARISC_GPREL14DR";
                case 93U: return "R_PARISC_GPREL16F";
                case 94U: return "R_PARISC_GPREL16WF";
                case 95U: return "R_PARISC_GPREL16DF";
                case 96U: return "R_PARISC_LTOFF64";
                case 99U: return "R_PARISC_LTOFF14WR";
                case 100U: return "R_PARISC_LTOFF14DR";
                case 101U: return "R_PARISC_LTOFF16F";
                case 102U: return "R_PARISC_LTOFF16WF";
                case 103U: return "R_PARISC_LTOFF16DF";
                case 104U: return "R_PARISC_SECREL64";
                case 112U: return "R_PARISC_SEGREL64";
                case 115U: return "R_PARISC_PLTOFF14WR";
                case 116U: return "R_PARISC_PLTOFF14DR";
                case 117U: return "R_PARISC_PLTOFF16F";
                case 118U: return "R_PARISC_PLTOFF16WF";
                case 119U: return "R_PARISC_PLTOFF16DF";
                case 120U: return "R_PARISC_LTOFF_FPTR64";
                case 123U: return "R_PARISC_LTOFF_FPTR14WR";
                case 124U: return "R_PARISC_LTOFF_FPTR14DR";
                case 125U: return "R_PARISC_LTOFF_FPTR16F";
                case 126U: return "R_PARISC_LTOFF_FPTR16WF";
                case 127U: return "R_PARISC_LTOFF_FPTR16DF";
                case 128U: return "R_PARISC_LORESERVE";
                case 129U: return "R_PARISC_IPLT";
                case 130U: return "R_PARISC_EPLT";
                case 153U: return "R_PARISC_TPREL32";
                case 154U: return "R_PARISC_TPREL21L";
                case 158U: return "R_PARISC_TPREL14R";
                case 162U: return "R_PARISC_LTOFF_TP21L";
                case 166U: return "R_PARISC_LTOFF_TP14R";
                case 167U: return "R_PARISC_LTOFF_TP14F";
                case 216U: return "R_PARISC_TPREL64";
                case 219U: return "R_PARISC_TPREL14WR";
                case 220U: return "R_PARISC_TPREL14DR";
                case 221U: return "R_PARISC_TPREL16F";
                case 222U: return "R_PARISC_TPREL16WF";
                case 223U: return "R_PARISC_TPREL16DF";
                case 224U: return "R_PARISC_LTOFF_TP64";
                case 227U: return "R_PARISC_LTOFF_TP14WR";
                case 228U: return "R_PARISC_LTOFF_TP14DR";
                case 229U: return "R_PARISC_LTOFF_TP16F";
                case 230U: return "R_PARISC_LTOFF_TP16WF";
                case 231U: return "R_PARISC_LTOFF_TP16DF";
                case 232U: return "R_PARISC_GNU_VTENTRY";
                case 233U: return "R_PARISC_GNU_VTINHERIT";
                case 234U: return "R_PARISC_TLS_GD21L";
                case 235U: return "R_PARISC_TLS_GD14R";
                case 236U: return "R_PARISC_TLS_GDCALL";
                case 237U: return "R_PARISC_TLS_LDM21L";
                case 238U: return "R_PARISC_TLS_LDM14R";
                case 239U: return "R_PARISC_TLS_LDMCALL";
                case 240U: return "R_PARISC_TLS_LDO21L";
                case 241U: return "R_PARISC_TLS_LDO14R";
                case 242U: return "R_PARISC_TLS_DTPMOD32";
                case 243U: return "R_PARISC_TLS_DTPMOD64";
                case 244U: return "R_PARISC_TLS_DTPOFF32";
                case 245U: return "R_PARISC_TLS_DTPOFF64";
                case 255U: return "R_PARISC_HIRESERVE";
                default: return "Unknown";
            }
        case 18U:
            switch (type) {
                case 0U: return "R_SPARC_NONE";
                case 1U: return "R_SPARC_8";
                case 2U: return "R_SPARC_16";
                case 3U: return "R_SPARC_32";
                case 4U: return "R_SPARC_DISP8";
                case 5U: return "R_SPARC_DISP16";
                case 6U: return "R_SPARC_DISP32";
                case 7U: return "R_SPARC_WDISP30";
                case 8U: return "R_SPARC_WDISP22";
                case 9U: return "R_SPARC_HI22";
                case 10U: return "R_SPARC_22";
                case 11U: return "R_SPARC_13";
                case 12U: return "R_SPARC_LO10";
                case 13U: return "R_SPARC_GOT10";
                case 14U: return "R_SPARC_GOT13";
                case 15U: return "R_SPARC_GOT22";
                case 16U: return "R_SPARC_PC10";
                case 17U: return "R_SPARC_PC22";
                case 18U: return "R_SPARC_WPLT30";
                case 19U: return "R_SPARC_COPY";
                case 20U: return "R_SPARC_GLOB_DAT";
                case 21U: return "R_SPARC_JMP_SLOT";
                case 22U: return "R_SPARC_RELATIVE";
                case 23U: return "R_SPARC_UA32";
                case 24U: return "R_SPARC_PLT32";
                case 25U: return "R_SPARC_HIPLT22";
                case 26U: return "R_SPARC_LOPLT10";
                case 27U: return "R_SPARC_PCPLT32";
                case 28U: return "R_SPARC_PCPLT22";
                case 29U: return "R_SPARC_PCPLT10";
                case 30U: return "R_SPARC_10";
                case 31U: return "R_SPARC_11";
                case 32U: return "R_SPARC_64";
                case 33U: return "R_SPARC_OLO10";
                case 34U: return "R_SPARC_HH22";
                case 35U: return "R_SPARC_HM10";
                case 36U: return "R_SPARC_LM22";
                case 37U: return "R_SPARC_PC_HH22";
                case 38U: return "R_SPARC_PC_HM10";
                case 39U: return "R_SPARC_PC_LM22";
                case 40U: return "R_SPARC_WDISP16";
                case 41U: return "R_SPARC_WDISP19";
                case 42U: return "R_SPARC_GLOB_JMP";
                case 43U: return "R_SPARC_7";
                case 44U: return "R_SPARC_5";
                case 45U: return "R_SPARC_6";
                case 46U: return "R_SPARC_DISP64";
                case 47U: return "R_SPARC_PLT64";
                case 48U: return "R_SPARC_HIX22";
                case 49U: return "R_SPARC_LOX10";
                case 50U: return "R_SPARC_H44";
                case 51U: return "R_SPARC_M44";
                case 52U: return "R_SPARC_L44";
                case 53U: return "R_SPARC_REGISTER";
                case 54U: return "R_SPARC_UA64";
                case 55U: return "R_SPARC_UA16";
                case 56U: return "R_SPARC_TLS_GD_HI22";
                case 57U: return "R_SPARC_TLS_GD_LO10";
                case 58U: return "R_SPARC_TLS_GD_ADD";
                case 59U: return "R_SPARC_TLS_GD_CALL";
                case 60U: return "R_SPARC_TLS_LDM_HI22";
                case 61U: return "R_SPARC_TLS_LDM_LO10";
                case 62U: return "R_SPARC_TLS_LDM_ADD";
                case 63U: return "R_SPARC_TLS_LDM_CALL";
                case 64U: return "R_SPARC_TLS_LDO_HIX22";
                case 65U: return "R_SPARC_TLS_LDO_LOX10";
                case 66U: return "R_SPARC_TLS_LDO_ADD";
                case 67U: return "R_SPARC_TLS_IE_HI22";
                case 68U: return "R_SPARC_TLS_IE_LO10";
                case 69U: return "R_SPARC_TLS_IE_LD";
                case 70U: return "R_SPARC_TLS_IE_LDX";
                case 71U: return "R_SPARC_TLS_IE_ADD";
                case 72U: return "R_SPARC_TLS_LE_HIX22";
                case 73U: return "R_SPARC_TLS_LE_LOX10";
                case 74U: return "R_SPARC_TLS_DTPMOD32";
                case 75U: return "R_SPARC_TLS_DTPMOD64";
                case 76U: return "R_SPARC_TLS_DTPOFF32";
                case 77U: return "R_SPARC_TLS_DTPOFF64";
                case 78U: return "R_SPARC_TLS_TPOFF32";
                case 79U: return "R_SPARC_TLS_TPOFF64";
                case 80U: return "R_SPARC_GOTDATA_HIX22";
                case 81U: return "R_SPARC_GOTDATA_LOX10";
                case 82U: return "R_SPARC_GOTDATA_OP_HIX22";
                case 83U: return "R_SPARC_GOTDATA_OP_LOX10";
                case 84U: return "R_SPARC_GOTDATA_OP";
                case 85U: return "R_SPARC_H34";
                case 86U: return "R_SPARC_SIZE32";
                case 87U: return "R_SPARC_SIZE64";
                case 88U: return "R_SPARC_WDISP10";
                case 248U: return "R_SPARC_JMP_IREL";
                case 249U: return "R_SPARC_IRELATIVE";
                case 250U: return "R_SPARC_GNU_VTINHERIT";
                case 251U: return "R_SPARC_GNU_VTENTRY";
                case 252U: return "R_SPARC_REV32";
                default: return "Unknown";
            }
        case 22U:
            switch (type) {
                case 0U: return "R_390_NONE";
                case 1U: return "R_390_8";
                case 2U: return "R_390_12";
                case 3U: return "R_390_16";
                case 4U: return "R_390_32";
                case 5U: return "R_390_PC32";
                case 6U: return "R_390_GOT12";
                case 7U: return "R_390_GOT32";
                case 8U: return "R_390_PLT32";
                case 9U: return "R_390_COPY";
                case 10U: return "R_390_GLOB_DAT";
                case 11U: return "R_390_JMP_SLOT";
                case 12U: return "R_390_RELATIVE";
                case 13U: return "R_390_GOTOFF32";
                case 14U: return "R_390_GOTPC";
                case 15U: return "R_390_GOT16";
                case 16U: return "R_390_PC16";
                case 17U: return "R_390_PC16DBL";
                case 18U: return "R_390_PLT16DBL";
                case 19U: return "R_390_PC32DBL";
                case 20U: return "R_390_PLT32DBL";
                case 21U: return "R_390_GOTPCDBL";
                case 22U: return "R_390_64";
                case 23U: return "R_390_PC64";
                case 24U: return "R_390_GOT64";
                case 25U: return "R_390_PLT64";
                case 26U: return "R_390_GOTENT";
                case 27U: return "R_390_GOTOFF16";
                case 28U: return "R_390_GOTOFF64";
                case 29U: return "R_390_GOTPLT12";
                case 30U: return "R_390_GOTPLT16";
                case 31U: return "R_390_GOTPLT32";
                case 32U: return "R_390_GOTPLT64";
                case 33U: return "R_390_GOTPLTENT";
                case 34U: return "R_390_PLTOFF16";
                case 35U: return "R_390_PLTOFF32";
                case 36U: return "R_390_PLTOFF64";
                case 37U: return "R_390_TLS_LOAD";
                case 38U: return "R_390_TLS_GDCALL";
                case 39U: return "R_390_TLS_LDCALL";
                case 40U: return "R_390_TLS_GD32";
                case 41U: return "R_390_TLS_GD64";
                case 42U: return "R_390_TLS_GOTIE12";
                case 43U: return "R_390_TLS_GOTIE32";
                case 44U: return "R_390_TLS_GOTIE64";
                case 45U: return "R_390_TLS_LDM32";
                case 46U: return "R_390_TLS_LDM64";
                case 47U: return "R_390_TLS_IE32";
                case 48U: return "R_390_TLS_IE64";
                case 49U: return "R_390_TLS_IEENT";
                case 50U: return "R_390_TLS_LE32";
                case 51U: return "R_390_TLS_LE64";
                case 52U: return "R_390_TLS_LDO32";
                case 53U: return "R_390_TLS_LDO64";
                case 54U: return "R_390_TLS_DTPMOD";
                case 55U: return "R_390_TLS_DTPOFF";
                case 56U: return "R_390_TLS_TPOFF";
                case 57U: return "R_390_20";
                case 58U: return "R_390_GOT20";
                case 59U: return "R_390_GOTPLT20";
                case 60U: return "R_390_TLS_GOTIE20";
                case 61U: return "R_390_IRELATIVE";
                default: return "Unknown";
            }
        case 41U:
            switch (type) {
                case 0U: return "R_ALPHA_NONE";
                case 1U: return "R_ALPHA_REFLONG";
                case 2U: return "R_ALPHA_REFQUAD";
                case 3U: return "R_ALPHA_GPREL32";
                case 4U: return "R_ALPHA_LITERAL";
                case 5U: return "R_ALPHA_LITUSE";
                case 6U: return "R_ALPHA_GPDISP";
                case 7U: return "R_ALPHA_BRADDR";
                case 8U: return "R_ALPHA_HINT";
                case 9U: return "R_ALPHA_SREL16";
                case 10U: return "R_ALPHA_SREL32";
                case 11U: return "R_ALPHA_SREL64";
                case 17U: return "R_ALPHA_GPRELHIGH";
                case 18U: return "R_ALPHA_GPRELLOW";
                case 19U: return "R_ALPHA_GPREL16";
                case 24U: return "R_ALPHA_COPY";
                case 25U: return "R_ALPHA_GLOB_DAT";
                case 26U: return "R_ALPHA_JMP_SLOT";
                case 27U: return "R_ALPHA_RELATIVE";
                case 28U: return "R_ALPHA_TLS_GD_HI";
                case 29U: return "R_ALPHA_TLSGD";
                case 30U: return "R_ALPHA_TLS_LDM";
                case 31U: return "R_ALPHA_DTPMOD64";
                case 32U: return "R_ALPHA_GOTDTPREL";
                case 33U: return "R_ALPHA_DTPREL64";
                case 34U: return "R_ALPHA_DTPRELHI";
                case 35U: return "R_ALPHA_DTPRELLO";
                case 36U: return "R_ALPHA_DTPREL16";
                case 37U: return "R_ALPHA_GOTTPREL";
                case 38U: return "R_ALPHA_TPREL64";
                case 39U: return "R_ALPHA_TPRELHI";
                case 40U: return "R_ALPHA_TPRELLO";
                case 41U: return "R_ALPHA_TPREL16";
                default: return "Unknown";
            }
        case 45U:
            switch (type) {
                case 0U: return "R_ARC_NONE";
                case 1U: return "R_ARC_8";
                case 2U: return "R_ARC_16";
                case 3U: return "R_ARC_24";
                case 4U: return "R_ARC_32";
                case 6U: return "R_ARC_B22_PCREL";
                case 7U: return "R_ARC_H30";
                case 8U: return "R_ARC_N8";
                case 9U: return "R_ARC_N16";
                case 10U: return "R_ARC_N24";
                case 11U: return "R_ARC_N32";
                case 12U: return "R_ARC_SDA";
                case 13U: return "R_ARC_SECTOFF";
                case 14U: return "R_ARC_S21H_PCREL";
                case 15U: return "R_ARC_S21W_PCREL";
                case 16U: return "R_ARC_S25H_PCREL";
                case 17U: return "R_ARC_S25W_PCREL";
                case 18U: return "R_ARC_SDA32";
                case 19U: return "R_ARC_SDA_LDST";
                case 20U: return "R_ARC_SDA_LDST1";
                case 21U: return "R_ARC_SDA_LDST2";
                case 22U: return "R_ARC_SDA16_LD";
                case 23U: return "R_ARC_SDA16_LD1";
                case 24U: return "R_ARC_SDA16_LD2";
                case 25U: return "R_ARC_S13_PCREL";
                case 26U: return "R_ARC_W";
                case 27U: return "R_ARC_32_ME";
                case 28U: return "R_ARC_N32_ME";
                case 29U: return "R_ARC_SECTOFF_ME";
                case 30U: return "R_ARC_SDA32_ME";
                case 31U: return "R_ARC_W_ME";
                case 32U: return "R_ARC_H30_ME";
                case 33U: return "R_ARC_SECTOFF_U8";
                case 34U: return "R_ARC_SECTOFF_S9";
                case 41U: return "R_ARC_SECTOFF_ME_1";
                case 42U: return "R_ARC_SECTOFF_ME_2";
                case 43U: return "R_ARC_SECTOFF_1";
                case 44U: return "R_ARC_SECTOFF_2";
                case 45U: return "R_ARC_SDA_12";
                case 48U: return "R_ARC_SDA16_ST2";
                case 49U: return "R_ARC_32_PCREL";
                case 50U: return "R_ARC_PC32";
                case 51U: return "R_ARC_GOTPC32";
                case 52U: return "R_ARC_PLT32";
                case 53U: return "R_ARC_COPY";
                case 54U: return "R_ARC_GLOB_DAT";
                case 55U: return "R_ARC_JMP_SLOT";
                case 56U: return "R_ARC_RELATIVE";
                case 57U: return "R_ARC_GOTOFF";
                case 58U: return "R_ARC_GOTPC";
                case 59U: return "R_ARC_GOT32";
                case 60U: return "R_ARC_S21W_PCREL_PLT";
                case 61U: return "R_ARC_S25H_PCREL_PLT";
                case 63U: return "R_ARC_JLI_SECTOFF";
                case 66U: return "R_ARC_TLS_DTPMOD";
                case 67U: return "R_ARC_TLS_DTPOFF";
                case 68U: return "R_ARC_TLS_TPOFF";
                case 69U: return "R_ARC_TLS_GD_GOT";
                case 70U: return "R_ARC_TLS_GD_LD";
                case 71U: return "R_ARC_TLS_GD_CALL";
                case 72U: return "R_ARC_TLS_IE_GOT";
                case 73U: return "R_ARC_TLS_DTPOFF_S9";
                case 74U: return "R_ARC_TLS_LE_S9";
                case 75U: return "R_ARC_TLS_LE_32";
                case 76U: return "R_ARC_S25W_PCREL_PLT";
                case 77U: return "R_ARC_S21H_PCREL_PLT";
                case 78U: return "R_ARC_NPS_CMEM16";
                default: return "Unknown";
            }
        case 50U:
            switch (type) {
                case 0U: return "R_IA64_NONE";
                case 33U: return "R_IA64_IMM14";
                case 34U: return "R_IA64_IMM22";
                case 35U: return "R_IA64_IMM64";
                case 36U: return "R_IA64_DIR32MSB";
                case 37U: return "R_IA64_DIR32LSB";
                case 38U: return "R_IA64_DIR64MSB";
                case 39U: return "R_IA64_DIR64LSB";
                case 42U: return "R_IA64_GPREL22";
                case 43U: return "R_IA64_GPREL64I";
                case 44U: return "R_IA64_GPREL32MSB";
                case 45U: return "R_IA64_GPREL32LSB";
                case 46U: return "R_IA64_GPREL64MSB";
                case 47U: return "R_IA64_GPREL64LSB";
                case 50U: return "R_IA64_LTOFF22";
                case 51U: return "R_IA64_LTOFF64I";
                case 58U: return "R_IA64_PLTOFF22";
                case 59U: return "R_IA64_PLTOFF64I";
                case 62U: return "R_IA64_PLTOFF64MSB";
                case 63U: return "R_IA64_PLTOFF64LSB";
                case 67U: return "R_IA64_FPTR64I";
                case 68U: return "R_IA64_FPTR32MSB";
                case 69U: return "R_IA64_FPTR32LSB";
                case 70U: return "R_IA64_FPTR64MSB";
                case 71U: return "R_IA64_FPTR64LSB";
                case 72U: return "R_IA64_PCREL60B";
                case 73U: return "R_IA64_PCREL21B";
                case 74U: return "R_IA64_PCREL21M";
                case 75U: return "R_IA64_PCREL21F";
                case 76U: return "R_IA64_PCREL32MSB";
                case 77U: return "R_IA64_PCREL32LSB";
                case 78U: return "R_IA64_PCREL64MSB";
                case 79U: return "R_IA64_PCREL64LSB";
                case 82U: return "R_IA64_LTOFF_FPTR22";
                case 83U: return "R_IA64_LTOFF_FPTR64I";
                case 84U: return "R_IA64_LTOFF_FPTR32MSB";
                case 85U: return "R_IA64_LTOFF_FPTR32LSB";
                case 86U: return "R_IA64_LTOFF_FPTR64MSB";
                case 87U: return "R_IA64_LTOFF_FPTR64LSB";
                case 92U: return "R_IA64_SEGREL32MSB";
                case 93U: return "R_IA64_SEGREL32LSB";
                case 94U: return "R_IA64_SEGREL64MSB";
                case 95U: return "R_IA64_SEGREL64LSB";
                case 100U: return "R_IA64_SECREL32MSB";
                case 101U: return "R_IA64_SECREL32LSB";
                case 102U: return "R_IA64_SECREL64MSB";
                case 103U: return "R_IA64_SECREL64LSB";
                case 108U: return "R_IA64_REL32MSB";
                case 109U: return "R_IA64_REL32LSB";
                case 110U: return "R_IA64_REL64MSB";
                case 111U: return "R_IA64_REL64LSB";
                case 116U: return "R_IA64_LTV32MSB";
                case 117U: return "R_IA64_LTV32LSB";
                case 118U: return "R_IA64_LTV64MSB";
                case 119U: return "R_IA64_LTV64LSB";
                case 121U: return "R_IA64_PCREL21BI";
                case 122U: return "R_IA64_PCREL22";
                case 123U: return "R_IA64_PCREL64I";
                case 128U: return "R_IA64_IPLTMSB";
                case 129U: return "R_IA64_IPLTLSB";
                case 132U: return "R_IA64_COPY";
                case 133U: return "R_IA64_SUB";
                case 134U: return "R_IA64_LTOFF22X";
                case 135U: return "R_IA64_LDXMOV";
                case 145U: return "R_IA64_TPREL14";
                case 146U: return "R_IA64_TPREL22";
                case 147U: return "R_IA64_TPREL64I";
                case 150U: return "R_IA64_TPREL64MSB";
                case 151U: return "R_IA64_TPREL64LSB";
                case 154U: return "R_IA64_LTOFF_TPREL22";
                case 166U: return "R_IA64_DTPMOD64MSB";
                case 167U: return "R_IA64_DTPMOD64LSB";
                case 170U: return "R_IA64_LTOFF_DTPMOD22";
                case 177U: return "R_IA64_DTPREL14";
                case 178U: return "R_IA64_DTPREL22";
                case 179U: return "R_IA64_DTPREL64I";
                case 180U: return "R_IA64_DTPREL32MSB";
                case 181U: return "R_IA64_DTPREL32LSB";
                case 182U: return "R_IA64_DTPREL64MSB";
                case 183U: return "R_IA64_DTPREL64LSB";
                case 186U: return "R_IA64_LTOFF_DTPREL22";
                default: return "Unknown";
            }
        case 52U:
            switch (type) {
                case 0U: return "R_68K_NONE";
                case 1U: return "R_68K_32";
                case 2U: return "R_68K_16";
                case 3U: return "R_68K_8";
                case 4U: return "R_68K_PC32";
                case 5U: return "R_68K_PC16";
                case 6U: return "R_68K_PC8";
                case 7U: return "R_68K_GOT32";
                case 8U: return "R_68K_GOT16";
                case 9U: return "R_68K_GOT8";
                case 10U: return "R_68K_GOT32O";
                case 11U: return "R_68K_GOT16O";
                case 12U: return "R_68K_GOT8O";
                case 13U: return "R_68K_PLT32";
                case 14U: return "R_68K_PLT16";
                case 15U: return "R_68K_PLT8";
                case 16U: return "R_68K_PLT32O";
                case 17U: return "R_68K_PLT16O";
                case 18U: return "R_68K_PLT8O";
                case 19U: return "R_68K_COPY";
                case 20U: return "R_68K_GLOB_DAT";
                case 21U: return "R_68K_JMP_SLOT";
                case 22U: return "R_68K_RELATIVE";
                case 25U: return "R_68K_TLS_GD32";
                case 26U: return "R_68K_TLS_GD16";
                case 27U: return "R_68K_TLS_GD8";
                case 28U: return "R_68K_TLS_LDM32";
                case 29U: return "R_68K_TLS_LDM16";
                case 30U: return "R_68K_TLS_LDM8";
                case 31U: return "R_68K_TLS_LDO32";
                case 32U: return "R_68K_TLS_LDO16";
                case 33U: return "R_68K_TLS_LDO8";
                case 34U: return "R_68K_TLS_IE32";
                case 35U: return "R_68K_TLS_IE16";
                case 36U: return "R_68K_TLS_IE8";
                case 37U: return "R_68K_TLS_LE32";
                case 38U: return "R_68K_TLS_LE16";
                case 39U: return "R_68K_TLS_LE8";
                case 40U: return "R_68K_TLS_DTPMOD32";
                case 41U: return "R_68K_TLS_DTPREL32";
                case 42U: return "R_68K_TLS_TPREL32";
                default: return "Unknown";
            }
        case 76U:
            switch (type) {
                case 0U: return "R_CRIS_NONE";
                case 1U: return "R_CRIS_8";
                case 2U: return "R_CRIS_16";
                case 3U: return "R_CRIS_32";
                case 4U: return "R_CRIS_8_PCREL";
                case 5U: return "R_CRIS_16_PCREL";
                case 6U: return "R_CRIS_32_PCREL";
                case 7U: return "R_CRIS_GNU_VTINHERIT";
                case 8U: return "R_CRIS_GNU_VTENTRY";
                case 9U: return "R_CRIS_COPY";
                case 10U: return "R_CRIS_GLOB_DAT";
                case 11U: return "R_CRIS_JUMP_SLOT";
                case 12U: return "R_CRIS_RELATIVE";
                case 13U: return "R_CRIS_16_GOT";
                case 14U: return "R_CRIS_32_GOT";
                case 15U: return "R_CRIS_16_GOTPLT";
                case 16U: return "R_CRIS_32_GOTPLT";
                case 17U: return "R_CRIS_32_GOTREL";
                case 18U: return "R_CRIS_32_PLT_GOTREL";
                case 19U: return "R_CRIS_32_PLT_PCREL";
                default: return "Unknown";
            }
        case 88U:
            switch (type) {
                case 0U: return "R_M32R_NONE";
                case 1U: return "R_M32R_16";
                case 2U: return "R_M32R_32";
                case 3U: return "R_M32R_24";
                case 4U: return "R_M32R_10_PCREL";
                case 5U: return "R_M32R_18_PCREL";
                case 6U: return "R_M32R_26_PCREL";
                case 7U: return "R_M32R_HI16_ULO";
                case 8U: return "R_M32R_HI16_SLO";
                case 9U: return "R_M32R_LO16";
                case 10U: return "R_M32R_SDA16";
                case 11U: return "R_M32R_GNU_VTINHERIT";
                case 12U: return "R_M32R_GNU_VTENTRY";
                case 33U: return "R_M32R_16_RELA";
                case 34U: return "R_M32R_32_RELA";
                case 35U: return "R_M32R_24_RELA";
                case 36U: return "R_M32R_10_PCREL_RELA";
                case 37U: return "R_M32R_18_PCREL_RELA";
                case 38U: return "R_M32R_26_PCREL_RELA";
                case 39U: return "R_M32R_HI16_ULO_RELA";
                case 40U: return "R_M32R_HI16_SLO_RELA";
                case 41U: return "R_M32R_LO16_RELA";
                case 42U: return "R_M32R_SDA16_RELA";
                case 43U: return "R_M32R_RELA_GNU_VTINHERIT";
                case 44U: return "R_M32R_RELA_GNU_VTENTRY";
                case 45U: return "R_M32R_REL32";
                case 48U: return "R_M32R_GOT24";
                case 49U: return "R_M32R_26_PLTREL";
                case 50U: return "R_M32R_COPY";
                case 51U: return "R_M32R_GLOB_DAT";
                case 52U: return "R_M32R_JMP_SLOT";
                case 53U: return "R_M32R_RELATIVE";
                case 54U: return "R_M32R_GOTOFF";
                case 55U: return "R_M32R_GOTPC24";
                case 56U: return "R_M32R_GOT16_HI_ULO";
                case 57U: return "R_M32R_GOT16_HI_SLO";
                case 58U: return "R_M32R_GOT16_LO";
                case 59U: return "R_M32R_GOTPC_HI_ULO";
                case 60U: return "R_M32R_GOTPC_HI_SLO";
                case 61U: return "R_M32R_GOTPC_LO";
                case 62U: return "R_M32R_GOTOFF_HI_ULO";
                case 63U: return "R_M32R_GOTOFF_HI_SLO";
                case 64U: return "R_M32R_GOTOFF_LO";
                default: return "Unknown";
            }
        case 89U:
            switch (type) {
                case 0U: return "R_MN10300_NONE";
                case 1U: return "R_MN10300_32";
                case 2U: return "R_MN10300_16";
                case 3U: return "R_MN10300_8";
                case 4U: return "R_MN10300_PCREL32";
                case 5U: return "R_MN10300_PCREL16";
                case 6U: return "R_MN10300_PCREL8";
                case 7U: return "R_MN10300_GNU_VTINHERIT";
                case 8U: return "R_MN10300_GNU_VTENTRY";
                case 9U: return "R_MN10300_24";
                case 10U: return "R_MN10300_GOTPC32";
                case 11U: return "R_MN10300_GOTPC16";
                case 12U: return "R_MN10300_GOTOFF32";
                case 13U: return "R_MN10300_GOTOFF24";
                case 14U: return "R_MN10300_GOTOFF16";
                case 15U: return "R_MN10300_PLT32";
                case 16U: return "R_MN10300_PLT16";
                case 17U: return "R_MN10300_GOT32";
                case 18U: return "R_MN10300_GOT24";
                case 19U: return "R_MN10300_GOT16";
                case 20U: return "R_MN10300_COPY";
                case 21U: return "R_MN10300_GLOB_DAT";
                case 22U: return "R_MN10300_JMP_SLOT";
                case 23U: return "R_MN10300_RELATIVE";
                case 24U: return "R_MN10300_TLS_GD";
                case 25U: return "R_MN10300_TLS_LD";
                case 26U: return "R_MN10300_TLS_LDO";
                case 27U: return "R_MN10300_TLS_GOTIE";
                case 28U: return "R_MN10300_TLS_IE";
                case 29U: return "R_MN10300_TLS_LE";
                case 30U: return "R_MN10300_TLS_DTPMOD";
                case 31U: return "R_MN10300_TLS_DTPOFF";
                case 32U: return "R_MN10300_TLS_TPOFF";
                case 33U: return "R_MN10300_SYM_DIFF";
                case 34U: return "R_MN10300_ALIGN";
                default: return "Unknown";
            }
        case 92U:
            switch (type) {
                case 0U: return "R_OR1K_NONE";
                case 1U: return "R_OR1K_32";
                case 2U: return "R_OR1K_16";
                case 3U: return "R_OR1K_8";
                case 4U: return "R_OR1K_LO_16_IN_INSN";
                case 5U: return "R_OR1K_HI_16_IN_INSN";
                case 6U: return "R_OR1K_INSN_REL_26";
                case 7U: return "R_OR1K_GNU_VTENTRY";
                case 8U: return "R_OR1K_GNU_VTINHERIT";
                case 9U: return "R_OR1K_32_PCREL";
                case 10U: return "R_OR1K_16_PCREL";
                case 11U: return "R_OR1K_8_PCREL";
                case 12U: return "R_OR1K_GOTPC_HI16";
                case 13U: return "R_OR1K_GOTPC_LO16";
                case 14U: return "R_OR1K_GOT16";
                case 15U: return "R_OR1K_PLT26";
                case 16U: return "R_OR1K_GOTOFF_HI16";
                case 17U: return "R_OR1K_GOTOFF_LO16";
                case 18U: return "R_OR1K_COPY";
                case 19U: return "R_OR1K_GLOB_DAT";
                case 20U: return "R_OR1K_JMP_SLOT";
                case 21U: return "R_OR1K_RELATIVE";
                case 22U: return "R_OR1K_TLS_GD_HI16";
                case 23U: return "R_OR1K_TLS_GD_LO16";
                case 24U: return "R_OR1K_TLS_LDM_HI16";
                case 25U: return "R_OR1K_TLS_LDM_LO16";
                case 26U: return "R_OR1K_TLS_LDO_HI16";
                case 27U: return "R_OR1K_TLS_LDO_LO16";
                case 28U: return "R_OR1K_TLS_IE_HI16";
                case 29U: return "R_OR1K_TLS_IE_LO16";
                case 30U: return "R_OR1K_TLS_LE_HI16";
                case 31U: return "R_OR1K_TLS_LE_LO16";
                case 32U: return "R_OR1K_TLS_TPOFF";
                case 33U: return "R_OR1K_TLS_DTPOFF";
                case 34U: return "R_OR1K_TLS_DTPMOD";
                default: return "Unknown";
            }
        case 93U:
            switch (type) {
                case 0U: return "R_ARC_NONE";
                case 1U: return "R_ARC_8";
                case 2U: return "R_ARC_16";
                case 3U: return "R_ARC_24";
                case 4U: return "R_ARC_32";
                case 6U: return "R_ARC_B22_PCREL";
                case 7U: return "R_ARC_H30";
                case 8U: return "R_ARC_N8";
                case 9U: return "R_ARC_N16";
                case 10U: return "R_ARC_N24";
                case 11U: return "R_ARC_N32";
                case 12U: return "R_ARC_SDA";
                case 13U: return "R_ARC_SECTOFF";
                case 14U: return "R_ARC_S21H_PCREL";
                case 15U: return "R_ARC_S21W_PCREL";
                case 16U: return "R_ARC_S25H_PCREL";
                case 17U: return "R_ARC_S25W_PCREL";
                case 18U: return "R_ARC_SDA32";
                case 19U: return "R_ARC_SDA_LDST";
                case 20U: return "R_ARC_SDA_LDST1";
                case 21U: return "R_ARC_SDA_LDST2";
                case 22U: return "R_ARC_SDA16_LD";
                case 23U: return "R_ARC_SDA16_LD1";
                case 24U: return "R_ARC_SDA16_LD2";
                case 25U: return "R_ARC_S13_PCREL";
                case 26U: return "R_ARC_W";
                case 27U: return "R_ARC_32_ME";
                case 28U: return "R_ARC_N32_ME";
                case 29U: return "R_ARC_SECTOFF_ME";
                case 30U: return "R_ARC_SDA32_ME";
                case 31U: return "R_ARC_W_ME";
                case 32U: return "R_ARC_H30_ME";
                case 33U: return "R_ARC_SECTOFF_U8";
                case 34U: return "R_ARC_SECTOFF_S9";
                case 41U: return "R_ARC_SECTOFF_ME_1";
                case 42U: return "R_ARC_SECTOFF_ME_2";
                case 43U: return "R_ARC_SECTOFF_1";
                case 44U: return "R_ARC_SECTOFF_2";
                case 45U: return "R_ARC_SDA_12";
                case 48U: return "R_ARC_SDA16_ST2";
                case 49U: return "R_ARC_32_PCREL";
                case 50U: return "R_ARC_PC32";
                case 51U: return "R_ARC_GOTPC32";
                case 52U: return "R_ARC_PLT32";
                case 53U: return "R_ARC_COPY";
                case 54U: return "R_ARC_GLOB_DAT";
                case 55U: return "R_ARC_JMP_SLOT";
                case 56U: return "R_ARC_RELATIVE";
                case 57U: return "R_ARC_GOTOFF";
                case 58U: return "R_ARC_GOTPC";
                case 59U: return "R_ARC_GOT32";
                case 60U: return "R_ARC_S21W_PCREL_PLT";
                case 61U: return "R_ARC_S25H_PCREL_PLT";
                case 63U: return "R_ARC_JLI_SECTOFF";
                case 66U: return "R_ARC_TLS_DTPMOD";
                case 67U: return "R_ARC_TLS_DTPOFF";
                case 68U: return "R_ARC_TLS_TPOFF";
                case 69U: return "R_ARC_TLS_GD_GOT";
                case 70U: return "R_ARC_TLS_GD_LD";
                case 71U: return "R_ARC_TLS_GD_CALL";
                case 72U: return "R_ARC_TLS_IE_GOT";
                case 73U: return "R_ARC_TLS_DTPOFF_S9";
                case 74U: return "R_ARC_TLS_LE_S9";
                case 75U: return "R_ARC_TLS_LE_32";
                case 76U: return "R_ARC_S25W_PCREL_PLT";
                case 77U: return "R_ARC_S21H_PCREL_PLT";
                case 78U: return "R_ARC_NPS_CMEM16";
                default: return "Unknown";
            }
        case 113U:
            switch (type) {
                case 0U: return "R_NIOS2_NONE";
                case 1U: return "R_NIOS2_S16";
                case 2U: return "R_NIOS2_U16";
                case 3U: return "R_NIOS2_PCREL16";
                case 4U: return "R_NIOS2_CALL26";
                case 5U: return "R_NIOS2_IMM5";
                case 6U: return "R_NIOS2_CACHE_OPX";
                case 7U: return "R_NIOS2_IMM6";
                case 8U: return "R_NIOS2_IMM8";
                case 9U: return "R_NIOS2_HI16";
                case 10U: return "R_NIOS2_LO16";
                case 11U: return "R_NIOS2_HIADJ16";
                case 12U: return "R_NIOS2_BFD_RELOC_32";
                case 13U: return "R_NIOS2_BFD_RELOC_16";
                case 14U: return "R_NIOS2_BFD_RELOC_8";
                case 15U: return "R_NIOS2_GPREL";
                case 16U: return "R_NIOS2_GNU_VTINHERIT";
                case 17U: return "R_NIOS2_GNU_VTENTRY";
                case 18U: return "R_NIOS2_UJMP";
                case 19U: return "R_NIOS2_CJMP";
                case 20U: return "R_NIOS2_CALLR";
                case 21U: return "R_NIOS2_ALIGN";
                case 22U: return "R_NIOS2_GOT16";
                case 23U: return "R_NIOS2_CALL16";
                case 24U: return "R_NIOS2_GOTOFF_LO";
                case 25U: return "R_NIOS2_GOTOFF_HA";
                case 26U: return "R_NIOS2_PCREL_LO";
                case 27U: return "R_NIOS2_PCREL_HA";
                case 28U: return "R_NIOS2_TLS_GD16";
                case 29U: return "R_NIOS2_TLS_LDM16";
                case 30U: return "R_NIOS2_TLS_LDO16";
                case 31U: return "R_NIOS2_TLS_IE16";
                case 32U: return "R_NIOS2_TLS_LE16";
                case 33U: return "R_NIOS2_TLS_DTPMOD";
                case 34U: return "R_NIOS2_TLS_DTPREL";
                case 35U: return "R_NIOS2_TLS_TPREL";
                case 36U: return "R_NIOS2_COPY";
                case 37U: return "R_NIOS2_GLOB_DAT";
                case 38U: return "R_NIOS2_JUMP_SLOT";
                case 39U: return "R_NIOS2_RELATIVE";
                case 40U: return "R_NIOS2_GOTOFF";
                case 41U: return "R_NIOS2_CALL26_NOAT";
                case 42U: return "R_NIOS2_GOT_LO";
                case 43U: return "R_NIOS2_GOT_HA";
                case 44U: return "R_NIOS2_CALL_LO";
                case 45U: return "R_NIOS2_CALL_HA";
                default: return "Unknown";
            }
        case 258U:
            switch (type) {
                case 0U: return "R_LARCH_NONE";
                case 1U: return "R_LARCH_32";
                case 2U: return "R_LARCH_64";
                case 3U: return "R_LARCH_RELATIVE";
                case 4U: return "R_LARCH_COPY";
                case 5U: return "R_LARCH_JUMP_SLOT";
                case 6U: return "R_LARCH_TLS_DTPMOD32";
                case 7U: return "R_LARCH_TLS_DTPMOD64";
                case 8U: return "R_LARCH_TLS_DTPREL32";
                case 9U: return "R_LARCH_TLS_DTPREL64";
                case 10U: return "R_LARCH_TLS_TPREL32";
                case 11U: return "R_LARCH_TLS_TPREL64";
                case 12U: return "R_LARCH_IRELATIVE";
                case 13U: return "R_LARCH_TLS_DESC32";
                case 14U: return "R_LARCH_TLS_DESC64";
                case 20U: return "R_LARCH_MARK_LA";
                case 21U: return "R_LARCH_MARK_PCREL";
                case 22U: return "R_LARCH_SOP_PUSH_PCREL";
                case 23U: return "R_LARCH_SOP_PUSH_ABSOLUTE";
                case 24U: return "R_LARCH_SOP_PUSH_DUP";
                case 25U: return "R_LARCH_SOP_PUSH_GPREL";
                case 26U: return "R_LARCH_SOP_PUSH_TLS_TPREL";
                case 27U: return "R_LARCH_SOP_PUSH_TLS_GOT";
                case 28U: return "R_LARCH_SOP_PUSH_TLS_GD";
                case 29U: return "R_LARCH_SOP_PUSH_PLT_PCREL";
                case 30U: return "R_LARCH_SOP_ASSERT";
                case 31U: return "R_LARCH_SOP_NOT";
                case 32U: return "R_LARCH_SOP_SUB";
                case 33U: return "R_LARCH_SOP_SL";
                case 34U: return "R_LARCH_SOP_SR";
                case 35U: return "R_LARCH_SOP_ADD";
                case 36U: return "R_LARCH_SOP_AND";
                case 37U: return "R_LARCH_SOP_IF_ELSE";
                case 38U: return "R_LARCH_SOP_POP_32_S_10_5";
                case 39U: return "R_LARCH_SOP_POP_32_U_10_12";
                case 40U: return "R_LARCH_SOP_POP_32_S_10_12";
                case 41U: return "R_LARCH_SOP_POP_32_S_10_16";
                case 42U: return "R_LARCH_SOP_POP_32_S_10_16_S2";
                case 43U: return "R_LARCH_SOP_POP_32_S_5_20";
                case 44U: return "R_LARCH_SOP_POP_32_S_0_5_10_16_S2";
                case 45U: return "R_LARCH_SOP_POP_32_S_0_10_10_16_S2";
                case 46U: return "R_LARCH_SOP_POP_32_U";
                case 47U: return "R_LARCH_ADD8";
                case 48U: return "R_LARCH_ADD16";
                case 49U: return "R_LARCH_ADD24";
                case 50U: return "R_LARCH_ADD32";
                case 51U: return "R_LARCH_ADD64";
                case 52U: return "R_LARCH_SUB8";
                case 53U: return "R_LARCH_SUB16";
                case 54U: return "R_LARCH_SUB24";
                case 55U: return "R_LARCH_SUB32";
                case 56U: return "R_LARCH_SUB64";
                case 57U: return "R_LARCH_GNU_VTINHERIT";
                case 58U: return "R_LARCH_GNU_VTENTRY";
                case 64U: return "R_LARCH_B16";
                case 65U: return "R_LARCH_B21";
                case 66U: return "R_LARCH_B26";
                case 67U: return "R_LARCH_ABS_HI20";
                case 68U: return "R_LARCH_ABS_LO12";
                case 69U: return "R_LARCH_ABS64_LO20";
                case 70U: return "R_LARCH_ABS64_HI12";
                case 71U: return "R_LARCH_PCALA_HI20";
                case 72U: return "R_LARCH_PCALA_LO12";
                case 73U: return "R_LARCH_PCALA64_LO20";
                case 74U: return "R_LARCH_PCALA64_HI12";
                case 75U: return "R_LARCH_GOT_PC_HI20";
                case 76U: return "R_LARCH_GOT_PC_LO12";
                case 77U: return "R_LARCH_GOT64_PC_LO20";
                case 78U: return "R_LARCH_GOT64_PC_HI12";
                case 79U: return "R_LARCH_GOT_HI20";
                case 80U: return "R_LARCH_GOT_LO12";
                case 81U: return "R_LARCH_GOT64_LO20";
                case 82U: return "R_LARCH_GOT64_HI12";
                case 83U: return "R_LARCH_TLS_LE_HI20";
                case 84U: return "R_LARCH_TLS_LE_LO12";
                case 85U: return "R_LARCH_TLS_LE64_LO20";
                case 86U: return "R_LARCH_TLS_LE64_HI12";
                case 87U: return "R_LARCH_TLS_IE_PC_HI20";
                case 88U: return "R_LARCH_TLS_IE_PC_LO12";
                case 89U: return "R_LARCH_TLS_IE64_PC_LO20";
                case 90U: return "R_LARCH_TLS_IE64_PC_HI12";
                case 91U: return "R_LARCH_TLS_IE_HI20";
                case 92U: return "R_LARCH_TLS_IE_LO12";
                case 93U: return "R_LARCH_TLS_IE64_LO20";
                case 94U: return "R_LARCH_TLS_IE64_HI12";
                case 95U: return "R_LARCH_TLS_LD_PC_HI20";
                case 96U: return "R_LARCH_TLS_LD_HI20";
                case 97U: return "R_LARCH_TLS_GD_PC_HI20";
                case 98U: return "R_LARCH_TLS_GD_HI20";
                case 99U: return "R_LARCH_32_PCREL";
                case 100U: return "R_LARCH_RELAX";
                case 101U: return "R_LARCH_DELETE";
                case 102U: return "R_LARCH_ALIGN";
                case 103U: return "R_LARCH_PCREL20_S2";
                case 104U: return "R_LARCH_CFA";
                case 105U: return "R_LARCH_ADD6";
                case 106U: return "R_LARCH_SUB6";
                case 107U: return "R_LARCH_ADD_ULEB128";
                case 108U: return "R_LARCH_SUB_ULEB128";
                case 109U: return "R_LARCH_64_PCREL";
                case 110U: return "R_LARCH_CALL36";
                case 111U: return "R_LARCH_TLS_DESC_PC_HI20";
                case 112U: return "R_LARCH_TLS_DESC_PC_LO12";
                case 113U: return "R_LARCH_TLS_DESC64_PC_LO20";
                case 114U: return "R_LARCH_TLS_DESC64_PC_HI12";
                case 115U: return "R_LARCH_TLS_DESC_HI20";
                case 116U: return "R_LARCH_TLS_DESC_LO12";
                case 117U: return "R_LARCH_TLS_DESC64_LO20";
                case 118U: return "R_LARCH_TLS_DESC64_HI12";
                case 119U: return "R_LARCH_TLS_DESC_LD";
                case 120U: return "R_LARCH_TLS_DESC_CALL";
                case 121U: return "R_LARCH_TLS_LE_HI20_R";
                case 122U: return "R_LARCH_TLS_LE_ADD_R";
                case 123U: return "R_LARCH_TLS_LE_LO12_R";
                case 124U: return "R_LARCH_TLS_LD_PCREL20_S2";
                case 125U: return "R_LARCH_TLS_GD_PCREL20_S2";
                case 126U: return "R_LARCH_TLS_DESC_PCREL20_S2";
                default: return "Unknown";
            }
        case 36902U:
            switch (type) {
                case 0U: return "R_ALPHA_NONE";
                case 1U: return "R_ALPHA_REFLONG";
                case 2U: return "R_ALPHA_REFQUAD";
                case 3U: return "R_ALPHA_GPREL32";
                case 4U: return "R_ALPHA_LITERAL";
                case 5U: return "R_ALPHA_LITUSE";
                case 6U: return "R_ALPHA_GPDISP";
                case 7U: return "R_ALPHA_BRADDR";
                case 8U: return "R_ALPHA_HINT";
                case 9U: return "R_ALPHA_SREL16";
                case 10U: return "R_ALPHA_SREL32";
                case 11U: return "R_ALPHA_SREL64";
                case 17U: return "R_ALPHA_GPRELHIGH";
                case 18U: return "R_ALPHA_GPRELLOW";
                case 19U: return "R_ALPHA_GPREL16";
                case 24U: return "R_ALPHA_COPY";
                case 25U: return "R_ALPHA_GLOB_DAT";
                case 26U: return "R_ALPHA_JMP_SLOT";
                case 27U: return "R_ALPHA_RELATIVE";
                case 28U: return "R_ALPHA_TLS_GD_HI";
                case 29U: return "R_ALPHA_TLSGD";
                case 30U: return "R_ALPHA_TLS_LDM";
                case 31U: return "R_ALPHA_DTPMOD64";
                case 32U: return "R_ALPHA_GOTDTPREL";
                case 33U: return "R_ALPHA_DTPREL64";
                case 34U: return "R_ALPHA_DTPRELHI";
                case 35U: return "R_ALPHA_DTPRELLO";
                case 36U: return "R_ALPHA_DTPREL16";
                case 37U: return "R_ALPHA_GOTTPREL";
                case 38U: return "R_ALPHA_TPREL64";
                case 39U: return "R_ALPHA_TPRELHI";
                case 40U: return "R_ALPHA_TPRELLO";
                case 41U: return "R_ALPHA_TPREL16";
                default: return "Unknown";
            }
        case 36929U:
            switch (type) {
                case 0U: return "R_M32R_NONE";
                case 1U: return "R_M32R_16";
                case 2U: return "R_M32R_32";
                case 3U: return "R_M32R_24";
                case 4U: return "R_M32R_10_PCREL";
                case 5U: return "R_M32R_18_PCREL";
                case 6U: return "R_M32R_26_PCREL";
                case 7U: return "R_M32R_HI16_ULO";
                case 8U: return "R_M32R_HI16_SLO";
                case 9U: return "R_M32R_LO16";
                case 10U: return "R_M32R_SDA16";
                case 11U: return "R_M32R_GNU_VTINHERIT";
                case 12U: return "R_M32R_GNU_VTENTRY";
                case 33U: return "R_M32R_16_RELA";
                case 34U: return "R_M32R_32_RELA";
                case 35U: return "R_M32R_24_RELA";
                case 36U: return "R_M32R_10_PCREL_RELA";
                case 37U: return "R_M32R_18_PCREL_RELA";
                case 38U: return "R_M32R_26_PCREL_RELA";
                case 39U: return "R_M32R_HI16_ULO_RELA";
                case 40U: return "R_M32R_HI16_SLO_RELA";
                case 41U: return "R_M32R_LO16_RELA";
                case 42U: return "R_M32R_SDA16_RELA";
                case 43U: return "R_M32R_RELA_GNU_VTINHERIT";
                case 44U: return "R_M32R_RELA_GNU_VTENTRY";
                case 45U: return "R_M32R_REL32";
                case 48U: return "R_M32R_GOT24";
                case 49U: return "R_M32R_26_PLTREL";
                case 50U: return "R_M32R_COPY";
                case 51U: return "R_M32R_GLOB_DAT";
                case 52U: return "R_M32R_JMP_SLOT";
                case 53U: return "R_M32R_RELATIVE";
                case 54U: return "R_M32R_GOTOFF";
                case 55U: return "R_M32R_GOTPC24";
                case 56U: return "R_M32R_GOT16_HI_ULO";
                case 57U: return "R_M32R_GOT16_HI_SLO";
                case 58U: return "R_M32R_GOT16_LO";
                case 59U: return "R_M32R_GOTPC_HI_ULO";
                case 60U: return "R_M32R_GOTPC_HI_SLO";
                case 61U: return "R_M32R_GOTPC_LO";
                case 62U: return "R_M32R_GOTOFF_HI_ULO";
                case 63U: return "R_M32R_GOTOFF_HI_SLO";
                case 64U: return "R_M32R_GOTOFF_LO";
                default: return "Unknown";
            }
        case 41872U:
            switch (type) {
                case 0U: return "R_390_NONE";
                case 1U: return "R_390_8";
                case 2U: return "R_390_12";
                case 3U: return "R_390_16";
                case 4U: return "R_390_32";
                case 5U: return "R_390_PC32";
                case 6U: return "R_390_GOT12";
                case 7U: return "R_390_GOT32";
                case 8U: return "R_390_PLT32";
                case 9U: return "R_390_COPY";
                case 10U: return "R_390_GLOB_DAT";
                case 11U: return "R_390_JMP_SLOT";
                case 12U: return "R_390_RELATIVE";
                case 13U: return "R_390_GOTOFF32";
                case 14U: return "R_390_GOTPC";
                case 15U: return "R_390_GOT16";
                case 16U: return "R_390_PC16";
                case 17U: return "R_390_PC16DBL";
                case 18U: return "R_390_PLT16DBL";
                case 19U: return "R_390_PC32DBL";
                case 20U: return "R_390_PLT32DBL";
                case 21U: return "R_390_GOTPCDBL";
                case 22U: return "R_390_64";
                case 23U: return "R_390_PC64";
                case 24U: return "R_390_GOT64";
                case 25U: return "R_390_PLT64";
                case 26U: return "R_390_GOTENT";
                case 27U: return "R_390_GOTOFF16";
                case 28U: return "R_390_GOTOFF64";
                case 29U: return "R_390_GOTPLT12";
                case 30U: return "R_390_GOTPLT16";
                case 31U: return "R_390_GOTPLT32";
                case 32U: return "R_390_GOTPLT64";
                case 33U: return "R_390_GOTPLTENT";
                case 34U: return "R_390_PLTOFF16";
                case 35U: return "R_390_PLTOFF32";
                case 36U: return "R_390_PLTOFF64";
                case 37U: return "R_390_TLS_LOAD";
                case 38U: return "R_390_TLS_GDCALL";
                case 39U: return "R_390_TLS_LDCALL";
                case 40U: return "R_390_TLS_GD32";
                case 41U: return "R_390_TLS_GD64";
                case 42U: return "R_390_TLS_GOTIE12";
                case 43U: return "R_390_TLS_GOTIE32";
                case 44U: return "R_390_TLS_GOTIE64";
                case 45U: return "R_390_TLS_LDM32";
                case 46U: return "R_390_TLS_LDM64";
                case 47U: return "R_390_TLS_IE32";
                case 48U: return "R_390_TLS_IE64";
                case 49U: return "R_390_TLS_IEENT";
                case 50U: return "R_390_TLS_LE32";
                case 51U: return "R_390_TLS_LE64";
                case 52U: return "R_390_TLS_LDO32";
                case 53U: return "R_390_TLS_LDO64";
                case 54U: return "R_390_TLS_DTPMOD";
                case 55U: return "R_390_TLS_DTPOFF";
                case 56U: return "R_390_TLS_TPOFF";
                case 57U: return "R_390_20";
                case 58U: return "R_390_GOT20";
                case 59U: return "R_390_GOTPLT20";
                case 60U: return "R_390_TLS_GOTIE20";
                case 61U: return "R_390_IRELATIVE";
                default: return "Unknown";
            }
        case 48879U:
            switch (type) {
                case 0U: return "R_MN10300_NONE";
                case 1U: return "R_MN10300_32";
                case 2U: return "R_MN10300_16";
                case 3U: return "R_MN10300_8";
                case 4U: return "R_MN10300_PCREL32";
                case 5U: return "R_MN10300_PCREL16";
                case 6U: return "R_MN10300_PCREL8";
                case 7U: return "R_MN10300_GNU_VTINHERIT";
                case 8U: return "R_MN10300_GNU_VTENTRY";
                case 9U: return "R_MN10300_24";
                case 10U: return "R_MN10300_GOTPC32";
                case 11U: return "R_MN10300_GOTPC16";
                case 12U: return "R_MN10300_GOTOFF32";
                case 13U: return "R_MN10300_GOTOFF24";
                case 14U: return "R_MN10300_GOTOFF16";
                case 15U: return "R_MN10300_PLT32";
                case 16U: return "R_MN10300_PLT16";
                case 17U: return "R_MN10300_GOT32";
                case 18U: return "R_MN10300_GOT24";
                case 19U: return "R_MN10300_GOT16";
                case 20U: return "R_MN10300_COPY";
                case 21U: return "R_MN10300_GLOB_DAT";
                case 22U: return "R_MN10300_JMP_SLOT";
                case 23U: return "R_MN10300_RELATIVE";
                case 24U: return "R_MN10300_TLS_GD";
                case 25U: return "R_MN10300_TLS_LD";
                case 26U: return "R_MN10300_TLS_LDO";
                case 27U: return "R_MN10300_TLS_GOTIE";
                case 28U: return "R_MN10300_TLS_IE";
                case 29U: return "R_MN10300_TLS_LE";
                case 30U: return "R_MN10300_TLS_DTPMOD";
                case 31U: return "R_MN10300_TLS_DTPOFF";
                case 32U: return "R_MN10300_TLS_TPOFF";
                case 33U: return "R_MN10300_SYM_DIFF";
                case 34U: return "R_MN10300_ALIGN";
                default: return "Unknown";
            }
        default: return "Unknown";
    }
}

const char *xx_elf_dynamic_tag_name(uint64_t tag)
{
    switch (tag) {
        case UINT64_C(0): return "NULL";
        case UINT64_C(1): return "NEEDED";
        case UINT64_C(2): return "PLTRELSZ";
        case UINT64_C(3): return "PLTGOT";
        case UINT64_C(4): return "HASH";
        case UINT64_C(5): return "STRTAB";
        case UINT64_C(6): return "SYMTAB";
        case UINT64_C(7): return "RELA";
        case UINT64_C(8): return "RELASZ";
        case UINT64_C(9): return "RELAENT";
        case UINT64_C(10): return "STRSZ";
        case UINT64_C(11): return "SYMENT";
        case UINT64_C(12): return "INIT";
        case UINT64_C(13): return "FINI";
        case UINT64_C(14): return "SONAME";
        case UINT64_C(15): return "RPATH";
        case UINT64_C(16): return "SYMBOLIC";
        case UINT64_C(17): return "REL";
        case UINT64_C(18): return "RELSZ";
        case UINT64_C(19): return "RELENT";
        case UINT64_C(20): return "PLTREL";
        case UINT64_C(21): return "DEBUG";
        case UINT64_C(22): return "TEXTREL";
        case UINT64_C(23): return "JMPREL";
        case UINT64_C(24): return "BIND_NOW";
        case UINT64_C(25): return "INIT_ARRAY";
        case UINT64_C(26): return "FINI_ARRAY";
        case UINT64_C(27): return "INIT_ARRAYSZ";
        case UINT64_C(28): return "FINI_ARRAYSZ";
        case UINT64_C(29): return "RUNPATH";
        case UINT64_C(30): return "FLAGS";
        case UINT64_C(32): return "PREINIT_ARRAY";
        case UINT64_C(33): return "PREINIT_ARRAYSZ";
        case UINT64_C(34): return "SYMTAB_SHNDX";
        case UINT64_C(35): return "RELRSZ";
        case UINT64_C(36): return "RELR";
        case UINT64_C(37): return "RELRENT";
        case UINT64_C(1610612749): return "SUNW_AUXILIARY";
        case UINT64_C(1610612751): return "SUNW_FILTER";
        case UINT64_C(1879047669): return "GNU_PRELINKED";
        case UINT64_C(1879047670): return "GNU_CONFLICTSZ";
        case UINT64_C(1879047671): return "GNU_LIBLISTSZ";
        case UINT64_C(1879047672): return "CHECKSUM";
        case UINT64_C(1879047673): return "PLTPADSZ";
        case UINT64_C(1879047674): return "MOVEENT";
        case UINT64_C(1879047675): return "MOVESZ";
        case UINT64_C(1879047676): return "FEATURE_1";
        case UINT64_C(1879047677): return "POSFLAG_1";
        case UINT64_C(1879047678): return "SYMINSZ";
        case UINT64_C(1879047679): return "SYMINENT";
        case UINT64_C(1879047925): return "GNU_HASH";
        case UINT64_C(1879047926): return "TLSDESC_PLT";
        case UINT64_C(1879047927): return "TLSDESC_GOT";
        case UINT64_C(1879047928): return "GNU_CONFLICT";
        case UINT64_C(1879047929): return "GNU_LIBLIST";
        case UINT64_C(1879047930): return "CONFIG";
        case UINT64_C(1879047931): return "DEPAUDIT";
        case UINT64_C(1879047932): return "AUDIT";
        case UINT64_C(1879047933): return "PLTPAD";
        case UINT64_C(1879047934): return "MOVETAB";
        case UINT64_C(1879047935): return "SYMINFO";
        case UINT64_C(1879048176): return "VERSYM";
        case UINT64_C(1879048185): return "RELACOUNT";
        case UINT64_C(1879048186): return "RELCOUNT";
        case UINT64_C(1879048187): return "FLAGS_1";
        case UINT64_C(1879048188): return "VERDEF";
        case UINT64_C(1879048189): return "VERDEFNUM";
        case UINT64_C(1879048190): return "VERNEED";
        case UINT64_C(1879048191): return "VERNEEDNUM";
        case UINT64_C(2147483645): return "AUXILIARY";
        case UINT64_C(2147483647): return "FILTER";
        default: return "Unknown";
    }
}

/** Overlay processor dynamic tag names on the generic ABI namespace. */
static const char *elf_dynamic_machine_tag_name(uint16_t machine, uint64_t tag)
{
    switch (machine) {
        case 8U:
            switch (tag) {
                case UINT64_C(1879048193): return "MIPS_RLD_VERSION";
                case UINT64_C(1879048194): return "MIPS_TIME_STAMP";
                case UINT64_C(1879048195): return "MIPS_ICHECKSUM";
                case UINT64_C(1879048196): return "MIPS_IVERSION";
                case UINT64_C(1879048197): return "MIPS_FLAGS";
                case UINT64_C(1879048198): return "MIPS_BASE_ADDRESS";
                case UINT64_C(1879048199): return "MIPS_MSYM";
                case UINT64_C(1879048200): return "MIPS_CONFLICT";
                case UINT64_C(1879048201): return "MIPS_LIBLIST";
                case UINT64_C(1879048202): return "MIPS_LOCAL_GOTNO";
                case UINT64_C(1879048203): return "MIPS_CONFLICTNO";
                case UINT64_C(1879048208): return "MIPS_LIBLISTNO";
                case UINT64_C(1879048209): return "MIPS_SYMTABNO";
                case UINT64_C(1879048210): return "MIPS_UNREFEXTNO";
                case UINT64_C(1879048211): return "MIPS_GOTSYM";
                case UINT64_C(1879048212): return "MIPS_HIPAGENO";
                case UINT64_C(1879048214): return "MIPS_RLD_MAP";
                case UINT64_C(1879048215): return "MIPS_DELTA_CLASS";
                case UINT64_C(1879048216): return "MIPS_DELTA_CLASS_NO";
                case UINT64_C(1879048217): return "MIPS_DELTA_INSTANCE";
                case UINT64_C(1879048218): return "MIPS_DELTA_INSTANCE_NO";
                case UINT64_C(1879048219): return "MIPS_DELTA_RELOC";
                case UINT64_C(1879048220): return "MIPS_DELTA_RELOC_NO";
                case UINT64_C(1879048221): return "MIPS_DELTA_SYM";
                case UINT64_C(1879048222): return "MIPS_DELTA_SYM_NO";
                case UINT64_C(1879048224): return "MIPS_DELTA_CLASSSYM";
                case UINT64_C(1879048225): return "MIPS_DELTA_CLASSSYM_NO";
                case UINT64_C(1879048226): return "MIPS_CXX_FLAGS";
                case UINT64_C(1879048227): return "MIPS_PIXIE_INIT";
                case UINT64_C(1879048228): return "MIPS_SYMBOL_LIB";
                case UINT64_C(1879048229): return "MIPS_LOCALPAGE_GOTIDX";
                case UINT64_C(1879048230): return "MIPS_LOCAL_GOTIDX";
                case UINT64_C(1879048231): return "MIPS_HIDDEN_GOTIDX";
                case UINT64_C(1879048232): return "MIPS_PROTECTED_GOTIDX";
                case UINT64_C(1879048233): return "MIPS_OPTIONS";
                case UINT64_C(1879048234): return "MIPS_INTERFACE";
                case UINT64_C(1879048235): return "MIPS_DYNSTR_ALIGN";
                case UINT64_C(1879048236): return "MIPS_INTERFACE_SIZE";
                case UINT64_C(1879048237): return "MIPS_RLD_TEXT_RESOLVE_ADDR";
                case UINT64_C(1879048238): return "MIPS_PERF_SUFFIX";
                case UINT64_C(1879048239): return "MIPS_COMPACT_SIZE";
                case UINT64_C(1879048240): return "MIPS_GP_VALUE";
                case UINT64_C(1879048241): return "MIPS_AUX_DYNAMIC";
                case UINT64_C(1879048242): return "MIPS_PLTGOT";
                case UINT64_C(1879048244): return "MIPS_RWPLT";
                case UINT64_C(1879048245): return "MIPS_RLD_MAP_REL";
                case UINT64_C(1879048246): return "MIPS_XHASH";
                default: break;
            }
            break;
        case 10U:
            switch (tag) {
                case UINT64_C(1879048193): return "MIPS_RLD_VERSION";
                case UINT64_C(1879048194): return "MIPS_TIME_STAMP";
                case UINT64_C(1879048195): return "MIPS_ICHECKSUM";
                case UINT64_C(1879048196): return "MIPS_IVERSION";
                case UINT64_C(1879048197): return "MIPS_FLAGS";
                case UINT64_C(1879048198): return "MIPS_BASE_ADDRESS";
                case UINT64_C(1879048199): return "MIPS_MSYM";
                case UINT64_C(1879048200): return "MIPS_CONFLICT";
                case UINT64_C(1879048201): return "MIPS_LIBLIST";
                case UINT64_C(1879048202): return "MIPS_LOCAL_GOTNO";
                case UINT64_C(1879048203): return "MIPS_CONFLICTNO";
                case UINT64_C(1879048208): return "MIPS_LIBLISTNO";
                case UINT64_C(1879048209): return "MIPS_SYMTABNO";
                case UINT64_C(1879048210): return "MIPS_UNREFEXTNO";
                case UINT64_C(1879048211): return "MIPS_GOTSYM";
                case UINT64_C(1879048212): return "MIPS_HIPAGENO";
                case UINT64_C(1879048214): return "MIPS_RLD_MAP";
                case UINT64_C(1879048215): return "MIPS_DELTA_CLASS";
                case UINT64_C(1879048216): return "MIPS_DELTA_CLASS_NO";
                case UINT64_C(1879048217): return "MIPS_DELTA_INSTANCE";
                case UINT64_C(1879048218): return "MIPS_DELTA_INSTANCE_NO";
                case UINT64_C(1879048219): return "MIPS_DELTA_RELOC";
                case UINT64_C(1879048220): return "MIPS_DELTA_RELOC_NO";
                case UINT64_C(1879048221): return "MIPS_DELTA_SYM";
                case UINT64_C(1879048222): return "MIPS_DELTA_SYM_NO";
                case UINT64_C(1879048224): return "MIPS_DELTA_CLASSSYM";
                case UINT64_C(1879048225): return "MIPS_DELTA_CLASSSYM_NO";
                case UINT64_C(1879048226): return "MIPS_CXX_FLAGS";
                case UINT64_C(1879048227): return "MIPS_PIXIE_INIT";
                case UINT64_C(1879048228): return "MIPS_SYMBOL_LIB";
                case UINT64_C(1879048229): return "MIPS_LOCALPAGE_GOTIDX";
                case UINT64_C(1879048230): return "MIPS_LOCAL_GOTIDX";
                case UINT64_C(1879048231): return "MIPS_HIDDEN_GOTIDX";
                case UINT64_C(1879048232): return "MIPS_PROTECTED_GOTIDX";
                case UINT64_C(1879048233): return "MIPS_OPTIONS";
                case UINT64_C(1879048234): return "MIPS_INTERFACE";
                case UINT64_C(1879048235): return "MIPS_DYNSTR_ALIGN";
                case UINT64_C(1879048236): return "MIPS_INTERFACE_SIZE";
                case UINT64_C(1879048237): return "MIPS_RLD_TEXT_RESOLVE_ADDR";
                case UINT64_C(1879048238): return "MIPS_PERF_SUFFIX";
                case UINT64_C(1879048239): return "MIPS_COMPACT_SIZE";
                case UINT64_C(1879048240): return "MIPS_GP_VALUE";
                case UINT64_C(1879048241): return "MIPS_AUX_DYNAMIC";
                case UINT64_C(1879048242): return "MIPS_PLTGOT";
                case UINT64_C(1879048244): return "MIPS_RWPLT";
                case UINT64_C(1879048245): return "MIPS_RLD_MAP_REL";
                case UINT64_C(1879048246): return "MIPS_XHASH";
                default: break;
            }
            break;
        case 2U:
            switch (tag) {
                case UINT64_C(1879048193): return "SPARC_REGISTER";
                default: break;
            }
            break;
        case 18U:
            switch (tag) {
                case UINT64_C(1879048193): return "SPARC_REGISTER";
                default: break;
            }
            break;
        case 43U:
            switch (tag) {
                case UINT64_C(1879048193): return "SPARC_REGISTER";
                default: break;
            }
            break;
        case 20U:
            switch (tag) {
                case UINT64_C(1879048192): return "PPC_GOT";
                case UINT64_C(1879048193): return "PPC_OPT";
                default: break;
            }
            break;
        case 21U:
            switch (tag) {
                case UINT64_C(1879048192): return "PPC64_GLINK";
                case UINT64_C(1879048193): return "PPC64_OPD";
                case UINT64_C(1879048194): return "PPC64_OPDSZ";
                case UINT64_C(1879048195): return "PPC64_OPT";
                default: break;
            }
            break;
        case 183U:
            switch (tag) {
                case UINT64_C(1879048193): return "AARCH64_BTI_PLT";
                case UINT64_C(1879048195): return "AARCH64_PAC_PLT";
                case UINT64_C(1879048197): return "AARCH64_VARIANT_PCS";
                default: break;
            }
            break;
        case 243U:
            switch (tag) {
                case UINT64_C(1879048193): return "RISCV_VARIANT_CC";
                default: break;
            }
            break;
        case 50U:
            switch (tag) {
                case UINT64_C(1879048192): return "IA_64_PLT_RESERVE";
                default: break;
            }
            break;
        case 36902U:
            switch (tag) {
                case UINT64_C(1879048192): return "ALPHA_PLTRO";
                default: break;
            }
            break;
        case 113U:
            switch (tag) {
                case UINT64_C(1879048194): return "NIOS2_GP";
                default: break;
            }
            break;
        case 62U:
            switch (tag) {
                case UINT64_C(1879048192): return "X86_64_PLT";
                case UINT64_C(1879048193): return "X86_64_PLTSZ";
                case UINT64_C(1879048195): return "X86_64_PLTENT";
                default: break;
            }
            break;
        default: break;
    }
    return xx_elf_dynamic_tag_name(tag);
}

/* Bounded, lazy ELF note metadata. These helpers deliberately do not share the
 * historic inspection walk, whose lenient compatibility behavior is retained. */
#include "xxfclib/formats/executable/elf/xx_elf_notes.h"

/** Raw note-table window, alignment, and program/section type. */
typedef struct elf_notes_table {
    uint64_t start, size;
    uint32_t alignment, type;
} elf_notes_table;

struct xx_elf_note_cursor {
    const xx_elf *elf;
    xx_elf_note_options options;
    xx_elf_note_source source;
    uint32_t auto_program_type;
    uint64_t table_count, next_table, table_index, next_offset, note_index, work;
    elf_notes_table table;
    xx_elf_note current;
    bool active_table, present, valid, auto_all;
};

/** Publish a bounded metadata error through optional progress state. */
static bool elf_notes_error(xx_pd_struct *pd, int code, const char *message)
{
    xx_pd_set_error(pd, code, message);
    return false;
}

/** Poll cancellation and publish its reason. */
static bool elf_notes_stop(xx_pd_struct *pd)
{
    if (!xx_pd_is_stopped(pd)) return false;
    elf_notes_error(pd, XXFC_ERR_GENERIC, "ELF note traversal cancelled");
    return true;
}

/** Check the precondition of an already parsed ELF reader. */
/** Read checked bytes while preserving the device cursor. */
static bool elf_notes_ready(const xx_elf *elf, xx_pd_struct *pd)
{
    if (!elf || !elf->format.device || (elf->elf_class != XX_ELF_CLASS_32 && elf->elf_class != XX_ELF_CLASS_64) ||
        (elf->data_encoding != XX_ELF_DATA_LSB && elf->data_encoding != XX_ELF_DATA_MSB))
        return elf_notes_error(pd, XXFC_ERR_INVALID_ARG, "ELF notes require a parsed ELF reader");
    return !elf_notes_stop(pd);
}

/** Validate an ELF-relative window against the underlying device. */
static bool elf_notes_range(const xx_elf *elf, uint64_t offset, uint64_t size, xx_pd_struct *pd)
{
    int64_t total = elf && elf->format.device ? xx_io_total_size(elf->format.device) : -1;
    int64_t base = elf ? elf->format.base_address : -1;
    if (base < 0 || total < base || offset > (uint64_t)(total - base) || size > (uint64_t)(total - base) - offset)
        return elf_notes_error(pd, XXFC_ERR_OUT_OF_BOUNDS, "ELF note range outside input");
    return true;
}

static bool elf_notes_read(const xx_elf *elf, uint64_t offset, void *output, size_t size, xx_pd_struct *pd)
{
    if (elf_notes_stop(pd) || !elf_notes_range(elf, offset, size, pd)) return false;
    if (size && (!output || !xx_io_read_at(elf->format.device, elf->format.base_address + (int64_t)offset, output, size)))
        return elf_notes_error(pd, XXFC_ERR_IO, "Cannot read ELF note bytes");
    return true;
}

/** Decode a bounded scalar in the ELF byte order. */
static uint64_t elf_notes_word(const xx_elf *elf, const uint8_t *bytes, size_t width)
{
    return width == 8 ? xx_data_get_u64(bytes, width, 0, elf->data_encoding == XX_ELF_DATA_MSB)
                      : xx_data_get_u32(bytes, width, 0, elf->data_encoding == XX_ELF_DATA_MSB);
}

/** Round a table-relative position without overflowing its end. */
static bool elf_notes_round(uint64_t position, uint32_t alignment, uint64_t end, uint64_t *result)
{
    uint64_t padding = (alignment - (position & (alignment - 1U))) & (alignment - 1U);
    if (position > end || padding > end - position) return false;
    *result = position + padding;
    return true;
}

/** Return 1 for a note table, 0 for another header, -1 on malformed input. Raw
 * headers are read again because the loader may clamp an overlong p_filesz. */
static int elf_notes_get_table(const xx_elf *elf, xx_elf_note_source source, uint64_t index, uint32_t override_alignment,
                               elf_notes_table *table, xx_pd_struct *pd)
{
    uint8_t bytes[64];
    bool wide = elf->elf_class == XX_ELF_CLASS_64;
    bool program = source == XX_ELF_NOTE_SOURCE_PROGRAM;
    uint64_t count = program ? elf->program_header_count : elf->section_header_count;
    uint64_t header_start = program ? elf->program_header_offset : elf->section_header_offset;
    uint16_t stride = program ? elf->program_header_entry_size : elf->section_header_entry_size;
    size_t size = program ? (wide ? 56U : 32U) : (wide ? 64U : 40U);
    uint64_t header_offset, alignment;
    uint32_t type;
    if (index >= count || stride < size || index > (UINT64_MAX - header_start) / stride) {
        elf_notes_error(pd, XXFC_ERR_OUT_OF_BOUNDS, "ELF note header outside table");
        return -1;
    }
    header_offset = header_start + index * stride;
    if (!elf_notes_read(elf, header_offset, bytes, size, pd)) return -1;
    type = (uint32_t)elf_notes_word(elf, bytes + (program ? 0U : 4U), 4U);
    if (program ? (type != XX_ELF_PROGRAM_NOTE && type != XX_ELF_PROGRAM_GNU_PROPERTY) : type != XX_ELF_SECTION_NOTE) return 0;
    table->type = type;
    table->start = elf_notes_word(elf, bytes + (program ? (wide ? 8U : 4U) : (wide ? 24U : 16U)), wide ? 8U : 4U);
    table->size = elf_notes_word(elf, bytes + (program ? (wide ? 32U : 16U) : (wide ? 32U : 20U)), wide ? 8U : 4U);
    alignment = elf_notes_word(elf, bytes + (program ? (wide ? 48U : 28U) : (wide ? 48U : 32U)), wide ? 8U : 4U);
    table->alignment = override_alignment ? override_alignment : (alignment == 8U ? 8U : 4U);
    return elf_notes_range(elf, table->start, table->size, pd) ? 1 : -1;
}

/** Decode one note and its raw spans without copying its payload. */
static bool elf_notes_parse(const xx_elf *elf, xx_elf_note_source source, uint64_t table_index, const elf_notes_table *table,
                            uint64_t position, uint64_t index, xx_elf_note *result, uint64_t *next, xx_pd_struct *pd)
{
    uint8_t bytes[12];
    uint64_t name, descriptor, end, preview, i;
    uint32_t name_size, descriptor_size;
    if (position > table->size || table->size - position < sizeof(bytes))
        return elf_notes_error(pd, XXFC_ERR_OUT_OF_BOUNDS, "Truncated ELF note header");
    if (!elf_notes_read(elf, table->start + position, bytes, sizeof(bytes), pd)) return false;
    name_size = (uint32_t)elf_notes_word(elf, bytes, 4U);
    descriptor_size = (uint32_t)elf_notes_word(elf, bytes + 4, 4U);
    name = position + sizeof(bytes);
    if (name_size > table->size - name || !elf_notes_round(name + name_size, table->alignment, table->size, &descriptor) ||
        descriptor_size > table->size - descriptor || !elf_notes_round(descriptor + descriptor_size, table->alignment, table->size, &end))
        return elf_notes_error(pd, XXFC_ERR_OUT_OF_BOUNDS, "ELF note owner or descriptor exceeds table");
    xx_mem_zero(result, sizeof(*result));
    result->source = source;
    result->table_index = table_index;
    result->index = index;
    result->offset = table->start + position;
    result->size = end - position;
    result->name_offset = table->start + name;
    result->name_size = name_size;
    result->descriptor_offset = table->start + descriptor;
    result->descriptor_size = descriptor_size;
    result->type = (uint32_t)elf_notes_word(elf, bytes + 8, 4U);
    result->alignment = table->alignment;
    preview = name_size < sizeof(result->owner) ? name_size : sizeof(result->owner);
    if (preview && !elf_notes_read(elf, result->name_offset, result->owner, (size_t)preview, pd)) return false;
    for (i = 0; i < preview && result->owner[i]; ++i) {}
    result->owner_truncated = i == sizeof(result->owner);
    result->owner[sizeof(result->owner) - 1U] = 0;
    *next = end;
    return true;
}

/** Match public record spans to a fresh bounded decode before payload access. */
static bool elf_notes_validate(const xx_elf *elf, const xx_elf_note *note, xx_pd_struct *pd)
{
    elf_notes_table table;
    xx_elf_note actual;
    uint64_t relative, next;
    if (!elf_notes_ready(elf, pd) || !note) return false;
    if ((note->source != XX_ELF_NOTE_SOURCE_PROGRAM && note->source != XX_ELF_NOTE_SOURCE_SECTION) ||
        (note->alignment != 4U && note->alignment != 8U))
        return elf_notes_error(pd, XXFC_ERR_INVALID_ARG, "Invalid ELF note record source or alignment");
    if (elf_notes_get_table(elf, note->source, note->table_index, note->alignment, &table, pd) != 1) return false;
    if (note->offset < table.start || (relative = note->offset - table.start) >= table.size || (relative & (table.alignment - 1U)))
        return elf_notes_error(pd, XXFC_ERR_OUT_OF_BOUNDS, "ELF note header outside table");
    if (!elf_notes_parse(elf, note->source, note->table_index, &table, relative, UINT64_MAX, &actual, &next, pd)) return false;
    if (note->size != actual.size || note->name_offset != actual.name_offset || note->name_size != actual.name_size ||
        note->descriptor_offset != actual.descriptor_offset || note->descriptor_size != actual.descriptor_size || note->type != actual.type)
        return elf_notes_error(pd, XXFC_ERR_INVALID_ARG, "ELF note record differs from declared header");
    return true;
}

/** Test containment without adding untrusted offsets or sizes. */
static bool elf_notes_contains(uint64_t outer, uint64_t size, const elf_notes_table *inner)
{
    return inner->start >= outer && inner->start - outer <= size && inner->size <= size - (inner->start - outer);
}

/** Skip whole physical table aliases in AUTO while retaining unique sections. */
static int elf_notes_alias(xx_elf_note_cursor *cursor, uint64_t index, const elf_notes_table *table, xx_pd_struct *pd)
{
    const xx_elf *elf = cursor->elf;
    uint64_t i, end = cursor->source == XX_ELF_NOTE_SOURCE_PROGRAM && table->type == XX_ELF_PROGRAM_NOTE ? index : elf->program_header_count;
    for (i = 0U; i < end; ++i) {
        const xx_elf_program_header *program = &elf->program_headers[i];
        if (elf_notes_stop(pd)) return -1;
        if (++cursor->work > XX_ELF_NOTE_RECORD_LIMIT) { elf_notes_error(pd, XXFC_ERR_OUT_OF_BOUNDS, "ELF note alias traversal limit exceeded"); return -1; }
        if (program->type != XX_ELF_PROGRAM_NOTE && program->type != XX_ELF_PROGRAM_GNU_PROPERTY) continue;
        if (cursor->source == XX_ELF_NOTE_SOURCE_PROGRAM && program->type == XX_ELF_PROGRAM_GNU_PROPERTY &&
            (table->type != XX_ELF_PROGRAM_GNU_PROPERTY || i >= index)) continue;
        if (elf_notes_contains(program->offset, program->file_size, table)) return 1;
    }
    if (cursor->source == XX_ELF_NOTE_SOURCE_SECTION) {
        for (i = 0U; i < index; ++i) {
            const xx_elf_section_header *section = &elf->section_headers[i];
            if (elf_notes_stop(pd)) return -1;
            if (++cursor->work > XX_ELF_NOTE_RECORD_LIMIT) { elf_notes_error(pd, XXFC_ERR_OUT_OF_BOUNDS, "ELF note alias traversal limit exceeded"); return -1; }
            if (section->type == XX_ELF_SECTION_NOTE && elf_notes_contains(section->offset, section->size, table)) return 1;
        }
    }
    return 0;
}

xx_elf_note_options xx_elf_note_options_default(void)
{
    xx_elf_note_options result;
    result.source = XX_ELF_NOTE_SOURCE_AUTO;
    result.table_index = XX_ELF_NOTE_ALL_TABLES;
    result.alignment = 0U;
    return result;
}

/** Walk bounded headers and notes until one current record is ready. */
static bool elf_notes_cursor_advance(xx_elf_note_cursor *cursor, xx_pd_struct *pd)
{
    cursor->present = false;
    if (!cursor->valid) return false;
    while (!elf_notes_stop(pd)) {
        if (cursor->active_table && cursor->next_offset < cursor->table.size) {
            if (++cursor->work > XX_ELF_NOTE_RECORD_LIMIT) {
                elf_notes_error(pd, XXFC_ERR_OUT_OF_BOUNDS, "ELF note traversal limit exceeded");
                break;
            }
            if (!elf_notes_parse(cursor->elf, cursor->source, cursor->table_index, &cursor->table, cursor->next_offset,
                                 cursor->note_index++, &cursor->current, &cursor->next_offset, pd)) break;
            cursor->present = true;
            return true;
        }
        cursor->active_table = false;
        if (cursor->next_table >= cursor->table_count) {
            if (cursor->auto_all && cursor->source == XX_ELF_NOTE_SOURCE_PROGRAM) {
                cursor->source = XX_ELF_NOTE_SOURCE_SECTION;
                cursor->next_table = 0U;
                cursor->table_count = cursor->elf->section_header_count;
                continue;
            }
            return false;
        }
        {
            int kind;
            uint64_t index = cursor->next_table++;
            if (cursor->options.table_index != XX_ELF_NOTE_ALL_TABLES) cursor->next_table = cursor->table_count;
            if (++cursor->work > XX_ELF_NOTE_RECORD_LIMIT) {
                elf_notes_error(pd, XXFC_ERR_OUT_OF_BOUNDS, "ELF note traversal limit exceeded");
                break;
            }
            kind = elf_notes_get_table(cursor->elf, cursor->source, index, cursor->options.alignment, &cursor->table, pd);
            if (kind < 0) break;
            if (!kind) continue;
            if (cursor->auto_program_type && cursor->table.type != cursor->auto_program_type) continue;
            if (cursor->auto_all) {
                int alias = elf_notes_alias(cursor, index, &cursor->table, pd);
                if (alias < 0) break;
                if (alias) continue;
            }
            cursor->table_index = index;
            cursor->next_offset = cursor->note_index = 0U;
            cursor->active_table = true;
        }
    }
    cursor->valid = false;
    return false;
}

xx_elf_note_cursor *xx_elf_note_cursor_create(const xx_elf *elf, const xx_elf_note_options *options, xx_pd_struct *pd)
{
    xx_elf_note_cursor *cursor;
    xx_elf_note_options chosen = options ? *options : xx_elf_note_options_default();
    uint64_t i, count, work = 0U;
    uint32_t auto_program_type = 0U;
    bool auto_all = chosen.source == XX_ELF_NOTE_SOURCE_AUTO && chosen.table_index == XX_ELF_NOTE_ALL_TABLES;
    xx_elf_note_source source = chosen.source;
    if (!elf_notes_ready(elf, pd)) return NULL;
    if (chosen.source < XX_ELF_NOTE_SOURCE_AUTO || chosen.source > XX_ELF_NOTE_SOURCE_SECTION ||
        (chosen.alignment && chosen.alignment != 4U && chosen.alignment != 8U)) {
        elf_notes_error(pd, XXFC_ERR_INVALID_ARG, "Invalid ELF note cursor options");
        return NULL;
    }
    if (elf->program_header_count > XX_ELF_NOTE_RECORD_LIMIT || elf->section_header_count > XX_ELF_NOTE_RECORD_LIMIT) {
        elf_notes_error(pd, XXFC_ERR_OUT_OF_BOUNDS, "ELF note header count exceeds limit");
        return NULL;
    }
    if (auto_all) {
        if ((elf->program_header_count && !elf->program_headers) || (elf->section_header_count && !elf->section_headers)) {
            elf_notes_error(pd, XXFC_ERR_INVALID_ARG, "ELF note headers are not parsed"); return NULL;
        }
        source = XX_ELF_NOTE_SOURCE_PROGRAM;
    } else if (source == XX_ELF_NOTE_SOURCE_AUTO) {
        source = XX_ELF_NOTE_SOURCE_SECTION;
        for (i = 0U; i < elf->program_header_count; ++i) {
            ++work;
            if (elf_notes_stop(pd)) return NULL;
            if (!elf->program_headers) {
                elf_notes_error(pd, XXFC_ERR_INVALID_ARG, "ELF program headers are not parsed");
                return NULL;
            }
            if (elf->program_headers[i].type == XX_ELF_PROGRAM_NOTE) {
                source = XX_ELF_NOTE_SOURCE_PROGRAM;
                auto_program_type = XX_ELF_PROGRAM_NOTE;
                break;
            }
            if (elf->program_headers[i].type == XX_ELF_PROGRAM_GNU_PROPERTY) {
                source = XX_ELF_NOTE_SOURCE_PROGRAM;
                auto_program_type = XX_ELF_PROGRAM_GNU_PROPERTY;
            }
        }
    }
    count = source == XX_ELF_NOTE_SOURCE_PROGRAM ? elf->program_header_count : elf->section_header_count;
    if (chosen.table_index != XX_ELF_NOTE_ALL_TABLES && chosen.table_index >= count) {
        elf_notes_error(pd, XXFC_ERR_OUT_OF_BOUNDS, "ELF note table index outside headers");
        return NULL;
    }
    cursor = (xx_elf_note_cursor *)xx_mem_calloc(1U, sizeof(*cursor));
    if (!cursor) {
        elf_notes_error(pd, XXFC_ERR_OUT_OF_MEMORY, "Cannot allocate ELF note cursor");
        return NULL;
    }
    cursor->elf = elf;
    cursor->options = chosen;
    cursor->source = source;
    cursor->auto_program_type = auto_program_type;
    cursor->auto_all = auto_all;
    cursor->table_count = count;
    cursor->next_table = chosen.table_index == XX_ELF_NOTE_ALL_TABLES ? 0U : chosen.table_index;
    cursor->work = work;
    cursor->valid = true;
    elf_notes_cursor_advance(cursor, pd);
    if (!cursor->valid) {
        xx_mem_free(cursor);
        return NULL;
    }
    return cursor;
}

const xx_elf_note *xx_elf_note_cursor_current(const xx_elf_note_cursor *cursor) { return cursor && cursor->present ? &cursor->current : NULL; }
bool xx_elf_note_cursor_move_next(xx_elf_note_cursor *cursor, xx_pd_struct *pd) { return cursor && elf_notes_cursor_advance(cursor, pd); }
bool xx_elf_note_cursor_valid(const xx_elf_note_cursor *cursor) { return cursor && cursor->valid; }
void xx_elf_note_cursor_free(xx_elf_note_cursor *cursor) { xx_mem_free(cursor); }

uint64_t xx_elf_note_count(const xx_elf *elf, const xx_elf_note_options *options, xx_pd_struct *pd)
{
    xx_elf_note_cursor *cursor = xx_elf_note_cursor_create(elf, options, pd);
    uint64_t count = 0U;
    if (!cursor) return 0U;
    while (xx_elf_note_cursor_current(cursor)) {
        ++count;
        if (!xx_elf_note_cursor_move_next(cursor, pd)) break;
    }
    if (!cursor->valid) count = 0U;
    xx_elf_note_cursor_free(cursor);
    return count;
}

/** Find one note ordinal or header position within a selected table. */
static bool elf_notes_find(const xx_elf *elf, xx_elf_note_source source, uint64_t table_index, uint64_t wanted, bool by_offset,
                           xx_elf_note *result, xx_pd_struct *pd)
{
    xx_elf_note_options options = xx_elf_note_options_default();
    xx_elf_note_cursor *cursor;
    bool found = false;
    if (!result || table_index == XX_ELF_NOTE_ALL_TABLES)
        return elf_notes_error(pd, XXFC_ERR_INVALID_ARG, "ELF note lookup requires one table and output");
    options.source = source;
    options.table_index = table_index;
    cursor = xx_elf_note_cursor_create(elf, &options, pd);
    if (!cursor) return false;
    while (cursor->present) {
        uint64_t actual = by_offset ? cursor->current.offset : cursor->current.index;
        if (actual == wanted) {
            *result = cursor->current;
            found = true;
            break;
        }
        if (actual > wanted || !xx_elf_note_cursor_move_next(cursor, pd)) break;
    }
    xx_elf_note_cursor_free(cursor);
    return found;
}

bool xx_elf_note_at(const xx_elf *elf, xx_elf_note_source source, uint64_t table_index, uint64_t index, xx_elf_note *result, xx_pd_struct *pd)
{ return elf_notes_find(elf, source, table_index, index, false, result, pd); }
bool xx_elf_note_from_offset(const xx_elf *elf, xx_elf_note_source source, uint64_t table_index, uint64_t offset, xx_elf_note *result, xx_pd_struct *pd)
{
    elf_notes_table table;
    uint64_t next, relative;
    if (!result || (source != XX_ELF_NOTE_SOURCE_PROGRAM && source != XX_ELF_NOTE_SOURCE_SECTION))
        return elf_notes_error(pd, XXFC_ERR_INVALID_ARG, "Direct ELF note lookup requires an explicit table source");
    if (!elf_notes_ready(elf, pd) || elf_notes_get_table(elf, source, table_index, 0U, &table, pd) != 1) return false;
    if (offset < table.start || (relative = offset - table.start) >= table.size || (relative & (table.alignment - 1U)))
        return elf_notes_error(pd, XXFC_ERR_OUT_OF_BOUNDS, "ELF note header offset outside aligned table");
    return elf_notes_parse(elf, source, table_index, &table, relative, UINT64_MAX, result, &next, pd);
}

bool xx_elf_note_read_descriptor(const xx_elf *elf, const xx_elf_note *note, uint64_t relative, void *output, size_t size, xx_pd_struct *pd)
{
    if (!elf_notes_validate(elf, note, pd)) return false;
    if (relative > note->descriptor_size || size > (uint64_t)note->descriptor_size - relative ||
        note->descriptor_offset > UINT64_MAX - relative)
        return elf_notes_error(pd, XXFC_ERR_OUT_OF_BOUNDS, "ELF note descriptor read outside range");
    return elf_notes_read(elf, note->descriptor_offset + relative, output, size, pd);
}

/** Match the complete owner and type before typed descriptor access. */
static bool elf_notes_owner(const xx_elf *elf, const xx_elf_note *note, const char *owner, uint32_t type, xx_pd_struct *pd)
{
    uint8_t bytes[16];
    size_t size = xx_rt_strlen(owner) + 1U;
    if (!elf_notes_validate(elf, note, pd) || note->type != type || note->name_size != size || size > sizeof(bytes)) return false;
    return elf_notes_range(elf, note->descriptor_offset, note->descriptor_size, pd) &&
           elf_notes_read(elf, note->name_offset, bytes, size, pd) && !xx_rt_memcmp(bytes, owner, size);
}

bool xx_elf_note_decode_gnu_abi(const xx_elf *elf, const xx_elf_note *note, xx_elf_note_gnu_abi *result, xx_pd_struct *pd)
{
    uint8_t bytes[16];
    if (!result || !elf_notes_owner(elf, note, "GNU", XX_ELF_NOTE_GNU_ABI_TAG, pd) || note->descriptor_size != sizeof(bytes) ||
        !xx_elf_note_read_descriptor(elf, note, 0U, bytes, sizeof(bytes), pd)) return false;
    result->os = (uint32_t)elf_notes_word(elf, bytes, 4U);
    result->major = (uint32_t)elf_notes_word(elf, bytes + 4, 4U);
    result->minor = (uint32_t)elf_notes_word(elf, bytes + 8, 4U);
    result->subminor = (uint32_t)elf_notes_word(elf, bytes + 12, 4U);
    return true;
}

bool xx_elf_note_decode_gnu_build_id(const xx_elf *elf, const xx_elf_note *note, xx_elf_note_blob *result, xx_pd_struct *pd)
{
    if (!result || !elf_notes_owner(elf, note, "GNU", XX_ELF_NOTE_GNU_BUILD_ID, pd) || !note->descriptor_size) return false;
    result->offset = note->descriptor_offset;
    result->size = note->descriptor_size;
    return true;
}

/** Scan each string once, with a shared byte budget for NT_FILE pathnames. */
static bool elf_notes_string(const xx_elf *elf, uint64_t start, uint64_t end, char *preview, size_t capacity,
                             uint64_t *length, uint64_t *budget, xx_pd_struct *pd)
{
    uint8_t bytes[256];
    uint64_t at = start;
    if (!capacity || start > end) return elf_notes_error(pd, XXFC_ERR_INVALID_ARG, "Invalid ELF note string range");
    preview[0] = 0;
    while (at < end) {
        size_t count = end - at < sizeof(bytes) ? (size_t)(end - at) : sizeof(bytes);
        size_t i;
        if (!*budget) return elf_notes_error(pd, XXFC_ERR_OUT_OF_BOUNDS, "ELF note string traversal limit exceeded");
        if (count > *budget) count = (size_t)*budget;
        if (!elf_notes_read(elf, at, bytes, count, pd)) return false;
        for (i = 0U; i < count; ++i) {
            uint64_t relative = at - start + i;
            --*budget;
            if (!bytes[i]) {
                *length = relative;
                preview[relative < capacity ? (size_t)relative : capacity - 1U] = 0;
                return true;
            }
            if (relative < capacity - 1U) preview[(size_t)relative] = (char)bytes[i];
        }
        at += count;
    }
    preview[capacity - 1U] = 0;
    return elf_notes_error(pd, XXFC_ERR_OUT_OF_BOUNDS, "Unterminated ELF note string");
}

bool xx_elf_note_decode_gnu_gold(const xx_elf *elf, const xx_elf_note *note, xx_elf_note_string *result, xx_pd_struct *pd)
{
    uint64_t budget = XX_ELF_NOTE_RECORD_LIMIT;
    if (!result || !elf_notes_owner(elf, note, "GNU", XX_ELF_NOTE_GNU_GOLD_VERSION, pd)) return false;
    xx_mem_zero(result, sizeof(*result));
    result->offset = note->descriptor_offset;
    if (!elf_notes_string(elf, note->descriptor_offset, note->descriptor_offset + note->descriptor_size,
                          result->text, sizeof(result->text), &result->size, &budget, pd)) return false;
    result->truncated = result->size >= sizeof(result->text);
    return true;
}

struct xx_elf_note_property_cursor {
    const xx_elf *elf;
    uint64_t base, size, next, count;
    uint32_t alignment;
    xx_elf_note_property current;
    bool present, valid;
};

/** Name known GNU properties while preserving unknown numeric types. */
static const char *elf_notes_property_name(uint16_t machine, uint32_t type)
{
    if (type == 1U) return "GNU_PROPERTY_STACK_SIZE";
    if (type == 2U) return "GNU_PROPERTY_NO_COPY_ON_PROTECTED";
    if (machine == 183U && type == UINT32_C(0xc0000000)) return "GNU_PROPERTY_AARCH64_FEATURE_1_AND";
    if (machine == 3U || machine == 62U) {
        if (type == UINT32_C(0xc0000002)) return "GNU_PROPERTY_X86_FEATURE_1_AND";
        if (type == UINT32_C(0xc0008002)) return "GNU_PROPERTY_X86_ISA_1_NEEDED";
        if (type == UINT32_C(0xc0010002)) return "GNU_PROPERTY_X86_ISA_1_USED";
    }
    return "Unknown";
}

bool xx_elf_note_property_cursor_move_next(xx_elf_note_property_cursor *cursor, xx_pd_struct *pd)
{
    uint8_t bytes[8];
    uint64_t data, end;
    xx_elf_note_property *item;
    if (!cursor || !cursor->valid) return false;
    cursor->present = false;
    if (elf_notes_stop(pd)) goto failed;
    if (cursor->next == cursor->size) return false;
    if (cursor->count >= XX_ELF_NOTE_RECORD_LIMIT || cursor->next > cursor->size || cursor->size - cursor->next < 8U) goto malformed;
    item = &cursor->current;
    xx_mem_zero(item, sizeof(*item));
    item->index = cursor->count++;
    item->offset = cursor->base + cursor->next;
    if (!elf_notes_read(cursor->elf, item->offset, bytes, sizeof(bytes), pd)) goto failed;
    item->type = (uint32_t)elf_notes_word(cursor->elf, bytes, 4U);
    item->data_size = (uint32_t)elf_notes_word(cursor->elf, bytes + 4, 4U);
    item->name = elf_notes_property_name(cursor->elf->machine, item->type);
    data = cursor->next + 8U;
    if (item->data_size > cursor->size - data || !elf_notes_round(data + item->data_size, cursor->alignment, cursor->size, &end)) goto malformed;
    item->data_offset = cursor->base + data;
    if (item->data_size == 4U || item->data_size == 8U) {
        if (!elf_notes_read(cursor->elf, item->data_offset, bytes, item->data_size, pd)) goto failed;
        item->value = elf_notes_word(cursor->elf, bytes, item->data_size);
        item->has_value = true;
    }
    cursor->next = end;
    cursor->present = true;
    return true;
malformed:
    elf_notes_error(pd, XXFC_ERR_OUT_OF_BOUNDS, "Malformed ELF GNU property entry");
failed:
    cursor->valid = false;
    return false;
}

xx_elf_note_property_cursor *xx_elf_note_property_cursor_create(const xx_elf *elf, const xx_elf_note *note, xx_pd_struct *pd)
{
    xx_elf_note_property_cursor *cursor;
    if (!elf_notes_owner(elf, note, "GNU", XX_ELF_NOTE_GNU_PROPERTY, pd)) return NULL;
    cursor = (xx_elf_note_property_cursor *)xx_mem_calloc(1U, sizeof(*cursor));
    if (!cursor) { elf_notes_error(pd, XXFC_ERR_OUT_OF_MEMORY, "Cannot allocate ELF property cursor"); return NULL; }
    cursor->elf = elf;
    cursor->base = note->descriptor_offset;
    cursor->size = note->descriptor_size;
    cursor->alignment = elf->elf_class == XX_ELF_CLASS_64 ? 8U : 4U;
    cursor->valid = true;
    xx_elf_note_property_cursor_move_next(cursor, pd);
    if (!cursor->valid) { xx_mem_free(cursor); return NULL; }
    return cursor;
}
const xx_elf_note_property *xx_elf_note_property_cursor_current(const xx_elf_note_property_cursor *cursor) { return cursor && cursor->present ? &cursor->current : NULL; }
bool xx_elf_note_property_cursor_valid(const xx_elf_note_property_cursor *cursor) { return cursor && cursor->valid; }
void xx_elf_note_property_cursor_free(xx_elf_note_property_cursor *cursor) { xx_mem_free(cursor); }

/** Restrict process layouts to known Linux i386 and x86-64 ABIs. */
static bool elf_notes_linux_layout(const xx_elf *elf)
{
    return elf->type == XX_ELF_TYPE_CORE && (elf->os_abi == 0U || elf->os_abi == 3U) &&
           ((elf->machine == 3U && elf->elf_class == XX_ELF_CLASS_32) || (elf->machine == 62U && elf->elf_class == XX_ELF_CLASS_64));
}

bool xx_elf_note_decode_core_prstatus(const xx_elf *elf, const xx_elf_note *note, xx_elf_note_core_prstatus *result, xx_pd_struct *pd)
{
    uint8_t bytes[48];
    bool wide;
    uint32_t pid, registers, size;
    if (!result || !elf_notes_owner(elf, note, "CORE", XX_ELF_NOTE_CORE_PRSTATUS, pd) || !elf_notes_linux_layout(elf)) return false;
    wide = elf->elf_class == XX_ELF_CLASS_64;
    pid = wide ? 32U : 24U;
    registers = wide ? 112U : 72U;
    size = wide ? 216U : 68U;
    if (note->descriptor_size < registers + size || !xx_elf_note_read_descriptor(elf, note, 0U, bytes, pid + 16U, pd)) return false;
    xx_mem_zero(result, sizeof(*result));
    result->signal = (uint32_t)elf_notes_word(elf, bytes, 4U);
    result->current_signal = xx_data_get_u16(bytes, sizeof(bytes), 12U, elf->data_encoding == XX_ELF_DATA_MSB);
    result->pid = (uint32_t)elf_notes_word(elf, bytes + pid, 4U);
    result->ppid = (uint32_t)elf_notes_word(elf, bytes + pid + 4U, 4U);
    result->pgrp = (uint32_t)elf_notes_word(elf, bytes + pid + 8U, 4U);
    result->sid = (uint32_t)elf_notes_word(elf, bytes + pid + 12U, 4U);
    result->registers_offset = note->descriptor_offset + registers;
    result->registers_size = size;
    return true;
}

bool xx_elf_note_decode_core_prpsinfo(const xx_elf *elf, const xx_elf_note *note, xx_elf_note_core_prpsinfo *result, xx_pd_struct *pd)
{
    uint8_t bytes[136];
    bool wide;
    uint32_t pid, name;
    if (!result || !elf_notes_owner(elf, note, "CORE", XX_ELF_NOTE_CORE_PRPSINFO, pd) || !elf_notes_linux_layout(elf)) return false;
    wide = elf->elf_class == XX_ELF_CLASS_64;
    pid = wide ? 24U : 12U;
    name = pid + 16U;
    if (note->descriptor_size < name + 96U || !xx_elf_note_read_descriptor(elf, note, 0U, bytes, name + 96U, pd)) return false;
    xx_mem_zero(result, sizeof(*result));
    result->state = bytes[0]; result->state_name = (char)bytes[1]; result->zombie = bytes[2]; result->nice = (int8_t)bytes[3];
    result->flags = elf_notes_word(elf, bytes + (wide ? 8U : 4U), wide ? 8U : 4U);
    result->uid = wide ? (uint32_t)elf_notes_word(elf, bytes + 16U, 4U) : xx_data_get_u16(bytes, sizeof(bytes), 8U, elf->data_encoding == XX_ELF_DATA_MSB);
    result->gid = wide ? (uint32_t)elf_notes_word(elf, bytes + 20U, 4U) : xx_data_get_u16(bytes, sizeof(bytes), 10U, elf->data_encoding == XX_ELF_DATA_MSB);
    result->pid = (uint32_t)elf_notes_word(elf, bytes + pid, 4U);
    result->ppid = (uint32_t)elf_notes_word(elf, bytes + pid + 4U, 4U);
    result->pgrp = (uint32_t)elf_notes_word(elf, bytes + pid + 8U, 4U);
    result->sid = (uint32_t)elf_notes_word(elf, bytes + pid + 12U, 4U);
    xx_rt_memcpy(result->name, bytes + name, 16U);
    xx_rt_memcpy(result->arguments, bytes + name + 16U, 80U);
    return true;
}

struct xx_elf_note_file_cursor {
    const xx_elf *elf;
    uint64_t base, end, count, page_size, next, names, budget;
    uint32_t width;
    xx_elf_note_file_entry current;
    bool valid, present;
};

bool xx_elf_note_file_cursor_move_next(xx_elf_note_file_cursor *cursor, xx_pd_struct *pd)
{
    uint8_t bytes[24];
    xx_elf_note_file_entry *item;
    if (!cursor || !cursor->valid) return false;
    cursor->present = false;
    if (elf_notes_stop(pd)) goto failed;
    if (cursor->next >= cursor->count) return false;
    item = &cursor->current;
    xx_mem_zero(item, sizeof(*item));
    item->index = cursor->next++;
    item->offset = cursor->base + (2U + 3U * item->index) * cursor->width;
    if (!elf_notes_read(cursor->elf, item->offset, bytes, 3U * cursor->width, pd)) goto failed;
    item->start = elf_notes_word(cursor->elf, bytes, cursor->width);
    item->end = elf_notes_word(cursor->elf, bytes + cursor->width, cursor->width);
    item->file_offset_pages = elf_notes_word(cursor->elf, bytes + 2U * cursor->width, cursor->width);
    if (item->end < item->start) { elf_notes_error(pd, XXFC_ERR_OUT_OF_BOUNDS, "Reversed ELF NT_FILE mapping range"); goto failed; }
    item->file_offset_valid = item->file_offset_pages <= UINT64_MAX / cursor->page_size;
    if (item->file_offset_valid) item->file_offset = item->file_offset_pages * cursor->page_size;
    item->name_offset = cursor->names;
    if (!elf_notes_string(cursor->elf, cursor->names, cursor->end, item->name, sizeof(item->name), &item->name_size, &cursor->budget, pd)) goto failed;
    item->name_truncated = item->name_size >= sizeof(item->name);
    cursor->names += item->name_size + 1U;
    cursor->present = true;
    return true;
failed:
    cursor->valid = false;
    return false;
}

xx_elf_note_file_cursor *xx_elf_note_file_cursor_create(const xx_elf *elf, const xx_elf_note *note, xx_pd_struct *pd)
{
    xx_elf_note_file_cursor *cursor;
    uint8_t bytes[16];
    uint32_t width;
    uint64_t count, page_size, triples;
    if (!elf_notes_owner(elf, note, "CORE", XX_ELF_NOTE_CORE_FILE, pd) || elf->type != XX_ELF_TYPE_CORE) return NULL;
    width = elf->elf_class == XX_ELF_CLASS_64 ? 8U : 4U;
    if (!xx_elf_note_read_descriptor(elf, note, 0U, bytes, 2U * width, pd)) return NULL;
    count = elf_notes_word(elf, bytes, width);
    page_size = elf_notes_word(elf, bytes + width, width);
    if (!page_size || count > XX_ELF_NOTE_RECORD_LIMIT || count > (note->descriptor_size - 2U * width) / (3U * width)) {
        elf_notes_error(pd, XXFC_ERR_OUT_OF_BOUNDS, "Malformed ELF NT_FILE header"); return NULL;
    }
    triples = (2U + 3U * count) * width;
    cursor = (xx_elf_note_file_cursor *)xx_mem_calloc(1U, sizeof(*cursor));
    if (!cursor) { elf_notes_error(pd, XXFC_ERR_OUT_OF_MEMORY, "Cannot allocate ELF NT_FILE cursor"); return NULL; }
    cursor->elf = elf; cursor->base = note->descriptor_offset; cursor->end = note->descriptor_offset + note->descriptor_size;
    cursor->count = count; cursor->page_size = page_size; cursor->width = width; cursor->names = note->descriptor_offset + triples;
    cursor->budget = XX_ELF_NOTE_RECORD_LIMIT; cursor->valid = true;
    xx_elf_note_file_cursor_move_next(cursor, pd);
    if (!cursor->valid) { xx_mem_free(cursor); return NULL; }
    return cursor;
}
uint64_t xx_elf_note_file_cursor_count(const xx_elf_note_file_cursor *cursor) { return cursor ? cursor->count : 0U; }
uint64_t xx_elf_note_file_cursor_page_size(const xx_elf_note_file_cursor *cursor) { return cursor ? cursor->page_size : 0U; }
const xx_elf_note_file_entry *xx_elf_note_file_cursor_current(const xx_elf_note_file_cursor *cursor) { return cursor && cursor->present ? &cursor->current : NULL; }
bool xx_elf_note_file_cursor_valid(const xx_elf_note_file_cursor *cursor) { return cursor && cursor->valid; }
void xx_elf_note_file_cursor_free(xx_elf_note_file_cursor *cursor) { xx_mem_free(cursor); }

struct xx_elf_note_auxv_cursor {
    const xx_elf *elf;
    uint64_t base, size, next, count;
    uint32_t width;
    xx_elf_note_auxv_entry current;
    bool present, valid, saw_null;
};

bool xx_elf_note_auxv_cursor_move_next(xx_elf_note_auxv_cursor *cursor, xx_pd_struct *pd)
{
    uint8_t bytes[16];
    xx_elf_note_auxv_entry *item;
    if (!cursor || !cursor->valid) return false;
    cursor->present = false;
    if (elf_notes_stop(pd)) goto failed;
    if (cursor->saw_null) return false;
    if (cursor->count >= XX_ELF_NOTE_RECORD_LIMIT || cursor->next > cursor->size || cursor->size - cursor->next < 2U * cursor->width) {
        elf_notes_error(pd, XXFC_ERR_OUT_OF_BOUNDS, "ELF AUXV is missing AT_NULL"); goto failed;
    }
    item = &cursor->current;
    item->index = cursor->count++;
    item->offset = cursor->base + cursor->next;
    if (!elf_notes_read(cursor->elf, item->offset, bytes, 2U * cursor->width, pd)) goto failed;
    item->type = elf_notes_word(cursor->elf, bytes, cursor->width);
    item->value = elf_notes_word(cursor->elf, bytes + cursor->width, cursor->width);
    cursor->next += 2U * cursor->width;
    cursor->saw_null = item->type == 0U;
    cursor->present = true;
    return true;
failed:
    cursor->valid = false;
    return false;
}

xx_elf_note_auxv_cursor *xx_elf_note_auxv_cursor_create(const xx_elf *elf, const xx_elf_note *note, xx_pd_struct *pd)
{
    xx_elf_note_auxv_cursor *cursor;
    uint32_t width;
    if (!elf_notes_owner(elf, note, "CORE", XX_ELF_NOTE_CORE_AUXV, pd) || elf->type != XX_ELF_TYPE_CORE) return NULL;
    width = elf->elf_class == XX_ELF_CLASS_64 ? 8U : 4U;
    if (!note->descriptor_size || note->descriptor_size % (2U * width)) {
        elf_notes_error(pd, XXFC_ERR_OUT_OF_BOUNDS, "Partial ELF AUXV pair"); return NULL;
    }
    cursor = (xx_elf_note_auxv_cursor *)xx_mem_calloc(1U, sizeof(*cursor));
    if (!cursor) { elf_notes_error(pd, XXFC_ERR_OUT_OF_MEMORY, "Cannot allocate ELF AUXV cursor"); return NULL; }
    cursor->elf = elf; cursor->base = note->descriptor_offset; cursor->size = note->descriptor_size; cursor->width = width; cursor->valid = true;
    xx_elf_note_auxv_cursor_move_next(cursor, pd);
    if (!cursor->valid) { xx_mem_free(cursor); return NULL; }
    return cursor;
}
const xx_elf_note_auxv_entry *xx_elf_note_auxv_cursor_current(const xx_elf_note_auxv_cursor *cursor) { return cursor && cursor->present ? &cursor->current : NULL; }
bool xx_elf_note_auxv_cursor_valid(const xx_elf_note_auxv_cursor *cursor) { return cursor && cursor->valid; }
void xx_elf_note_auxv_cursor_free(xx_elf_note_auxv_cursor *cursor) { xx_mem_free(cursor); }
