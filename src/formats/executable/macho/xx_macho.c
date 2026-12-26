/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

#include "../../xx_archive_reader_templates.h"
#include "xxfclib/formats/executable/macho/xx_macho.h"

#include "xxfclib/data/xx_data.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/rt/xx_rt.h"

#include <limits.h>

#define XX_MACHO_HEADER32_SIZE 28U
#define XX_MACHO_HEADER64_SIZE 32U
#define XX_MACHO_LOAD_COMMAND_SIZE 8U
#define XX_MACHO_SEGMENT32_SIZE 56U
#define XX_MACHO_SEGMENT64_SIZE 72U
#define XX_MACHO_SECTION32_SIZE 68U
#define XX_MACHO_SECTION64_SIZE 80U
#define XX_MACHO_MAIN_SIZE 24U
#define XX_MACHO_MAX_COMMANDS UINT32_C(0xffff)
#define XX_MACHO_MAX_SECTIONS UINT32_C(4096)
#define XX_MACHO_PROTECTION_EXECUTE UINT32_C(4)

typedef struct xx_macho_parsed {
    uint32_t magic;
    uint32_t cpu_type;
    uint32_t cpu_subtype;
    uint32_t file_type;
    uint32_t command_count;
    uint32_t commands_size;
    uint32_t flags;
    uint32_t reserved;
    bool is_64;
    bool big_endian;
    bool has_main_entry;
    uint64_t main_entry_offset;
    uint32_t segment_count;
    uint32_t section_count;
    xx_macho_segment *segments;
    int64_t format_size;
} xx_macho_parsed;

static void xx_macho_vtable_destroy(Abstractformat *format);

static bool xx_macho_range_is_valid(int64_t available, uint64_t offset, uint64_t size)
{
    return available >= 0 && offset <= (uint64_t)available && size <= (uint64_t)available - offset;
}

static bool xx_macho_absolute_offset(int64_t base, uint64_t relative, int64_t *result)
{
    if (!result || base < 0 || relative > (uint64_t)(INT64_MAX - base)) return false;
    *result = base + (int64_t)relative;
    return true;
}

static bool xx_macho_relocate_address(uint64_t address, uint64_t preferred, uint64_t module, uint64_t *result)
{
    uint64_t relative;
    if (!result || address < preferred || module == XX_INVALID_ADDRESS) return false;
    relative = address - preferred;
    if (relative >= XX_INVALID_ADDRESS - module) return false;
    *result = module + relative;
    return *result != XX_INVALID_ADDRESS;
}

static void xx_macho_parsed_cleanup(xx_macho_parsed *parsed)
{
    if (!parsed) return;
    if (parsed->segments) xx_mem_free(parsed->segments);
    xx_mem_zero(parsed, sizeof(*parsed));
}

static bool xx_macho_decode_magic(uint32_t magic, bool *is_64, bool *big_endian)
{
    if (!is_64 || !big_endian) return false;
    switch (magic) {
        case XX_MACHO_MAGIC_32:
            *is_64 = false;
            *big_endian = false;
            return true;
        case XX_MACHO_MAGIC_64:
            *is_64 = true;
            *big_endian = false;
            return true;
        case XX_MACHO_CIGAM_32:
            *is_64 = false;
            *big_endian = true;
            return true;
        case XX_MACHO_CIGAM_64:
            *is_64 = true;
            *big_endian = true;
            return true;
        default: return false;
    }
}

static bool xx_macho_file_type_is_valid(uint32_t file_type)
{
    return file_type >= XX_MACHO_FILE_OBJECT && file_type <= XX_MACHO_FILE_GPU_DYLIB;
}

static void xx_macho_read_segment_name(xx_io_device *device, int64_t offset, char name[17])
{
    size_t index;
    for (index = 0U; index < 16U; ++index) {
        name[index] = (char)xx_io_get_u8(device, offset + (int64_t)index);
    }
    name[16] = '\0';
    for (index = 0U; index < 16U; ++index) {
        if (name[index] == '\0') break;
    }
    if (index == 16U) name[16] = '\0';
}

static bool xx_macho_parse_segment(Abstractformat *format, xx_macho_parsed *parsed, int64_t command_offset, uint32_t command_size, int64_t available, uint64_t *extent)
{
    xx_macho_segment *segment;
    uint32_t section_size;
    uint32_t segment_size;
    uint32_t declared_section_count;
    uint64_t required;
    uint64_t end;
    bool big_endian = parsed->big_endian;
    if (!parsed->segments || parsed->segment_count >= parsed->command_count) return false;
    segment = &parsed->segments[parsed->segment_count];
    xx_mem_zero(segment, sizeof(*segment));
    segment_size = parsed->is_64 ? XX_MACHO_SEGMENT64_SIZE : XX_MACHO_SEGMENT32_SIZE;
    section_size = parsed->is_64 ? XX_MACHO_SECTION64_SIZE : XX_MACHO_SECTION32_SIZE;
    if (command_size < segment_size) return false;
    xx_macho_read_segment_name(format->device, command_offset + 8, segment->name);
    if (parsed->is_64) {
        segment->virtual_address = xx_io_get_u64(format->device, command_offset + 24, big_endian);
        segment->virtual_size = xx_io_get_u64(format->device, command_offset + 32, big_endian);
        segment->file_offset = xx_io_get_u64(format->device, command_offset + 40, big_endian);
        segment->file_size = xx_io_get_u64(format->device, command_offset + 48, big_endian);
        segment->maximum_protection = xx_io_get_u32(format->device, command_offset + 56, big_endian);
        segment->initial_protection = xx_io_get_u32(format->device, command_offset + 60, big_endian);
        segment->section_count = xx_io_get_u32(format->device, command_offset + 64, big_endian);
        segment->flags = xx_io_get_u32(format->device, command_offset + 68, big_endian);
    } else {
        segment->virtual_address = xx_io_get_u32(format->device, command_offset + 24, big_endian);
        segment->virtual_size = xx_io_get_u32(format->device, command_offset + 28, big_endian);
        segment->file_offset = xx_io_get_u32(format->device, command_offset + 32, big_endian);
        segment->file_size = xx_io_get_u32(format->device, command_offset + 36, big_endian);
        segment->maximum_protection = xx_io_get_u32(format->device, command_offset + 40, big_endian);
        segment->initial_protection = xx_io_get_u32(format->device, command_offset + 44, big_endian);
        segment->section_count = xx_io_get_u32(format->device, command_offset + 48, big_endian);
        segment->flags = xx_io_get_u32(format->device, command_offset + 52, big_endian);
    }
    declared_section_count = segment->section_count;
    required = segment_size;
    if (declared_section_count > (UINT64_MAX - required) / section_size) return false;
    required += (uint64_t)declared_section_count * section_size;
    if (required > command_size || !xx_macho_range_is_valid(available, segment->file_offset, segment->file_size) || segment->virtual_size < segment->file_size ||
        segment->virtual_size > INT64_MAX || segment->file_size > INT64_MAX ||
        (segment->virtual_size > 0U && segment->virtual_address > XX_INVALID_ADDRESS - segment->virtual_size)) {
        return false;
    }
    if (declared_section_count > XX_MACHO_MAX_SECTIONS - parsed->section_count) {
        segment->section_count = 0U;
    } else {
        parsed->section_count += declared_section_count;
    }
    end = segment->file_offset + segment->file_size;
    if (end > *extent) *extent = end;
    ++parsed->segment_count;
    return true;
}

static bool xx_macho_parse(Abstractformat *format, xx_macho_parsed *parsed, xx_pd_struct *pd)
{
    int64_t total;
    int64_t available;
    int64_t base;
    uint32_t header_size;
    uint64_t commands_end_relative;
    uint64_t extent;
    uint32_t index;
    int64_t command_offset;
    if (!format || !format->device || !parsed || format->base_address < 0 || xx_pd_is_stopped(pd)) {
        return false;
    }
    xx_mem_zero(parsed, sizeof(*parsed));
    total = xx_io_total_size(format->device);
    if (total < format->base_address) return false;
    available = total - format->base_address;
    base = format->base_address;
    if (available < 4) return false;
    parsed->magic = xx_io_get_u32(format->device, base, false);
    if (!xx_macho_decode_magic(parsed->magic, &parsed->is_64, &parsed->big_endian)) {
        return false;
    }
    header_size = parsed->is_64 ? XX_MACHO_HEADER64_SIZE : XX_MACHO_HEADER32_SIZE;
    if (available < header_size) return false;
    parsed->cpu_type = xx_io_get_u32(format->device, base + 4, parsed->big_endian);
    parsed->cpu_subtype = xx_io_get_u32(format->device, base + 8, parsed->big_endian);
    parsed->file_type = xx_io_get_u32(format->device, base + 12, parsed->big_endian);
    parsed->command_count = xx_io_get_u32(format->device, base + 16, parsed->big_endian);
    parsed->commands_size = xx_io_get_u32(format->device, base + 20, parsed->big_endian);
    parsed->flags = xx_io_get_u32(format->device, base + 24, parsed->big_endian);
    if (parsed->is_64) {
        parsed->reserved = xx_io_get_u32(format->device, base + 28, parsed->big_endian);
    }
    if (!xx_macho_file_type_is_valid(parsed->file_type) || parsed->command_count > XX_MACHO_MAX_COMMANDS ||
        !xx_macho_range_is_valid(available, header_size, parsed->commands_size)) {
        return false;
    }
    if ((parsed->command_count == 0U) != (parsed->commands_size == 0U)) return false;
    commands_end_relative = (uint64_t)header_size + parsed->commands_size;
    extent = commands_end_relative;
    if (parsed->command_count != 0U) {
        parsed->segments = (xx_macho_segment *)xx_mem_alloc((size_t)parsed->command_count * sizeof(*parsed->segments));
        if (!parsed->segments) return false;
        xx_mem_zero(parsed->segments, (size_t)parsed->command_count * sizeof(*parsed->segments));
    }
    command_offset = base + (int64_t)header_size;
    for (index = 0U; index < parsed->command_count; ++index) {
        uint32_t command;
        uint32_t command_size;
        uint64_t command_relative = (uint64_t)(command_offset - base);
        if (xx_pd_is_stopped(pd) || !xx_macho_range_is_valid(available, command_relative, XX_MACHO_LOAD_COMMAND_SIZE)) {
            xx_macho_parsed_cleanup(parsed);
            return false;
        }
        command = xx_io_get_u32(format->device, command_offset, parsed->big_endian);
        command_size = xx_io_get_u32(format->device, command_offset + 4, parsed->big_endian);
        if (command_size < XX_MACHO_LOAD_COMMAND_SIZE || (command_size & (parsed->is_64 ? 7U : 3U)) != 0U ||
            !xx_macho_range_is_valid(available, command_relative, command_size) || command_relative + command_size > commands_end_relative) {
            xx_macho_parsed_cleanup(parsed);
            return false;
        }
        if ((command == XX_MACHO_LOAD_SEGMENT && parsed->is_64) || (command == XX_MACHO_LOAD_SEGMENT_64 && !parsed->is_64)) {
            xx_macho_parsed_cleanup(parsed);
            return false;
        }
        if (command == (parsed->is_64 ? XX_MACHO_LOAD_SEGMENT_64 : XX_MACHO_LOAD_SEGMENT)) {
            if (!xx_macho_parse_segment(format, parsed, command_offset, command_size, available, &extent)) {
                xx_macho_parsed_cleanup(parsed);
                return false;
            }
        } else if (command == XX_MACHO_LOAD_MAIN) {
            uint64_t entry_offset;
            if (command_size < XX_MACHO_MAIN_SIZE) {
                xx_macho_parsed_cleanup(parsed);
                return false;
            }
            entry_offset = xx_io_get_u64(format->device, command_offset + 8, parsed->big_endian);
            if (entry_offset >= (uint64_t)available) {
                xx_macho_parsed_cleanup(parsed);
                return false;
            }
            if (!parsed->has_main_entry) {
                parsed->has_main_entry = true;
                parsed->main_entry_offset = entry_offset;
            }
        }
        command_offset += (int64_t)command_size;
    }
    if ((uint64_t)(command_offset - base) != commands_end_relative || extent > (uint64_t)available || extent > INT64_MAX) {
        xx_macho_parsed_cleanup(parsed);
        return false;
    }
    parsed->format_size = (int64_t)extent;
    return true;
}

static xx_arch_t xx_macho_cpu_to_arch(uint32_t cpu_type)
{
    switch (cpu_type) {
        case UINT32_C(7): return XX_ARCH_X86;
        case UINT32_C(0x01000007): return XX_ARCH_X86_64;
        case UINT32_C(12): return XX_ARCH_ARM;
        case UINT32_C(0x0100000c):
        case UINT32_C(0x0200000c): return XX_ARCH_ARM64;
        case UINT32_C(8): return XX_ARCH_MIPS;
        case UINT32_C(18): return XX_ARCH_PPC;
        case UINT32_C(0x01000012): return XX_ARCH_PPC64;
        case UINT32_C(14): return XX_ARCH_SPARC;
        case UINT32_C(6): return XX_ARCH_M68K;
        default: return XX_ARCH_UNKNOWN;
    }
}

static xx_format_type_t xx_macho_classify(uint32_t file_type)
{
    switch (file_type) {
        case XX_MACHO_FILE_OBJECT:
        case XX_MACHO_FILE_DSYM: return XX_TYPE_OBJECT;
        case XX_MACHO_FILE_EXECUTE:
        case XX_MACHO_FILE_GPU_EXECUTE:
        case XX_MACHO_FILE_DYLINKER: return XX_TYPE_CONSOLE_APPLICATION;
        case XX_MACHO_FILE_FVMLIB:
        case XX_MACHO_FILE_DYLIB:
        case XX_MACHO_FILE_BUNDLE:
        case XX_MACHO_FILE_DYLIB_STUB:
        case XX_MACHO_FILE_GPU_DYLIB: return XX_TYPE_LIBRARY;
        case XX_MACHO_FILE_KEXT_BUNDLE: return XX_TYPE_DRIVER;
        case XX_MACHO_FILE_PRELOAD: return XX_TYPE_FIRMWARE;
        case XX_MACHO_FILE_FILESET: return XX_TYPE_PACKAGE;
        default: return XX_TYPE_UNKNOWN;
    }
}

void xx_macho_init(xx_macho *macho, xx_io_device *device, int64_t base_address)
{
    if (!macho) return;
    xx_mem_zero(macho, sizeof(*macho));
    xx_format_init(&macho->format, device, base_address);
    macho->format.os = XX_OS_MACOS;
    xx_format_set_mime_type(&macho->format, "application/x-mach-o");
    xx_format_set_extension(&macho->format, "macho");
    macho->format.check_is_valid = xx_macho_check_is_valid;
    macho->format.handle_base_info = xx_macho_handle_base_info;
    macho->format.get_format_size = xx_macho_get_format_size;
    macho->format.get_memory_map = xx_macho_get_memory_map;
    macho->format.destroy = xx_macho_vtable_destroy;
}

xx_macho *xx_macho_create(xx_io_device *device, int64_t base_address)
XX_ARCHIVE_CREATE_BODY(xx_macho, macho, xx_macho_init, device, base_address)

void xx_macho_destroy(xx_macho *macho)
{
    if (!macho) return;
    if (macho->segments) {
        xx_mem_free(macho->segments);
        macho->segments = NULL;
    }
    xx_format_cleanup_extra_parameters(&macho->format);
}

static void xx_macho_vtable_destroy(Abstractformat *format)
{
    xx_macho_destroy((xx_macho *)format);
}

void xx_macho_free(xx_macho *macho)
{
    if (!macho) return;
    xx_macho_destroy(macho);
    xx_mem_free(macho);
}

bool xx_macho_check_is_valid(Abstractformat *format, xx_pd_struct *pd)
{
    xx_macho_parsed parsed;
    bool result = xx_macho_parse(format, &parsed, pd);
    if (result) xx_macho_parsed_cleanup(&parsed);
    return result;
}

bool xx_macho_handle_base_info(Abstractformat *format, xx_pd_struct *pd)
{
    xx_macho_parsed parsed;
    xx_macho *macho;
    int64_t total;
    if (!format || !xx_macho_parse(format, &parsed, pd)) {
        if (format) {
            format->is_valid = false;
            format->base_info_handled = false;
            xx_format_invalidate_memory_map(format);
        }
        return false;
    }
    macho = (xx_macho *)format;
    xx_format_invalidate_memory_map(format);
    if (macho->segments) xx_mem_free(macho->segments);
    macho->magic = parsed.magic;
    macho->cpu_type = parsed.cpu_type;
    macho->cpu_subtype = parsed.cpu_subtype;
    macho->macho_file_type = parsed.file_type;
    macho->command_count = parsed.command_count;
    macho->commands_size = parsed.commands_size;
    macho->flags = parsed.flags;
    macho->reserved = parsed.reserved;
    macho->is_64 = parsed.is_64;
    macho->has_main_entry = parsed.has_main_entry;
    macho->main_entry_offset = parsed.main_entry_offset;
    macho->segment_count = parsed.segment_count;
    macho->segments = parsed.segments;
    parsed.segments = NULL;
    format->file_type = macho->is_64 ? XX_FILE_TYPE_MACHO64 : XX_FILE_TYPE_MACHO32;
    format->endian = parsed.big_endian ? XX_ENDIAN_BIG : XX_ENDIAN_LITTLE;
    format->os = XX_OS_MACOS;
    format->arch = xx_macho_cpu_to_arch(macho->cpu_type);
    format->format_type = xx_macho_classify(macho->macho_file_type);
    format->is_executable = macho->macho_file_type == XX_MACHO_FILE_EXECUTE || macho->macho_file_type == XX_MACHO_FILE_GPU_EXECUTE ||
                            macho->macho_file_type == XX_MACHO_FILE_DYLINKER || macho->macho_file_type == XX_MACHO_FILE_PRELOAD;
    if (macho->macho_file_type == XX_MACHO_FILE_DYLIB || macho->macho_file_type == XX_MACHO_FILE_FVMLIB || macho->macho_file_type == XX_MACHO_FILE_DYLIB_STUB)
        xx_format_set_extension(format, "dylib");
    else if (macho->macho_file_type == XX_MACHO_FILE_OBJECT) xx_format_set_extension(format, "o");
    else if (macho->macho_file_type == XX_MACHO_FILE_BUNDLE) xx_format_set_extension(format, "bundle");
    else xx_format_set_extension(format, "macho");
    format->format_size = parsed.format_size;
    total = xx_io_total_size(format->device);
    if (total < format->base_address) {
        xx_macho_parsed_cleanup(&parsed);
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
    xx_macho_parsed_cleanup(&parsed);
    return true;
}

int64_t xx_macho_get_format_size(Abstractformat *format, xx_pd_struct *pd)
{
    return format && (format->base_info_handled || xx_macho_handle_base_info(format, pd)) ? format->format_size : -1;
}

/* ---- XX_MEMORY_MAP_MODE_DATA: the data structures of the file ----------------- */

#define XX_MACHO_DATA_MAX_COMMANDS UINT32_C(65536)
#define XX_MACHO_SYMTAB_SIZE 24U
#define XX_MACHO_DYSYMTAB_SIZE 80U
#define XX_MACHO_LINKEDIT_DATA_SIZE 16U
#define XX_MACHO_DYLD_INFO_SIZE 48U
#define XX_MACHO_NLIST32_SIZE 12U
#define XX_MACHO_NLIST64_SIZE 16U

typedef struct xx_macho_data_context_s {
    const xx_macho *macho;
    xx_memory_map *output;
    uint64_t preferred;
    uint64_t module;
} xx_macho_data_context;

/* Records are ordered by file offset; equal offsets keep the order they were added in. */
static int xx_macho_compare_data_records(const void *left, const void *right, void *context)
{
    const xx_memory_record *a = (const xx_memory_record *)left;
    const xx_memory_record *b = (const xx_memory_record *)right;
    (void)context;
    if (a->offset != b->offset) return a->offset < b->offset ? -1 : 1;
    return a->index < b->index ? -1 : (a->index > b->index ? 1 : 0);
}

/* The address of a file range that lies inside the file bytes of one segment. */
static uint64_t xx_macho_data_range_address(const xx_macho_data_context *context, uint64_t relative_offset, uint64_t size)
{
    const xx_macho *macho = context->macho;
    uint32_t index;
    for (index = 0U; index < macho->segment_count; ++index) {
        const xx_macho_segment *segment = &macho->segments[index];
        uint64_t delta;
        uint64_t address;
        if (relative_offset < segment->file_offset) continue;
        delta = relative_offset - segment->file_offset;
        if (delta >= segment->file_size || size > segment->file_size - delta || delta > UINT64_MAX - segment->virtual_address) continue;
        if (xx_macho_relocate_address(segment->virtual_address + delta, context->preferred, context->module, &address)) return address;
    }
    return XX_INVALID_ADDRESS;
}

/* Add one structure given by its offset inside the binary. The range is clamped
 * to the binary; an empty range or one outside the binary is skipped, which is
 * not an error. */
static bool xx_macho_data_add(const xx_macho_data_context *context, uint64_t relative_offset, uint64_t size, xx_file_part_t file_part, int32_t file_part_number,
                              const char *name)
{
    xx_memory_map *output = context->output;
    uint64_t available = (uint64_t)output->binary_size;
    uint64_t address;
    int64_t offset;
    if (size == 0U || relative_offset >= available) return true;
    if (size > available - relative_offset) size = available - relative_offset;
    if (!xx_macho_absolute_offset(output->binary_offset, relative_offset, &offset)) return true;
    address = xx_macho_data_range_address(context, relative_offset, size);
    if (address != XX_INVALID_ADDRESS && size > XX_INVALID_ADDRESS - address) address = XX_INVALID_ADDRESS;
    return xx_memory_map_add_part(output, offset, (int64_t)size, address, (int64_t)size, file_part, file_part_number, name, false);
}

/* A file range named by a load command: a 32-bit offset (0 = absent) and a size. */
static bool xx_macho_data_add_command_range(const xx_macho_data_context *context, uint32_t file_offset, uint64_t size, xx_file_part_t file_part, uint32_t command_index,
                                            const char *name)
{
    if (file_offset == 0U) return true;
    return xx_macho_data_add(context, file_offset, size, file_part, (int32_t)command_index, name);
}

static bool xx_macho_data_finish(xx_memory_map *output)
{
    uint64_t minimum = XX_INVALID_ADDRESS;
    uint64_t maximum = 0U;
    size_t i;
    xx_sort_context(output->records, output->record_count, sizeof(*output->records), xx_macho_compare_data_records, NULL);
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

static bool xx_macho_get_data_memory_map(Abstractformat *format, xx_memory_map *output, xx_pd_struct *pd)
{
    xx_macho *macho = (xx_macho *)format;
    xx_macho_data_context context;
    xx_io_device *device = format->device;
    bool big_endian = format->endian == XX_ENDIAN_BIG;
    int64_t total;
    int64_t binary_size;
    uint64_t preferred = XX_INVALID_ADDRESS;
    uint64_t header_size = macho->is_64 ? XX_MACHO_HEADER64_SIZE : XX_MACHO_HEADER32_SIZE;
    uint64_t commands_end;
    uint64_t command_relative;
    uint32_t command_count;
    uint32_t index;
    total = xx_io_total_size(device);
    if (total < format->base_address) return false;
    binary_size = total - format->base_address;
    for (index = 0U; index < macho->segment_count; ++index) {
        const xx_macho_segment *segment = &macho->segments[index];
        if (segment->virtual_size > 0U && (preferred == XX_INVALID_ADDRESS || segment->virtual_address < preferred)) {
            preferred = segment->virtual_address;
        }
    }
    if (preferred == XX_INVALID_ADDRESS) preferred = 0U;
    context.macho = macho;
    context.output = output;
    context.preferred = preferred;
    context.module = format->module_address != XX_INVALID_ADDRESS ? format->module_address : preferred;
    output->binary_offset = format->base_address;
    output->module_address = context.module;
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

    if (!xx_macho_data_add(&context, 0U, header_size, XX_FILE_PART_HEADER, -1, "Mach header") ||
        !xx_macho_data_add(&context, header_size, macho->commands_size, XX_FILE_PART_TABLE, -1, "Load commands")) {
        return false;
    }
    commands_end = header_size + macho->commands_size;
    if (commands_end > (uint64_t)binary_size) commands_end = (uint64_t)binary_size;
    command_count = macho->command_count < XX_MACHO_DATA_MAX_COMMANDS ? macho->command_count : XX_MACHO_DATA_MAX_COMMANDS;
    command_relative = header_size;
    for (index = 0U; index < command_count; ++index) {
        uint32_t command;
        uint32_t command_size;
        int64_t offset;
        if (xx_pd_is_stopped(pd)) return false;
        /* A damaged command list ends the walk; what was found so far is kept. */
        if (command_relative > commands_end || commands_end - command_relative < XX_MACHO_LOAD_COMMAND_SIZE ||
            !xx_macho_absolute_offset(format->base_address, command_relative, &offset)) {
            break;
        }
        command = xx_io_get_u32(device, offset, big_endian);
        command_size = xx_io_get_u32(device, offset + 4, big_endian);
        if (command_size < XX_MACHO_LOAD_COMMAND_SIZE || command_size > commands_end - command_relative) break;
        switch (command) {
            case XX_MACHO_LOAD_SYMTAB:
                if (command_size < XX_MACHO_SYMTAB_SIZE) break;
                if (!xx_macho_data_add_command_range(&context, xx_io_get_u32(device, offset + 8, big_endian),
                                                     (uint64_t)xx_io_get_u32(device, offset + 12, big_endian) *
                                                         (macho->is_64 ? XX_MACHO_NLIST64_SIZE : XX_MACHO_NLIST32_SIZE),
                                                     XX_FILE_PART_TABLE, index, "Symbols") ||
                    !xx_macho_data_add_command_range(&context, xx_io_get_u32(device, offset + 16, big_endian), xx_io_get_u32(device, offset + 20, big_endian),
                                                     XX_FILE_PART_DATA, index, "Strings")) {
                    return false;
                }
                break;
            case XX_MACHO_LOAD_DYSYMTAB:
                if (command_size < XX_MACHO_DYSYMTAB_SIZE) break;
                if (!xx_macho_data_add_command_range(&context, xx_io_get_u32(device, offset + 56, big_endian),
                                                     (uint64_t)xx_io_get_u32(device, offset + 60, big_endian) * 4U, XX_FILE_PART_TABLE, index, "Indirect symbols")) {
                    return false;
                }
                break;
            case XX_MACHO_LOAD_CODE_SIGNATURE:
            case XX_MACHO_LOAD_FUNCTION_STARTS:
            case XX_MACHO_LOAD_DATA_IN_CODE:
            case XX_MACHO_LOAD_DYLD_EXPORTS_TRIE:
            case XX_MACHO_LOAD_DYLD_CHAINED_FIXUPS: {
                const char *name = "Chained fixups";
                if (command == XX_MACHO_LOAD_CODE_SIGNATURE) name = "Code signature";
                else if (command == XX_MACHO_LOAD_FUNCTION_STARTS) name = "Function starts";
                else if (command == XX_MACHO_LOAD_DATA_IN_CODE) name = "Data in code";
                else if (command == XX_MACHO_LOAD_DYLD_EXPORTS_TRIE) name = "Exports trie";
                if (command_size < XX_MACHO_LINKEDIT_DATA_SIZE) break;
                if (!xx_macho_data_add_command_range(&context, xx_io_get_u32(device, offset + 8, big_endian), xx_io_get_u32(device, offset + 12, big_endian),
                                                     command == XX_MACHO_LOAD_CODE_SIGNATURE ? XX_FILE_PART_SIGNATURE : XX_FILE_PART_TABLE, index, name)) {
                    return false;
                }
                break;
            }
            case XX_MACHO_LOAD_DYLD_INFO:
            case XX_MACHO_LOAD_DYLD_INFO_ONLY: {
                static const char *const names[5] = {"Rebase info", "Bind info", "Weak bind info", "Lazy bind info", "Export info"};
                uint32_t part;
                if (command_size < XX_MACHO_DYLD_INFO_SIZE) break;
                for (part = 0U; part < 5U; ++part) {
                    int64_t field = offset + 8 + (int64_t)part * 8;
                    if (!xx_macho_data_add_command_range(&context, xx_io_get_u32(device, field, big_endian), xx_io_get_u32(device, field + 4, big_endian),
                                                         XX_FILE_PART_TABLE, index, names[part])) {
                        return false;
                    }
                }
                break;
            }
            default: break;
        }
        command_relative += command_size;
    }
    if (!xx_macho_data_finish(output)) return false;
    if (macho->has_main_entry) output->entry_point_address = xx_macho_data_range_address(&context, macho->main_entry_offset, 1U);
    return !xx_pd_is_stopped(pd);
}

bool xx_macho_get_memory_map(Abstractformat *format, xx_memory_map_mode_t mode, xx_memory_map *output, xx_pd_struct *pd)
{
    xx_macho *macho = (xx_macho *)format;
    int64_t total;
    int64_t binary_size;
    uint64_t preferred = XX_INVALID_ADDRESS;
    uint64_t module;
    uint32_t index;
    if (!format || !output || !format->device || !format->base_info_handled || format->base_address < 0 || xx_pd_is_stopped(pd)) {
        return false;
    }
    if (mode == XX_MEMORY_MAP_MODE_DATA) return xx_macho_get_data_memory_map(format, output, pd);
    if (mode == XX_MEMORY_MAP_MODE_UNKNOWN) mode = XX_MEMORY_MAP_MODE_SEGMENTS;
    if (mode != XX_MEMORY_MAP_MODE_SEGMENTS) return false;
    total = xx_io_total_size(format->device);
    if (total < format->base_address) return false;
    binary_size = total - format->base_address;
    for (index = 0U; index < macho->segment_count; ++index) {
        const xx_macho_segment *segment = &macho->segments[index];
        if (segment->virtual_size > 0U && (preferred == XX_INVALID_ADDRESS || segment->virtual_address < preferred)) {
            preferred = segment->virtual_address;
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
    for (index = 0U; index < macho->segment_count; ++index) {
        const xx_macho_segment *segment = &macho->segments[index];
        uint64_t address;
        int64_t offset;
        char fallback[XX_MEMORY_RECORD_NAME_SIZE];
        const char *name = segment->name;
        bool invisible = segment->file_size == 0U && segment->file_offset == 0U;
        if (segment->file_size == 0U && segment->virtual_size == 0U) continue;
        if (xx_pd_is_stopped(pd) || !xx_macho_absolute_offset(format->base_address, segment->file_offset, &offset) ||
            !xx_macho_relocate_address(segment->virtual_address, preferred, module, &address)) {
            return false;
        }
        if (name[0] == '\0') {
            (void)xx_rt_snprintf(fallback, sizeof(fallback), "Segment(%u)", (unsigned)index);
            name = fallback;
        }
        if (!xx_memory_map_add_part(output, offset, (int64_t)segment->file_size, address, (int64_t)segment->virtual_size, XX_FILE_PART_SEGMENT, (int32_t)index, name,
                                    invisible)) {
            return false;
        }
        if (segment->file_size > 0U && (output->start_load_offset < 0 || offset < output->start_load_offset)) {
            output->start_load_offset = offset;
        }
        if ((segment->initial_protection & XX_MACHO_PROTECTION_EXECUTE) != 0U && output->code_base < 0 && address <= INT64_MAX) {
            output->code_base = (int64_t)address;
        }
    }
    if (format->format_size < binary_size && !xx_memory_map_add_part(output, format->base_address + format->format_size, binary_size - format->format_size,
                                                                     XX_INVALID_ADDRESS, 0, XX_FILE_PART_OVERLAY, -1, "Overlay", false)) {
        return false;
    }
    if (!xx_memory_map_finalize(output)) return false;
    if (macho->has_main_entry) {
        int64_t entry_offset;
        if (!xx_macho_absolute_offset(format->base_address, macho->main_entry_offset, &entry_offset)) {
            return false;
        }
        output->entry_point_address = xx_memory_map_offset_to_address(output, entry_offset);
    }
    return !xx_pd_is_stopped(pd);
}

bool xx_macho_is_64(const xx_macho *macho)
{
    return macho && macho->is_64;
}

uint32_t xx_macho_get_cpu_type(const xx_macho *macho)
{
    return macho ? macho->cpu_type : 0U;
}

uint32_t xx_macho_get_file_type(const xx_macho *macho)
{
    return macho ? macho->macho_file_type : 0U;
}

uint32_t xx_macho_get_number_of_segments(const xx_macho *macho)
{
    return macho ? macho->segment_count : 0U;
}

const xx_macho_segment *xx_macho_get_segment(const xx_macho *macho, uint32_t index)
{
    return macho && macho->segments && index < macho->segment_count ? &macho->segments[index] : NULL;
}

/* BEGIN MACHO CORE IMPLEMENTATION */
/* Typed, bounded public Mach-O command and section cursors. */
#define XX_MACHO_CORE_MAX_TABLE UINT32_C(67108864)
#define XX_MACHO_CORE_MAX_SECTIONS UINT32_C(65536)

typedef struct xx_macho_core_command_s {
    xx_macho_header header;
    uint64_t position;
    uint32_t next_index;
    uint8_t *bytes;
} xx_macho_core_command;

typedef struct xx_macho_core_section_s {
    xx_macho_load_command_state *commands;
    uint32_t segment_index, next_section, count;
    bool entered_segment;
} xx_macho_core_section;

static bool xx_macho_core_fail(xx_pd_struct *pd, const char *message)
{
    xx_pd_set_error(pd, XXFC_ERR_IO, message);
    return false;
}

static bool xx_macho_core_read(Abstractformat *self, uint64_t offset, void *bytes, size_t count, xx_pd_struct *pd)
{
    int64_t total;
    if (xx_pd_is_stopped(pd)) return xx_macho_core_fail(pd, "Mach-O reading cancelled");
    if (!self || !self->device || self->base_address < 0 || !bytes) return xx_macho_core_fail(pd, "Invalid Mach-O reader");
    total = xx_io_total_size(self->device);
    if (total < self->base_address || !xx_macho_range_is_valid(total - self->base_address, offset, count))
        return xx_macho_core_fail(pd, "Mach-O record outside the input");
    if (!xx_io_read_at(self->device, self->base_address + (int64_t)offset, bytes, count))
        return xx_macho_core_fail(pd, "Could not read Mach-O record");
    return true;
}

static uint32_t xx_macho_core_u32(const uint8_t *bytes, uint32_t offset, bool big)
{
    return xx_data_get_u32(bytes + offset, 4, 0, big);
}

static uint64_t xx_macho_core_u64(const uint8_t *bytes, uint32_t offset, bool big)
{
    return xx_data_get_u64(bytes + offset, 8, 0, big);
}

static void xx_macho_core_name(char destination[17], const uint8_t *source)
{
    xx_rt_memcpy(destination, source, 16);
    destination[16] = '\0';
}

bool xx_macho_get_header(Abstractformat *self, xx_macho_header *header, xx_pd_struct *pd)
{
    uint8_t bytes[32];
    xx_macho_header result;
    uint32_t raw_magic;
    if (!header || !xx_macho_core_read(self, 0, bytes, 28, pd)) return false;
    xx_mem_zero(&result, sizeof(result));
    raw_magic = xx_macho_core_u32(bytes, 0, false);
    if (!xx_macho_decode_magic(raw_magic, &result.is_64, &result.big_endian))
        return xx_macho_core_fail(pd, "Invalid Mach-O magic");
    if (result.is_64 && !xx_macho_core_read(self, 28, bytes + 28, 4, pd)) return false;
    result.magic = result.is_64 ? XX_MACHO_MAGIC_64 : XX_MACHO_MAGIC_32;
    result.cpu_type = xx_macho_core_u32(bytes, 4, result.big_endian);
    result.cpu_subtype = xx_macho_core_u32(bytes, 8, result.big_endian);
    result.file_type = xx_macho_core_u32(bytes, 12, result.big_endian);
    result.ncmds = xx_macho_core_u32(bytes, 16, result.big_endian);
    result.sizeofcmds = xx_macho_core_u32(bytes, 20, result.big_endian);
    result.flags = xx_macho_core_u32(bytes, 24, result.big_endian);
    if (result.is_64) result.reserved = xx_macho_core_u32(bytes, 28, result.big_endian);
    if (!xx_macho_file_type_is_valid(result.file_type) || result.ncmds > XX_MACHO_MAX_COMMANDS ||
        result.sizeofcmds > XX_MACHO_CORE_MAX_TABLE || (result.ncmds == 0) != (result.sizeofcmds == 0) ||
        (uint64_t)result.ncmds * 8U > result.sizeofcmds)
        return xx_macho_core_fail(pd, "Invalid Mach-O header counts");
    *header = result;
    return true;
}

/* Conservative CPU guard used only by type detection, not typed inspection. */
static bool xx_macho_core_cpu(uint32_t cpu)
{
    if ((cpu & UINT32_C(0xfc000000)) != 0) return false;
    switch (cpu & UINT32_C(0x00ffffff)) {
        case 1: case 6: case 7: case 8: case 10: case 11:
        case 12: case 13: case 14: case 15: case 16: case 18: return true;
        default: return false;
    }
}

static void xx_macho_core_command_free(void *pointer)
{
    xx_macho_core_command *internal = (xx_macho_core_command *)pointer;
    if (!internal) return;
    xx_mem_free(internal->bytes);
    xx_mem_free(internal);
}

static bool xx_macho_core_string(const uint8_t *bytes, uint32_t size, uint32_t start, uint32_t minimum, const char **value, xx_pd_struct *pd)
{
    uint32_t index, limit;
    if (start < minimum || start >= size) return xx_macho_core_fail(pd, "Invalid Mach-O command string offset");
    limit = size - start;
    if (limit > UINT32_C(65536)) limit = UINT32_C(65536);
    for (index = 0; index < limit; ++index) {
        if (bytes[start + index] == 0) {
            *value = (const char *)(bytes + start);
            return true;
        }
    }
    return xx_macho_core_fail(pd, "Unterminated Mach-O command string");
}

static bool xx_macho_core_decode(xx_macho_core_command *internal, xx_macho_load_command *record, xx_pd_struct *pd)
{
    const uint8_t *p = internal->bytes;
    bool big = internal->header.big_endian;
    uint32_t minimum = 0;
#define C32(offset) xx_macho_core_u32(p, (offset), big)
#define C64(offset) xx_macho_core_u64(p, (offset), big)
    switch (record->cmd) {
        case XX_MACHO_LOAD_SEGMENT: minimum = 56; break;
        case XX_MACHO_LOAD_SEGMENT_64: minimum = 72; break;
        case XX_MACHO_LOAD_DYLIB: case XX_MACHO_LOAD_ID_DYLIB: case XX_MACHO_LOAD_WEAK_DYLIB:
        case XX_MACHO_LOAD_REEXPORT_DYLIB: case XX_MACHO_LOAD_LAZY_DYLIB: case XX_MACHO_LOAD_UPWARD_DYLIB: minimum = 24; break;
        case XX_MACHO_LOAD_DYLINKER: case XX_MACHO_LOAD_ID_DYLINKER: case XX_MACHO_LOAD_DYLD_ENVIRONMENT:
        case XX_MACHO_LOAD_RPATH: case XX_MACHO_LOAD_SUB_FRAMEWORK: case XX_MACHO_LOAD_SUB_UMBRELLA:
        case XX_MACHO_LOAD_SUB_CLIENT: case XX_MACHO_LOAD_SUB_LIBRARY: case XX_MACHO_LOAD_TARGET_TRIPLE: minimum = 12; break;
        case XX_MACHO_LOAD_UUID: minimum = 24; break;
        case XX_MACHO_LOAD_BUILD_VERSION: minimum = 24; break;
        case XX_MACHO_LOAD_VERSION_MIN_MACOSX: case XX_MACHO_LOAD_VERSION_MIN_IPHONEOS:
        case XX_MACHO_LOAD_VERSION_MIN_TVOS: case XX_MACHO_LOAD_VERSION_MIN_WATCHOS: minimum = 16; break;
        case XX_MACHO_LOAD_MAIN: minimum = 24; break;
        case XX_MACHO_LOAD_THREAD: case XX_MACHO_LOAD_UNIXTHREAD: minimum = 16; break;
        case XX_MACHO_LOAD_SYMTAB: minimum = 24; break;
        case XX_MACHO_LOAD_DYSYMTAB: minimum = 80; break;
        case XX_MACHO_LOAD_CODE_SIGNATURE: case XX_MACHO_LOAD_SEGMENT_SPLIT_INFO: case XX_MACHO_LOAD_FUNCTION_STARTS:
        case XX_MACHO_LOAD_DATA_IN_CODE: case XX_MACHO_LOAD_DYLIB_CODE_SIGN_DRS: case XX_MACHO_LOAD_LINKER_OPTIMIZATION_HINT:
        case XX_MACHO_LOAD_DYLD_EXPORTS_TRIE: case XX_MACHO_LOAD_DYLD_CHAINED_FIXUPS: case XX_MACHO_LOAD_ATOM_INFO:
        case XX_MACHO_LOAD_FUNCTION_VARIANTS: case XX_MACHO_LOAD_FUNCTION_VARIANT_FIXUPS: minimum = 16; break;
        case XX_MACHO_LOAD_ENCRYPTION_INFO: minimum = 20; break;
        case XX_MACHO_LOAD_ENCRYPTION_INFO_64: minimum = 24; break;
        case XX_MACHO_LOAD_SOURCE_VERSION: minimum = 16; break;
        case XX_MACHO_LOAD_DYLD_INFO: case XX_MACHO_LOAD_DYLD_INFO_ONLY: minimum = 48; break;
        default: return true;
    }
    if (record->cmdsize < minimum) return xx_macho_core_fail(pd, "Short typed Mach-O load command");
    record->typed = true;
    switch (record->cmd) {
        case XX_MACHO_LOAD_SEGMENT: case XX_MACHO_LOAD_SEGMENT_64: {
            bool wide = record->cmd == XX_MACHO_LOAD_SEGMENT_64;
            xx_macho_segment *segment = &record->data.segment;
            xx_macho_core_name(segment->name, p + 8);
            segment->virtual_address = wide ? C64(24) : C32(24);
            segment->virtual_size = wide ? C64(32) : C32(28);
            segment->file_offset = wide ? C64(40) : C32(32);
            segment->file_size = wide ? C64(48) : C32(36);
            segment->maximum_protection = C32(wide ? 56U : 40U);
            segment->initial_protection = C32(wide ? 60U : 44U);
            segment->section_count = C32(wide ? 64U : 48U);
            segment->flags = C32(wide ? 68U : 52U);
            if (segment->section_count > XX_MACHO_CORE_MAX_SECTIONS ||
                (uint64_t)segment->section_count * (wide ? 80U : 68U) > record->cmdsize - minimum)
                return xx_macho_core_fail(pd, "Invalid Mach-O section table");
            break;
        }
        case XX_MACHO_LOAD_DYLIB: case XX_MACHO_LOAD_ID_DYLIB: case XX_MACHO_LOAD_WEAK_DYLIB:
        case XX_MACHO_LOAD_REEXPORT_DYLIB: case XX_MACHO_LOAD_LAZY_DYLIB: case XX_MACHO_LOAD_UPWARD_DYLIB:
            record->data.dylib.name_offset = C32(8);
            record->data.dylib.timestamp = C32(12);
            record->data.dylib.current_version = C32(16);
            record->data.dylib.compatibility_version = C32(20);
            if (!xx_macho_core_string(p, record->cmdsize, C32(8), minimum, &record->data.dylib.name, pd)) return false;
            break;
        case XX_MACHO_LOAD_DYLINKER: case XX_MACHO_LOAD_ID_DYLINKER: case XX_MACHO_LOAD_DYLD_ENVIRONMENT:
        case XX_MACHO_LOAD_RPATH: case XX_MACHO_LOAD_SUB_FRAMEWORK: case XX_MACHO_LOAD_SUB_UMBRELLA:
        case XX_MACHO_LOAD_SUB_CLIENT: case XX_MACHO_LOAD_SUB_LIBRARY: case XX_MACHO_LOAD_TARGET_TRIPLE:
            record->data.string.string_offset = C32(8);
            if (!xx_macho_core_string(p, record->cmdsize, C32(8), minimum, &record->data.string.value, pd)) return false;
            break;
        case XX_MACHO_LOAD_UUID: xx_rt_memcpy(record->data.uuid.bytes, p + 8, 16); break;
        case XX_MACHO_LOAD_BUILD_VERSION:
            record->data.build_version.platform = C32(8); record->data.build_version.minos = C32(12);
            record->data.build_version.sdk = C32(16); record->data.build_version.ntools = C32(20);
            if (record->data.build_version.ntools > UINT32_C(65536) || (uint64_t)record->data.build_version.ntools * 8U > record->cmdsize - 24U)
                return xx_macho_core_fail(pd, "Invalid Mach-O build tool count");
            break;
        case XX_MACHO_LOAD_VERSION_MIN_MACOSX: case XX_MACHO_LOAD_VERSION_MIN_IPHONEOS:
        case XX_MACHO_LOAD_VERSION_MIN_TVOS: case XX_MACHO_LOAD_VERSION_MIN_WATCHOS:
            record->data.version_min.version = C32(8); record->data.version_min.sdk = C32(12); break;
        case XX_MACHO_LOAD_MAIN: record->data.main.entryoff = C64(8); record->data.main.stacksize = C64(16); break;
        case XX_MACHO_LOAD_THREAD: case XX_MACHO_LOAD_UNIXTHREAD: {
            uint32_t position = 8, states = 0;
            while (position < record->cmdsize) {
                uint32_t flavor, count, pc_offset = 0, pc_size = 0;
                if (record->cmdsize - position < 8 || states++ >= 64U) return xx_macho_core_fail(pd, "Invalid Mach-O thread states");
                flavor = C32(position); count = C32(position + 4);
                if (count > UINT32_C(65536) || (uint64_t)count * 4U > record->cmdsize - position - 8U)
                    return xx_macho_core_fail(pd, "Invalid Mach-O thread state count");
                if (states == 1) { record->data.thread.flavor = flavor; record->data.thread.count = count; }
                if (internal->header.cpu_type == UINT32_C(0x01000007) && flavor == 4 && count >= 34) { pc_offset = 128; pc_size = 8; }
                else if (internal->header.cpu_type == 7 && flavor == 1 && count >= 16) { pc_offset = 40; pc_size = 4; }
                else if (internal->header.cpu_type == UINT32_C(0x0100000c) && flavor == 6 && count >= 68) { pc_offset = 256; pc_size = 8; }
                else if (internal->header.cpu_type == 12 && flavor == 1 && count >= 17) { pc_offset = 60; pc_size = 4; }
                else if (internal->header.cpu_type == 18 && flavor == 1 && count >= 1) pc_size = 4;
                else if (internal->header.cpu_type == UINT32_C(0x01000012) && flavor == 5 && count >= 2) pc_size = 8;
                if (pc_size && !record->data.thread.has_entry) {
                    record->data.thread.entry_address = pc_size == 8 ? C64(position + 8U + pc_offset) : C32(position + 8U + pc_offset);
                    record->data.thread.has_entry = true;
                }
                position += 8U + count * 4U;
            }
            break;
        }
        case XX_MACHO_LOAD_SYMTAB:
            record->data.symtab.symoff = C32(8); record->data.symtab.nsyms = C32(12);
            record->data.symtab.stroff = C32(16); record->data.symtab.strsize = C32(20); break;
        case XX_MACHO_LOAD_DYSYMTAB:
#define DYS(field, offset) record->data.dysymtab.field = C32(offset)
            DYS(ilocalsym,8); DYS(nlocalsym,12); DYS(iextdefsym,16); DYS(nextdefsym,20); DYS(iundefsym,24); DYS(nundefsym,28);
            DYS(tocoff,32); DYS(ntoc,36); DYS(modtaboff,40); DYS(nmodtab,44); DYS(extrefsymoff,48); DYS(nextrefsyms,52);
            DYS(indirectsymoff,56); DYS(nindirectsyms,60); DYS(extreloff,64); DYS(nextrel,68); DYS(locreloff,72); DYS(nlocrel,76);
#undef DYS
            break;
        case XX_MACHO_LOAD_CODE_SIGNATURE: case XX_MACHO_LOAD_SEGMENT_SPLIT_INFO: case XX_MACHO_LOAD_FUNCTION_STARTS:
        case XX_MACHO_LOAD_DATA_IN_CODE: case XX_MACHO_LOAD_DYLIB_CODE_SIGN_DRS: case XX_MACHO_LOAD_LINKER_OPTIMIZATION_HINT:
        case XX_MACHO_LOAD_DYLD_EXPORTS_TRIE: case XX_MACHO_LOAD_DYLD_CHAINED_FIXUPS: case XX_MACHO_LOAD_ATOM_INFO:
        case XX_MACHO_LOAD_FUNCTION_VARIANTS: case XX_MACHO_LOAD_FUNCTION_VARIANT_FIXUPS:
            record->data.linkedit.dataoff = C32(8); record->data.linkedit.datasize = C32(12); break;
        case XX_MACHO_LOAD_ENCRYPTION_INFO: case XX_MACHO_LOAD_ENCRYPTION_INFO_64:
            record->data.encryption.cryptoff = C32(8); record->data.encryption.cryptsize = C32(12);
            record->data.encryption.cryptid = C32(16); if (record->cmd == XX_MACHO_LOAD_ENCRYPTION_INFO_64) record->data.encryption.pad = C32(20); break;
        case XX_MACHO_LOAD_SOURCE_VERSION: record->data.source_version.version = C64(8); break;
        case XX_MACHO_LOAD_DYLD_INFO: case XX_MACHO_LOAD_DYLD_INFO_ONLY:
#define DYLD(field, offset) record->data.dyld_info.field = C32(offset)
            DYLD(rebase_off,8); DYLD(rebase_size,12); DYLD(bind_off,16); DYLD(bind_size,20); DYLD(weak_bind_off,24);
            DYLD(weak_bind_size,28); DYLD(lazy_bind_off,32); DYLD(lazy_bind_size,36); DYLD(export_off,40); DYLD(export_size,44);
#undef DYLD
            break;
        default: break;
    }
#undef C32
#undef C64
    return true;
}

bool xx_macho_load_command_move_to_next(Abstractformat *self, xx_macho_load_command_state *state, xx_pd_struct *pd)
{
    xx_macho_core_command *internal;
    xx_macho_load_command record;
    uint8_t prefix[8];
    uint64_t end;
    if (!state || state->format != self || state->failed || !state->internal_state) return false;
    internal = (xx_macho_core_command *)state->internal_state;
    state->has_record = false;
    xx_mem_free(internal->bytes); internal->bytes = NULL;
    end = (internal->header.is_64 ? 32U : 28U) + (uint64_t)internal->header.sizeofcmds;
    if (xx_pd_is_stopped(pd)) goto failed;
    if (internal->next_index >= internal->header.ncmds) {
        if (internal->position != end) goto failed;
        state->total_records = internal->next_index;
        return false;
    }
    if (internal->position > end || end - internal->position < 8 || !xx_macho_core_read(self, internal->position, prefix, sizeof(prefix), pd)) goto failed;
    xx_mem_zero(&record, sizeof(record));
    record.index = internal->next_index;
    record.offset = (int64_t)internal->position;
    record.cmd = xx_macho_core_u32(prefix, 0, internal->header.big_endian);
    record.cmdsize = xx_macho_core_u32(prefix, 4, internal->header.big_endian);
    if (record.cmdsize < 8 || record.cmdsize > end - internal->position || (record.cmdsize & (internal->header.is_64 ? 7U : 3U))) goto failed;
    internal->bytes = (uint8_t *)xx_mem_alloc(record.cmdsize);
    if (!internal->bytes || !xx_macho_core_read(self, internal->position, internal->bytes, record.cmdsize, pd) || !xx_macho_core_decode(internal, &record, pd)) goto failed;
    internal->position += record.cmdsize;
    ++internal->next_index;
    state->current_record = record; state->current_index = record.index; state->has_record = true;
    return true;
failed:
    state->failed = true; state->total_records = internal->next_index;
    return xx_macho_core_fail(pd, "Malformed or cancelled Mach-O command stream");
}

xx_macho_load_command_state *xx_macho_create_load_commands_reading(Abstractformat *self, xx_pd_struct *pd)
{
    xx_macho_load_command_state *state = (xx_macho_load_command_state *)xx_mem_alloc(sizeof(*state));
    xx_macho_core_command *internal;
    if (!state) return NULL;
    xx_mem_zero(state, sizeof(*state)); state->format = self; state->current_index = -1; state->total_records = -1;
    internal = (xx_macho_core_command *)xx_mem_alloc(sizeof(*internal));
    if (!internal) { state->failed = true; return state; }
    xx_mem_zero(internal, sizeof(*internal)); state->internal_state = internal; state->free_internal = xx_macho_core_command_free;
    if (!xx_macho_get_header(self, &internal->header, pd)) { state->failed = true; return state; }
    internal->position = internal->header.is_64 ? 32U : 28U;
    (void)xx_macho_load_command_move_to_next(self, state, pd);
    return state;
}

const xx_macho_load_command *xx_macho_get_current_load_command(Abstractformat *self, xx_macho_load_command_state *state)
{
    return state && state->format == self && state->has_record && !state->failed ? &state->current_record : NULL;
}

void xx_macho_free_load_commands_reading(Abstractformat *self, xx_macho_load_command_state *state)
{
    (void)self;
    if (!state) return;
    if (state->free_internal) state->free_internal(state->internal_state);
    xx_mem_free(state);
}

uint64_t xx_macho_get_number_of_load_commands(Abstractformat *self, xx_pd_struct *pd)
{
    xx_macho_load_command_state *state = xx_macho_create_load_commands_reading(self, pd);
    uint64_t count = 0;
    if (state) while (xx_macho_get_current_load_command(self, state)) { ++count; if (!xx_macho_load_command_move_to_next(self, state, pd)) break; }
    xx_macho_free_load_commands_reading(self, state);
    return count;
}

bool xx_macho_load_command_get_build_tool(Abstractformat *self, const xx_macho_load_command *command, uint32_t index, xx_macho_build_tool *tool, xx_pd_struct *pd)
{
    uint8_t bytes[24];
    xx_macho_header header;
    uint64_t relative, end;
    uint32_t size, count;
    if (!command || !tool || !command->typed || command->cmd != XX_MACHO_LOAD_BUILD_VERSION || command->offset < 0 ||
        command->cmdsize < 24 || index >= command->data.build_version.ntools || (uint64_t)index * 8U + 8U > command->cmdsize - 24U ||
        !xx_macho_get_header(self, &header, pd)) return false;
    end = (header.is_64 ? 32U : 28U) + (uint64_t)header.sizeofcmds;
    relative = (uint64_t)command->offset;
    if (relative < (header.is_64 ? 32U : 28U) || relative > end || command->cmdsize > end - relative ||
        !xx_macho_core_read(self, relative, bytes, sizeof(bytes), pd) ||
        xx_macho_core_u32(bytes,0,header.big_endian) != XX_MACHO_LOAD_BUILD_VERSION) return false;
    size = xx_macho_core_u32(bytes,4,header.big_endian); count = xx_macho_core_u32(bytes,20,header.big_endian);
    if (size != command->cmdsize || count != command->data.build_version.ntools || (uint64_t)count * 8U > size - 24U) return false;
    relative += 24U + (uint64_t)index * 8U;
    if (!xx_macho_core_read(self, relative, bytes, 8, pd)) return false;
    tool->tool = xx_macho_core_u32(bytes, 0, header.big_endian); tool->version = xx_macho_core_u32(bytes, 4, header.big_endian);
    return true;
}

static void xx_macho_core_section_free(void *pointer)
{
    xx_macho_core_section *internal = (xx_macho_core_section *)pointer;
    if (!internal) return;
    xx_macho_free_load_commands_reading(internal->commands ? internal->commands->format : NULL, internal->commands);
    xx_mem_free(internal);
}

bool xx_macho_section_move_to_next(Abstractformat *self, xx_macho_section_state *state, xx_pd_struct *pd)
{
    xx_macho_core_section *internal;
    const xx_macho_load_command *command;
    if (!state || state->format != self || state->failed || !state->internal_state) return false;
    internal = (xx_macho_core_section *)state->internal_state; state->has_record = false;
    while ((command = xx_macho_get_current_load_command(self, internal->commands)) != NULL) {
        if (xx_pd_is_stopped(pd)) { state->failed = true; break; }
        if (command->cmd == XX_MACHO_LOAD_SEGMENT || command->cmd == XX_MACHO_LOAD_SEGMENT_64) {
            bool wide = command->cmd == XX_MACHO_LOAD_SEGMENT_64;
            if (!internal->entered_segment) { ++internal->segment_index; internal->next_section = 0; internal->entered_segment = true; }
            if (internal->next_section < command->data.segment.section_count) {
                xx_macho_core_command *commands = (xx_macho_core_command *)internal->commands->internal_state;
                uint32_t relative = (wide ? 72U : 56U) + internal->next_section * (wide ? 80U : 68U);
                const uint8_t *p = commands->bytes + relative;
                bool big = commands->header.big_endian;
                xx_macho_section record;
                if (internal->count >= XX_MACHO_CORE_MAX_SECTIONS) { state->failed = true; break; }
                xx_mem_zero(&record, sizeof(record));
                record.index = internal->count++; record.command_index = command->index; record.segment_index = internal->segment_index;
                record.section_index = internal->next_section++; record.header_offset = command->offset + relative; record.is_64 = wide;
                xx_macho_core_name(record.sectname, p); xx_macho_core_name(record.segname, p + 16);
                record.addr = wide ? xx_macho_core_u64(p,32,big) : xx_macho_core_u32(p,32,big);
                record.size = wide ? xx_macho_core_u64(p,40,big) : xx_macho_core_u32(p,36,big);
                record.offset = xx_macho_core_u32(p,wide ? 48U : 40U,big); record.align = xx_macho_core_u32(p,wide ? 52U : 44U,big);
                record.reloff = xx_macho_core_u32(p,wide ? 56U : 48U,big); record.nreloc = xx_macho_core_u32(p,wide ? 60U : 52U,big);
                record.flags = xx_macho_core_u32(p,wide ? 64U : 56U,big); record.reserved1 = xx_macho_core_u32(p,wide ? 68U : 60U,big);
                record.reserved2 = xx_macho_core_u32(p,wide ? 72U : 64U,big); if (wide) record.reserved3 = xx_macho_core_u32(p,76,big);
                state->current_record = record; state->current_index = record.index; state->has_record = true;
                return true;
            }
        }
        internal->entered_segment = false;
        if (!xx_macho_load_command_move_to_next(self, internal->commands, pd)) break;
    }
    if (internal->commands && internal->commands->failed) state->failed = true;
    state->total_records = internal->count;
    if (state->failed) xx_macho_core_fail(pd, "Malformed or cancelled Mach-O section stream");
    return false;
}

xx_macho_section_state *xx_macho_create_sections_reading(Abstractformat *self, xx_pd_struct *pd)
{
    xx_macho_section_state *state = (xx_macho_section_state *)xx_mem_alloc(sizeof(*state));
    xx_macho_core_section *internal;
    if (!state) return NULL;
    xx_mem_zero(state, sizeof(*state)); state->format = self; state->current_index = -1; state->total_records = -1;
    internal = (xx_macho_core_section *)xx_mem_alloc(sizeof(*internal));
    if (!internal) { state->failed = true; return state; }
    xx_mem_zero(internal, sizeof(*internal)); internal->segment_index = UINT32_MAX;
    state->internal_state = internal; state->free_internal = xx_macho_core_section_free;
    internal->commands = xx_macho_create_load_commands_reading(self, pd);
    if (!internal->commands) { state->failed = true; return state; }
    (void)xx_macho_section_move_to_next(self, state, pd);
    return state;
}

const xx_macho_section *xx_macho_get_current_section(Abstractformat *self, xx_macho_section_state *state)
{
    return state && state->format == self && state->has_record && !state->failed ? &state->current_record : NULL;
}

void xx_macho_free_sections_reading(Abstractformat *self, xx_macho_section_state *state)
{
    (void)self;
    if (!state) return;
    if (state->free_internal) state->free_internal(state->internal_state);
    xx_mem_free(state);
}

uint64_t xx_macho_get_number_of_sections(Abstractformat *self, xx_pd_struct *pd)
{
    xx_macho_section_state *state = xx_macho_create_sections_reading(self, pd);
    uint64_t count = 0;
    if (state) while (xx_macho_get_current_section(self, state)) { ++count; if (!xx_macho_section_move_to_next(self, state, pd)) break; }
    xx_macho_free_sections_reading(self, state);
    return count;
}

xx_file_type_t xx_macho_file_type(xx_io_device *device, int64_t base_address, bool is_mapped)
{
    xx_macho reader;
    xx_macho_header header;
    bool valid;
    int64_t saved;
    xx_file_type_t type = XX_FILE_TYPE_UNKNOWN;
    (void)is_mapped;
    if (!device || (saved = xx_io_tell(device)) < 0) return XX_FILE_TYPE_UNKNOWN;
    xx_macho_init(&reader, device, base_address);
    /* Preserve legacy acceptance of every fully valid CPU/header layout;
     * only the damaged-input fallback uses the conservative CPU guard. */
    if (xx_macho_handle_base_info(&reader.format, NULL)) {
        type = reader.format.file_type;
    } else {
        valid = xx_macho_get_header(&reader.format, &header, NULL) && xx_macho_core_cpu(header.cpu_type);
        if (valid) type = header.is_64 ? XX_FILE_TYPE_MACHO64 : XX_FILE_TYPE_MACHO32;
    }
    xx_macho_destroy(&reader);
    return xx_io_seek64(device, saved, SEEK_SET) == 0 ? type : XX_FILE_TYPE_UNKNOWN;
}

bool xx_macho_fast_detect(xx_io_device *device, int64_t base_address, bool is_mapped)
{
    return xx_macho_file_type(device, base_address, is_mapped) != XX_FILE_TYPE_UNKNOWN;
}

typedef struct xx_macho_core_symbol_s {
    uint64_t symbols, strings;
    uint32_t count, string_size, next_index;
    bool is_64, big_endian;
    char *name;
} xx_macho_core_symbol;

static void xx_macho_core_symbol_free(void *pointer)
{
    xx_macho_core_symbol *internal = (xx_macho_core_symbol *)pointer;
    if (!internal) return;
    xx_mem_free(internal->name);
    xx_mem_free(internal);
}

/* False only when reading or memory fails: a bad offset leaves no name. */
static bool xx_macho_core_symbol_name(Abstractformat *self, xx_macho_core_symbol *internal, xx_macho_symbol_entry *record, xx_pd_struct *pd)
{
    uint32_t used = 0, limit;
    if (record->name_offset >= internal->string_size) return true;
    limit = internal->string_size - record->name_offset;
    if (limit > UINT32_C(65536)) limit = UINT32_C(65536);
    while (used < limit) {
        char bytes[128];
        uint32_t amount = limit - used < sizeof(bytes) ? limit - used : (uint32_t)sizeof(bytes), length;
        char *grown;
        if (!xx_macho_core_read(self, internal->strings + record->name_offset + used, bytes, amount, pd)) return false;
        for (length = 0; length < amount && bytes[length]; ++length) {}
        grown = (char *)xx_mem_realloc(internal->name, (size_t)used + length + 1U);
        if (!grown) return xx_macho_core_fail(pd, "Cannot allocate Mach-O symbol name");
        internal->name = grown;
        xx_rt_memcpy(internal->name + used, bytes, length);
        used += length;
        internal->name[used] = '\0';
        if (length < amount) {
            record->name = internal->name;
            record->has_name = true;
            return true;
        }
    }
    return true; /* Unterminated. */
}

bool xx_macho_symbol_entry_move_to_next(Abstractformat *self, xx_macho_symbol_entry_state *state, xx_pd_struct *pd)
{
    xx_macho_core_symbol *internal;
    xx_macho_symbol_entry record;
    uint8_t bytes[16];
    uint32_t stride;
    if (!state || state->format != self || state->failed || !state->internal_state) return false;
    internal = (xx_macho_core_symbol *)state->internal_state;
    state->has_record = false;
    if (internal->next_index >= internal->count) {
        state->total_records = internal->next_index;
        return false;
    }
    stride = internal->is_64 ? 16U : 12U;
    xx_mem_zero(&record, sizeof(record));
    record.index = internal->next_index;
    record.file_offset = internal->symbols + (uint64_t)record.index * stride;
    record.name = "";
    if (!xx_macho_core_read(self, record.file_offset, bytes, stride, pd)) goto failed;
    record.name_offset = xx_macho_core_u32(bytes, 0, internal->big_endian);
    record.type = bytes[4];
    record.section = bytes[5];
    record.description = internal->big_endian ? (uint16_t)(bytes[6] << 8 | bytes[7]) : (uint16_t)(bytes[7] << 8 | bytes[6]);
    record.value = internal->is_64 ? xx_macho_core_u64(bytes, 8, internal->big_endian) : xx_macho_core_u32(bytes, 8, internal->big_endian);
    if (!xx_macho_core_symbol_name(self, internal, &record, pd)) goto failed;
    ++internal->next_index;
    state->current_record = record; state->current_index = record.index; state->has_record = true;
    return true;
failed:
    state->failed = true; state->total_records = internal->next_index;
    return false;
}

xx_macho_symbol_entry_state *xx_macho_create_symbol_entries_reading(Abstractformat *self, xx_pd_struct *pd)
{
    xx_macho_symbol_entry_state *state = (xx_macho_symbol_entry_state *)xx_mem_calloc(1U, sizeof(*state));
    xx_macho_core_symbol *internal;
    xx_macho_load_command_state *commands;
    const xx_macho_load_command *command;
    xx_macho_header header;
    if (!state) return NULL;
    state->format = self; state->current_index = -1; state->total_records = -1;
    internal = (xx_macho_core_symbol *)xx_mem_calloc(1U, sizeof(*internal));
    if (!internal) { state->failed = true; return state; }
    state->internal_state = internal; state->free_internal = xx_macho_core_symbol_free;
    if (!xx_macho_get_header(self, &header, pd)) { state->failed = true; return state; }
    internal->is_64 = header.is_64; internal->big_endian = header.big_endian;
    commands = xx_macho_create_load_commands_reading(self, pd);
    while ((command = xx_macho_get_current_load_command(self, commands)) != NULL) {
        if (command->cmd == XX_MACHO_LOAD_SYMTAB) {
            int64_t available = xx_io_total_size(self->device) - self->base_address;
            internal->symbols = command->data.symtab.symoff; internal->count = command->data.symtab.nsyms;
            internal->strings = command->data.symtab.stroff; internal->string_size = command->data.symtab.strsize;
            if (!xx_macho_range_is_valid(available, internal->symbols, (uint64_t)internal->count * (header.is_64 ? 16U : 12U)) ||
                !xx_macho_range_is_valid(available, internal->strings, internal->string_size)) {
                state->failed = true;
                xx_macho_core_fail(pd, "Mach-O symbol table outside the input");
            }
            break;
        }
        if (!xx_macho_load_command_move_to_next(self, commands, pd)) break;
    }
    if (!commands || commands->failed) state->failed = true;
    xx_macho_free_load_commands_reading(self, commands);
    if (!state->failed) (void)xx_macho_symbol_entry_move_to_next(self, state, pd);
    return state;
}

const xx_macho_symbol_entry *xx_macho_get_current_symbol_entry(Abstractformat *self, xx_macho_symbol_entry_state *state)
{
    return state && state->format == self && state->has_record && !state->failed ? &state->current_record : NULL;
}

void xx_macho_free_symbol_entries_reading(Abstractformat *self, xx_macho_symbol_entry_state *state)
{
    (void)self;
    if (!state) return;
    if (state->free_internal) state->free_internal(state->internal_state);
    xx_mem_free(state);
}

/* END MACHO CORE IMPLEMENTATION */


/* Bounded typed Mach-O linkedit streams. Kept in this existing translation
 * unit so all full, format-only and emulator source lists acquire the API. */
#include "xx_macho_stream_internal.h"
#include "xxfclib/formats/executable/macho/xx_macho_records.h"

#define MACHO_RECORD_LIMIT UINT32_C(262144)
#define MACHO_RECORD_COMMAND_LIMIT UINT32_C(65536)
#define MACHO_RECORD_TRIE_WORK_LIMIT UINT32_C(1048576)

typedef struct macho_record_storage {
    xx_macho_record *records;
    uint32_t count, capacity;
    char **strings;
    uint32_t string_count, string_capacity;
    uint64_t string_bytes, string_work;
    uint32_t work;
    xx_macho_chained_fixups_header header;
    bool has_header;
} macho_record_storage;

typedef struct macho_record_input {
    macho_stream_input io;
    uint32_t cpu_type;
    uint64_t offsets[20], sizes[20], counts[20];
    uint32_t symoff, nsyms, stroff, strsize;
    uint32_t segment_capacity;
    uint64_t name_work;
    uint64_t text_base;
    bool present[20];
    bool has_text_base;
} macho_record_input;

static bool macho_record_hard_error(xx_macho_record_state *state, xx_pd_struct *pd, const char *message)
{
    state->failed = true;
    xx_pd_set_error(pd, XXFC_ERR_IO, message);
    return false;
}

static bool macho_record_push(xx_macho_record_state *state, const xx_macho_record *record, xx_pd_struct *pd)
{
    macho_record_storage *storage = (macho_record_storage *)state->internal_state;
    if (storage->count >= MACHO_RECORD_LIMIT) {
        state->capped = true;
        return false;
    }
    if (storage->count == storage->capacity) {
        uint32_t capacity = storage->capacity ? storage->capacity * 2U : 64U;
        xx_macho_record *grown = (xx_macho_record *)xx_mem_realloc(storage->records, (size_t)capacity * sizeof(*grown));
        if (!grown) return macho_record_hard_error(state, pd, "Cannot allocate Mach-O records");
        storage->records = grown;
        storage->capacity = capacity;
    }
    storage->records[storage->count++] = *record;
    return true;
}

static const char *macho_record_string(xx_macho_record_state *state, const uint8_t *data, uint64_t size, uint64_t offset, uint64_t *length, xx_pd_struct *pd)
{
    macho_record_storage *storage = (macho_record_storage *)state->internal_state;
    uint64_t n = 0;
    char *result;
    if (length) *length = 0;
    if (offset >= size) {
        state->malformed = true;
        return NULL;
    }
    if (storage->string_work >= XX_MACHO_STREAM_TABLE_LIMIT) { state->capped = true; return NULL; }
    while (n < size - offset && n < XX_MACHO_STREAM_STRING_LIMIT && data[offset + n]) ++n;
    storage->string_work += n + 1U;
    if (n >= size - offset || n >= XX_MACHO_STREAM_STRING_LIMIT) {
        state->malformed = true;
        return NULL;
    }
    if (storage->string_count >= MACHO_RECORD_LIMIT || n + 1U > XX_MACHO_STREAM_TABLE_LIMIT - storage->string_bytes) {
        state->capped = true;
        return NULL;
    }
    if (storage->string_count == storage->string_capacity) {
        uint32_t capacity = storage->string_capacity ? storage->string_capacity * 2U : 32U;
        char **grown = (char **)xx_mem_realloc(storage->strings, (size_t)capacity * sizeof(*grown));
        if (!grown) {
            macho_record_hard_error(state, pd, "Cannot allocate Mach-O record strings");
            return NULL;
        }
        storage->strings = grown;
        storage->string_capacity = capacity;
    }
    result = (char *)xx_mem_alloc((size_t)n + 1U);
    if (!result) {
        macho_record_hard_error(state, pd, "Cannot allocate a Mach-O record string");
        return NULL;
    }
    if (n) xx_rt_memcpy(result, data + offset, (size_t)n);
    result[n] = 0;
    storage->strings[storage->string_count++] = result;
    storage->string_bytes += n + 1U;
    if (length) *length = n;
    return result;
}

static bool macho_record_read(macho_record_input *input, xx_macho_record_state *state, uint64_t offset, void *data, size_t size, xx_pd_struct *pd)
{
    if (xx_pd_is_stopped(pd)) return macho_record_hard_error(state, pd, "Mach-O record reading cancelled");
    if (!macho_stream_span(input->io.size, offset, size)) {
        state->truncated = true;
        return false;
    }
    if (size && !xx_io_read_at(input->io.device, input->io.base + (int64_t)offset, data, size))
        return macho_record_hard_error(state, pd, "Cannot read Mach-O records");
    return true;
}

static bool macho_record_add(uint64_t a, uint64_t b, uint64_t *out)
{
    if (b > UINT64_MAX - a) return false;
    *out = a + b;
    return true;
}

static bool macho_record_signed_add(int64_t a, int64_t b, int64_t *out)
{
    if ((b > 0 && a > INT64_MAX - b) || (b < 0 && a < INT64_MIN - b)) return false;
    *out = a + b;
    return true;
}

static bool macho_record_uleb(const uint8_t *data, uint64_t size, uint64_t *position, uint64_t *value)
{
    uint64_t result = 0;
    unsigned i;
    for (i = 0; i < 10U; ++i) {
        uint8_t b;
        if (*position >= size) return false;
        b = data[(*position)++];
        if (i == 9U && (b & 0x7eU)) return false;
        result |= (uint64_t)(b & 0x7fU) << (i * 7U);
        if (!(b & 0x80U)) {
            *value = result;
            return true;
        }
    }
    return false;
}

static bool macho_record_sleb(const uint8_t *data, uint64_t size, uint64_t *position, int64_t *value)
{
    uint64_t result = 0;
    unsigned i;
    for (i = 0; i < 10U; ++i) {
        uint8_t b;
        unsigned shift = i * 7U;
        if (*position >= size) return false;
        b = data[(*position)++];
        if (i == 9U && (b & 0x7fU) != 0 && (b & 0x7fU) != 0x7fU) return false;
        result |= (uint64_t)(b & 0x7fU) << shift;
        if (!(b & 0x80U)) {
            shift += 7U;
            if (shift < 64U && (b & 0x40U)) result |= UINT64_MAX << shift;
            *value = (int64_t)result;
            return true;
        }
    }
    return false;
}

static void macho_record_table(macho_record_input *input, unsigned kind, uint64_t offset, uint64_t size, uint64_t count)
{
    if (!input->present[kind]) {
        input->present[kind] = true;
        input->offsets[kind] = offset;
        input->sizes[kind] = size;
        input->counts[kind] = count;
    }
}

static bool macho_record_input_init(macho_record_input *input, xx_macho_record_state *state, Abstractformat *format, xx_pd_struct *pd)
{
    uint8_t h[32];
    uint8_t *commands = NULL;
    uint32_t magic, ncmds, command_bytes, header_size, i;
    uint64_t position = 0, readable;
    int64_t total;
    bool big;
    xx_mem_zero(input, sizeof(*input));
    if (!format || !format->device || format->base_address < 0)
        return macho_record_hard_error(state, pd, "Invalid Mach-O record input");
    total = xx_io_total_size(format->device);
    if (total < format->base_address) return macho_record_hard_error(state, pd, "Invalid Mach-O input size");
    input->io.device = format->device;
    input->io.base = format->base_address;
    input->io.size = total - format->base_address;
    if (!macho_record_read(input, state, 0, h, 28U, pd)) return false;
    magic = macho_stream_get_u32(h, false);
    if (magic != XX_MACHO_MAGIC_32 && magic != XX_MACHO_MAGIC_64 && magic != XX_MACHO_CIGAM_32 && magic != XX_MACHO_CIGAM_64) {
        state->malformed = true;
        return false;
    }
    input->io.is_64 = magic == XX_MACHO_MAGIC_64 || magic == XX_MACHO_CIGAM_64;
    big = magic == XX_MACHO_CIGAM_32 || magic == XX_MACHO_CIGAM_64;
    input->io.big_endian = big;
    input->cpu_type = macho_stream_get_u32(h + 4, big);
    header_size = input->io.is_64 ? 32U : 28U;
    if (!macho_stream_span(input->io.size, 0, header_size)) {
        state->truncated = true;
        return false;
    }
    ncmds = macho_stream_get_u32(h + 16, big);
    command_bytes = macho_stream_get_u32(h + 20, big);
    readable = (uint64_t)input->io.size - header_size;
    if (readable < command_bytes) state->truncated = true;
    else readable = command_bytes;
    if (readable > XX_MACHO_STREAM_TABLE_LIMIT) {
        readable = XX_MACHO_STREAM_TABLE_LIMIT;
        state->capped = true;
    }
    if (ncmds > MACHO_RECORD_COMMAND_LIMIT) {
        ncmds = MACHO_RECORD_COMMAND_LIMIT;
        state->capped = true;
    }
    if (!readable) {
        if (ncmds) state->malformed = true;
        return true;
    }
    commands = (uint8_t *)xx_mem_alloc((size_t)readable);
    if (!commands) return macho_record_hard_error(state, pd, "Cannot allocate Mach-O command snapshot");
    if (!macho_record_read(input, state, header_size, commands, (size_t)readable, pd)) goto finished;
    for (i = 0; i < ncmds; ++i) {
        const uint8_t *p;
        uint32_t cmd, size;
        if (xx_pd_is_stopped(pd)) {
            macho_record_hard_error(state, pd, "Mach-O record reading cancelled");
            break;
        }
        if (position > readable || readable - position < 8U) {
            state->malformed = true;
            break;
        }
        p = commands + position;
        cmd = macho_stream_get_u32(p, big);
        size = macho_stream_get_u32(p + 4, big);
        if (size < 8U || size > readable - position) {
            state->malformed = true;
            break;
        }
        if (cmd == XX_MACHO_LOAD_SEGMENT || cmd == XX_MACHO_LOAD_SEGMENT_64) {
            bool wide = cmd == XX_MACHO_LOAD_SEGMENT_64;
            uint32_t minimum = wide ? 72U : 56U;
            macho_stream_segment seg;
            if (size < minimum) {
                state->malformed = true;
                break;
            }
            xx_mem_zero(&seg, sizeof(seg));
            seg.virtual_address = wide ? macho_stream_get_u64(p + 24, big) : macho_stream_get_u32(p + 24, big);
            seg.virtual_size = wide ? macho_stream_get_u64(p + 32, big) : macho_stream_get_u32(p + 28, big);
            seg.file_offset = wide ? macho_stream_get_u64(p + 40, big) : macho_stream_get_u32(p + 32, big);
            seg.file_size = wide ? macho_stream_get_u64(p + 48, big) : macho_stream_get_u32(p + 36, big);
            if (input->io.segment_count == input->segment_capacity) {
                uint32_t larger = input->segment_capacity ? input->segment_capacity * 2U : 16U;
                macho_stream_segment *grown = (macho_stream_segment *)xx_mem_realloc(input->io.segments, (size_t)larger * sizeof(*grown));
                if (!grown) { macho_record_hard_error(state, pd, "Cannot allocate Mach-O segment snapshot"); break; }
                input->io.segments = grown; input->segment_capacity = larger;
            }
            input->io.segments[input->io.segment_count++] = seg;
            if (!input->io.has_image_base && !seg.file_offset && seg.file_size) {
                input->io.image_base = seg.virtual_address; input->io.has_image_base = true;
            }
            if (!input->has_text_base && !xx_rt_memcmp(p + 8, "__TEXT", 6) && !p[14]) {
                input->text_base = seg.virtual_address; input->has_text_base = true;
            }
        } else if (cmd == XX_MACHO_LOAD_SYMTAB) {
            if (size < 24U) state->malformed = true;
            else if (!input->strsize) {
                input->symoff = macho_stream_get_u32(p + 8, big);
                input->nsyms = macho_stream_get_u32(p + 12, big);
                input->stroff = macho_stream_get_u32(p + 16, big);
                input->strsize = macho_stream_get_u32(p + 20, big);
            }
        } else if (cmd == XX_MACHO_LOAD_DYLD_INFO || cmd == XX_MACHO_LOAD_DYLD_INFO_ONLY) {
            unsigned k;
            if (size < 48U) state->malformed = true;
            else for (k = 0; k < 5U; ++k)
                macho_record_table(input, k < 4U ? k : XX_MACHO_RECORD_EXPORT,
                    macho_stream_get_u32(p + 8U + k * 8U, big), macho_stream_get_u32(p + 12U + k * 8U, big), 0);
        } else if (cmd == XX_MACHO_LOAD_DYLD_EXPORTS_TRIE) {
            if (size < 16U) state->malformed = true;
            else {
                input->present[XX_MACHO_RECORD_EXPORT] = true;
                input->offsets[XX_MACHO_RECORD_EXPORT] = macho_stream_get_u32(p + 8, big);
                input->sizes[XX_MACHO_RECORD_EXPORT] = macho_stream_get_u32(p + 12, big);
            }
        } else if (cmd == XX_MACHO_LOAD_FUNCTION_STARTS || cmd == XX_MACHO_LOAD_DATA_IN_CODE || cmd == XX_MACHO_LOAD_DYLD_CHAINED_FIXUPS) {
            unsigned k = cmd == XX_MACHO_LOAD_FUNCTION_STARTS ? XX_MACHO_RECORD_FUNCTION_START :
                         cmd == XX_MACHO_LOAD_DATA_IN_CODE ? XX_MACHO_RECORD_DATA_IN_CODE : XX_MACHO_RECORD_CHAINED_IMPORT;
            if (size < 16U) state->malformed = true;
            else macho_record_table(input, k, macho_stream_get_u32(p + 8, big), macho_stream_get_u32(p + 12, big), 0);
        } else if (cmd == XX_MACHO_LOAD_DYSYMTAB) {
            unsigned k;
            if (size < 80U) state->malformed = true;
            else for (k = 0; k < 6U; ++k) {
                unsigned kind = XX_MACHO_RECORD_DYSYMTAB_TOC + k;
                uint32_t offset = macho_stream_get_u32(p + 32U + k * 8U, big);
                uint32_t count = macho_stream_get_u32(p + 36U + k * 8U, big);
                uint32_t stride = k == 1U ? (input->io.is_64 ? 56U : 52U) : (k == 2U || k == 3U ? 4U : 8U);
                macho_record_table(input, kind, offset, (uint64_t)count * stride, count);
            }
        }
        position += size;
    }
finished:
    xx_mem_free(commands);
    return !state->failed;
}

static uint8_t *macho_record_payload(macho_record_input *input, xx_macho_record_state *state, uint64_t *size, xx_pd_struct *pd)
{
    uint8_t *data;
    uint64_t available;
    *size = 0;
    if (state->payload_offset > (uint64_t)input->io.size) {
        state->truncated = state->payload_size != 0;
        return NULL;
    }
    available = (uint64_t)input->io.size - state->payload_offset;
    if (available < state->payload_size) state->truncated = true;
    else available = state->payload_size;
    if (available > XX_MACHO_STREAM_TABLE_LIMIT) {
        available = XX_MACHO_STREAM_TABLE_LIMIT;
        state->capped = true;
    }
    if (!available) return NULL;
    data = (uint8_t *)xx_mem_alloc((size_t)available);
    if (!data) {
        macho_record_hard_error(state, pd, "Cannot allocate Mach-O record payload");
        return NULL;
    }
    if (!macho_record_read(input, state, state->payload_offset, data, (size_t)available, pd)) {
        xx_mem_free(data);
        return NULL;
    }
    *size = available;
    return data;
}

static uint64_t macho_record_address(const macho_record_input *input, uint64_t offset, uint64_t size)
{
    uint32_t i;
    for (i = 0; i < input->io.segment_count; ++i) {
        const macho_stream_segment *s = &input->io.segments[i];
        uint64_t delta, result;
        if (offset < s->file_offset) continue;
        delta = offset - s->file_offset;
        if (delta <= s->file_size && size <= s->file_size - delta && delta <= s->virtual_size &&
            size <= s->virtual_size - delta && macho_record_add(s->virtual_address, delta, &result)) return result;
    }
    return UINT64_MAX;
}

static int64_t macho_record_offset(const macho_record_input *input, uint64_t address)
{
    uint32_t i;
    for (i = 0; i < input->io.segment_count; ++i) {
        const macho_stream_segment *s = &input->io.segments[i];
        uint64_t delta, result;
        if (address < s->virtual_address) continue;
        delta = address - s->virtual_address;
        if (delta < s->virtual_size && delta < s->file_size && macho_record_add(s->file_offset, delta, &result) &&
            result <= INT64_MAX && macho_stream_span(input->io.size, result, 1)) return (int64_t)result;
    }
    return -1;
}


static bool macho_record_dyld_location(macho_record_input *input, xx_macho_dyld_record *r, xx_macho_record_state *state)
{
    const macho_stream_segment *segment;
    uint64_t width = r->type == 1U ? (input->io.is_64 ? 8U : 4U) : 4U;
    r->address = UINT64_MAX;
    if (r->segment_index >= input->io.segment_count || r->type < 1U || r->type > 3U) {
        state->malformed = true;
        return false;
    }
    segment = &input->io.segments[r->segment_index];
    if (r->segment_offset > segment->virtual_size || width > segment->virtual_size - r->segment_offset ||
        !macho_record_add(segment->virtual_address, r->segment_offset, &r->address)) {
        state->malformed = true;
        return false;
    }
    return true;
}

static void macho_record_threaded(macho_record_input *input, xx_macho_record_state *state, const xx_macho_dyld_record *opcode,
                                  const xx_macho_dyld_record *targets, uint32_t target_count, xx_pd_struct *pd)
{
    uint64_t offset = opcode->segment_offset;
    uint32_t steps = 0;
    if (opcode->segment_index >= input->io.segment_count) {
        state->malformed = true;
        return;
    }
    while (steps++ < MACHO_RECORD_LIMIT) {
        const macho_stream_segment *segment = &input->io.segments[opcode->segment_index];
        uint8_t bytes[8];
        uint64_t file_offset, raw, next;
        xx_macho_record record;
        xx_macho_dyld_record *r = &record.dyld;
        if (offset > segment->file_size || 8U > segment->file_size - offset ||
            !macho_record_add(segment->file_offset, offset, &file_offset) ||
            !macho_record_read(input, state, file_offset, bytes, 8U, pd)) {
            state->malformed = true;
            return;
        }
        raw = macho_stream_get_u64(bytes, input->io.big_endian);
        xx_mem_zero(&record, sizeof(record));
        *r = *opcode;
        r->action = true;
        r->repeat_count = 1;
        r->segment_offset = offset;
        r->is_bind = (raw & (UINT64_C(1) << 62)) != 0;
        r->flags = 0; r->type = 1U;
        r->symbol = "";
        r->library_ordinal = 0;
        r->addend = 0;
        if (r->is_bind) {
            uint32_t ordinal = (uint32_t)(raw & 0xffffU);
            int64_t addend = 0;
            if (ordinal >= target_count) {
                state->malformed = true;
                return;
            }
            r->symbol = targets[ordinal].symbol;
            r->library_ordinal = targets[ordinal].library_ordinal;
            r->flags = targets[ordinal].flags;
            r->type = targets[ordinal].type;
            if (!(raw >> 63)) {
                uint64_t bits = (raw >> 32) & 0x7ffffU;
                addend = (int64_t)(bits & 0x40000U ? bits | ~UINT64_C(0x7ffff) : bits);
            }
            if (!macho_record_signed_add(targets[ordinal].addend, addend, &r->addend)) {
                state->malformed = true;
                return;
            }
        }
        if (!macho_record_dyld_location(input, r, state) || !macho_record_push(state, &record, pd)) return;
        next = (raw >> 51) & 0x7ffU;
        if (!next) return;
        if (!macho_record_add(offset, next * 8U, &offset)) {
            state->malformed = true;
            return;
        }
    }
    state->capped = true;
}

static void macho_record_decode_dyld(macho_record_input *input, xx_macho_record_state *state, const uint8_t *data, uint64_t size, xx_pd_struct *pd)
{
    bool opcodes = state->kind >= XX_MACHO_RECORD_REBASE_OPCODE && state->kind <= XX_MACHO_RECORD_LAZY_BIND_OPCODE;
    unsigned stream = opcodes ? (unsigned)state->kind - XX_MACHO_RECORD_REBASE_OPCODE : (unsigned)state->kind;
    bool bind = stream != 0U, lazy = stream == 3U;
    uint64_t position = 0, pointer = input->io.is_64 ? 8U : 4U;
    uint32_t steps = 0, target_count = 0, target_capacity = 0;
    xx_macho_dyld_record *targets = NULL;
    xx_macho_dyld_record current;
    xx_mem_zero(&current, sizeof(current));
    current.type = 1U;
    current.symbol = "";
    current.is_bind = bind;
    while (position < size && steps++ < MACHO_RECORD_TRIE_WORK_LIMIT && !state->failed && !state->capped) {
        xx_macho_record record;
        xx_macho_dyld_record *r = &record.dyld;
        uint64_t start = position, count = 0, skip = 0, advance = 0, n;
        uint8_t byte = data[position++];
        bool ok = true, done = false, collecting = false, threaded_apply = false;
        if (xx_pd_is_stopped(pd)) {
            macho_record_hard_error(state, pd, "Mach-O bytecode reading cancelled");
            break;
        }
        xx_mem_zero(&record, sizeof(record));
        *r = current;
        r->opcode = byte & 0xf0U;
        r->immediate = byte & 0x0fU;
        r->opcode_offset = start;
        r->file_offset = state->payload_offset + start;
        r->operand_a = r->operand_b = 0;
        r->signed_operand = 0;
        r->action = r->done = false;
        if (!bind) {
            switch (r->opcode) {
                case 0x00: done = true; break;
                case 0x10: r->type = r->immediate; break;
                case 0x20:
                    r->segment_index = r->immediate;
                    ok = macho_record_uleb(data, size, &position, &r->operand_a);
                    if (ok) r->segment_offset = r->operand_a;
                    break;
                case 0x30:
                    ok = macho_record_uleb(data, size, &position, &r->operand_a) &&
                         macho_record_add(r->segment_offset, r->operand_a, &r->segment_offset);
                    break;
                case 0x40:
                    ok = macho_record_add(r->segment_offset, (uint64_t)r->immediate * pointer, &r->segment_offset);
                    break;
                case 0x50: r->action = true; count = r->immediate; break;
                case 0x60:
                    r->action = true;
                    ok = macho_record_uleb(data, size, &position, &r->operand_a);
                    count = r->operand_a;
                    break;
                case 0x70:
                    r->action = true;
                    ok = macho_record_uleb(data, size, &position, &r->operand_a);
                    count = 1; skip = r->operand_a;
                    break;
                case 0x80:
                    r->action = true;
                    ok = macho_record_uleb(data, size, &position, &r->operand_a) &&
                         macho_record_uleb(data, size, &position, &r->operand_b);
                    count = r->operand_a; skip = r->operand_b;
                    break;
                default: ok = false; break;
            }
        } else {
            switch (r->opcode) {
                case 0x00: done = !lazy; break;
                case 0x10: r->library_ordinal = r->immediate; break;
                case 0x20:
                    ok = macho_record_uleb(data, size, &position, &r->operand_a) && r->operand_a <= INT64_MAX;
                    if (ok) r->library_ordinal = (int64_t)r->operand_a;
                    break;
                case 0x30: r->library_ordinal = r->immediate ? (int8_t)(0xf0U | r->immediate) : 0; break;
                case 0x40: {
                    uint64_t length = 0;
                    const char *name = macho_record_string(state, data, size, position, &length, pd);
                    r->flags = r->immediate;
                    if (name) { r->symbol = name; position += length + 1U; }
                    else { position = size; ok = false; }
                    break;
                }
                case 0x50: r->type = r->immediate; break;
                case 0x60:
                    ok = macho_record_sleb(data, size, &position, &r->signed_operand);
                    if (ok) r->addend = r->signed_operand;
                    break;
                case 0x70:
                    r->segment_index = r->immediate;
                    ok = macho_record_uleb(data, size, &position, &r->operand_a);
                    if (ok) r->segment_offset = r->operand_a;
                    break;
                case 0x80:
                    ok = macho_record_uleb(data, size, &position, &r->operand_a) &&
                         macho_record_add(r->segment_offset, r->operand_a, &r->segment_offset);
                    break;
                case 0x90: r->action = true; count = 1; break;
                case 0xa0:
                    r->action = true;
                    ok = macho_record_uleb(data, size, &position, &r->operand_a);
                    count = 1; skip = r->operand_a;
                    break;
                case 0xb0: r->action = true; count = 1; skip = (uint64_t)r->immediate * pointer; break;
                case 0xc0:
                    r->action = true;
                    ok = macho_record_uleb(data, size, &position, &r->operand_a) &&
                         macho_record_uleb(data, size, &position, &r->operand_b);
                    count = r->operand_a; skip = r->operand_b;
                    break;
                case 0xd0:
                    if (r->immediate == 0) {
                        ok = macho_record_uleb(data, size, &position, &r->operand_a);
                        if (!opcodes && ok) {
                            if (r->operand_a > MACHO_RECORD_COMMAND_LIMIT) { state->capped = true; ok = false; }
                            else {
                                xx_mem_free(targets);
                                target_capacity = (uint32_t)r->operand_a;
                                target_count = 0;
                                targets = target_capacity ? (xx_macho_dyld_record *)xx_mem_alloc((size_t)target_capacity * sizeof(*targets)) : NULL;
                                if (target_capacity && !targets) { macho_record_hard_error(state, pd, "Cannot allocate threaded bind ordinals"); ok = false; }
                            }
                        }
                    } else if (r->immediate == 1) {
                        threaded_apply = true;
                        if (!opcodes && target_count != target_capacity) ok = false;
                    } else { state->unsupported = true; ok = false; }
                    break;
                default: ok = false; break;
            }
        }
        r->repeat_count = count;
        r->skip = skip;
        r->done = done;
        r->encoded_size = position - start;
        r->address = UINT64_MAX;
        if (r->segment_index < input->io.segment_count)
            (void)macho_record_add(input->io.segments[r->segment_index].virtual_address, r->segment_offset, &r->address);
        collecting = !opcodes && bind && r->opcode == 0x90U && target_count < target_capacity;
        if (opcodes) {
            if (!macho_record_push(state, &record, pd)) break;
        } else if (ok && collecting) {
            targets[target_count++] = *r;
        } else if (ok && threaded_apply) {
            macho_record_threaded(input, state, r, targets, target_count, pd);
        } else if (ok && r->action) {
            if (!macho_record_add(pointer, skip, &advance)) ok = false;
            for (n = 0; ok && n < count; ++n) {
                xx_macho_record emitted = record;
                if (!macho_record_dyld_location(input, &emitted.dyld, state) ||
                    !macho_record_push(state, &emitted, pd)) { ok = false; break; }
                if (!macho_record_add(r->segment_offset, advance, &r->segment_offset)) ok = false;
            }
        }
        if (opcodes && r->action) {
            uint64_t stride;
            if (!macho_record_add(pointer, skip, &stride) || (count && stride > UINT64_MAX / count) ||
                !macho_record_add(r->segment_offset, count * stride, &r->segment_offset)) ok = false;
        }
        current = *r;
        if (!opcodes && lazy && r->opcode == 0) {
            xx_mem_zero(&current, sizeof(current));
            current.type = 1U; current.symbol = ""; current.is_bind = true;
        }
        if (!ok) { if (!state->failed && !state->capped) state->malformed = true; break; }
        if (done) break;
    }
    if (steps >= MACHO_RECORD_TRIE_WORK_LIMIT && position < size) state->capped = true;
    xx_mem_free(targets);
}

typedef struct macho_record_trie_work {
    uint64_t node, length;
    const char *name;
    uint32_t path;
} macho_record_trie_work;

typedef struct macho_record_trie_path {
    uint64_t node;
    uint32_t parent;
} macho_record_trie_path;

static void macho_record_decode_exports(macho_record_input *input, xx_macho_record_state *state, const uint8_t *data, uint64_t size, xx_pd_struct *pd)
{
    macho_record_trie_work *work;
    macho_record_trie_path *paths;
    uint32_t top = 1, capacity = 64, steps = 0;
    uint32_t path_count = 1, path_capacity = 64;
    work = (macho_record_trie_work *)xx_mem_alloc((size_t)capacity * sizeof(*work));
    paths = (macho_record_trie_path *)xx_mem_alloc((size_t)path_capacity * sizeof(*paths));
    if (!work || !paths) {
        xx_mem_free(work); xx_mem_free(paths);
        macho_record_hard_error(state, pd, "Cannot allocate export-trie traversal");
        return;
    }
    work[0].node = 0; work[0].length = 0; work[0].name = "";
    work[0].path = 0; paths[0].node = 0; paths[0].parent = UINT32_MAX;
    while (top && steps++ < MACHO_RECORD_TRIE_WORK_LIMIT && !state->failed && !state->capped) {
        macho_record_trie_work item = work[--top];
        uint64_t position = item.node, terminal, end;
        uint8_t children;
        unsigned c;
        if (xx_pd_is_stopped(pd)) { macho_record_hard_error(state, pd, "Export-trie reading cancelled"); break; }
        if (item.node >= size) {
            state->malformed = true; continue;
        }
        if (!macho_record_uleb(data, size, &position, &terminal) || terminal > size - position) {
            state->malformed = true; continue;
        }
        end = position + terminal;
        if (terminal) {
            xx_macho_record record;
            xx_macho_export_record *r = &record.export_record;
            uint64_t p = position;
            bool ok;
            xx_mem_zero(&record, sizeof(record));
            r->name = item.name; r->reexport_name = "";
            r->address = r->resolver_address = UINT64_MAX;
            r->node_offset = item.node;
            r->terminal_offset = state->payload_offset + position;
            r->terminal_size = terminal;
            ok = macho_record_uleb(data, end, &p, &r->flags);
            if (ok && (r->flags & 8U)) {
                ok = macho_record_uleb(data, end, &p, &r->reexport_ordinal);
                if (ok) {
                    r->reexport_name = macho_record_string(state, data, end, p, NULL, pd);
                    ok = r->reexport_name != NULL;
                }
            } else if (ok) {
                ok = macho_record_uleb(data, end, &p, &r->address_offset);
                if (r->flags & 16U) r->stub_offset = r->address_offset;
                if (ok) ok = macho_record_add((r->flags & 3U) == 2U ? 0 : input->io.image_base, r->address_offset, &r->address);
                if (ok && (r->flags & 16U))
                    ok = macho_record_uleb(data, end, &p, &r->resolver_offset) &&
                         macho_record_add(input->io.image_base, r->resolver_offset, &r->resolver_address);
            }
            if (ok) { if (!macho_record_push(state, &record, pd)) break; }
            else state->malformed = true;
        }
        position = end;
        if (position >= size) { state->malformed = true; continue; }
        children = data[position++];
        for (c = 0; c < children; ++c) {
            uint64_t start = position, length, child;
            uint32_t ancestor;
            bool cycle = false;
            char *joined;
            const char *name;
            while (position < size && data[position] && position - start < XX_MACHO_STREAM_STRING_LIMIT) ++position;
            if (position >= size || data[position]) { state->malformed = true; break; }
            length = position - start;
            ++position;
            if (!macho_record_uleb(data, size, &position, &child) || child >= size || child == 0 ||
                item.length + length >= XX_MACHO_STREAM_STRING_LIMIT) { state->malformed = true; break; }
            for (ancestor = item.path; ancestor != UINT32_MAX; ancestor = paths[ancestor].parent) {
                if (paths[ancestor].node == child) { cycle = true; break; }
                if (++steps >= MACHO_RECORD_TRIE_WORK_LIMIT) { state->capped = true; break; }
            }
            if (cycle) { state->malformed = true; continue; }
            if (state->capped) break;
            if (path_count == path_capacity) {
                uint32_t larger = path_capacity * 2U;
                macho_record_trie_path *grown;
                if (larger > MACHO_RECORD_LIMIT) { state->capped = true; break; }
                grown = (macho_record_trie_path *)xx_mem_realloc(paths, (size_t)larger * sizeof(*grown));
                if (!grown) { macho_record_hard_error(state, pd, "Cannot grow export-trie ancestry"); break; }
                paths = grown; path_capacity = larger;
            }
            if (top == capacity) {
                uint32_t larger = capacity * 2U;
                macho_record_trie_work *grown;
                if (larger > MACHO_RECORD_COMMAND_LIMIT) { state->capped = true; break; }
                grown = (macho_record_trie_work *)xx_mem_realloc(work, (size_t)larger * sizeof(*grown));
                if (!grown) { macho_record_hard_error(state, pd, "Cannot grow export-trie traversal"); break; }
                work = grown; capacity = larger;
            }
            joined = (char *)xx_mem_alloc((size_t)(item.length + length + 1U));
            if (!joined) { macho_record_hard_error(state, pd, "Cannot allocate export-trie name"); break; }
            if (item.length) xx_rt_memcpy(joined, item.name, (size_t)item.length);
            if (length) xx_rt_memcpy(joined + item.length, data + start, (size_t)length);
            joined[item.length + length] = 0;
            name = macho_record_string(state, (const uint8_t *)joined, item.length + length + 1U, 0, NULL, pd);
            xx_mem_free(joined);
            if (!name) break;
            work[top].node = child; work[top].length = item.length + length; work[top].name = name;
            paths[path_count].node = child; paths[path_count].parent = item.path;
            work[top].path = path_count++;
            ++top;
        }
    }
    if (top) state->capped = true;
    xx_mem_free(work); xx_mem_free(paths);
}

static void macho_record_decode_functions(macho_record_input *input, xx_macho_record_state *state, const uint8_t *data, uint64_t size, xx_pd_struct *pd)
{
    uint64_t position = 0, address = input->io.image_base;
    if (!input->io.has_image_base && input->has_text_base) address = input->text_base;
    while (position < size && !state->failed && !state->capped) {
        xx_macho_record record;
        uint64_t start = position, delta;
        if (!macho_record_uleb(data, size, &position, &delta) || !macho_record_add(address, delta, &address)) {
            state->malformed = true; break;
        }
        if (!delta) break;
        xx_mem_zero(&record, sizeof(record));
        record.function_start.delta = delta;
        record.function_start.address = address;
        record.function_start.encoded_offset = state->payload_offset + start;
        record.function_start.encoded_size = position - start;
        record.function_start.file_offset = macho_record_offset(input, address);
        if (!macho_record_push(state, &record, pd)) break;
        if (xx_pd_is_stopped(pd)) { macho_record_hard_error(state, pd, "Function-start reading cancelled"); break; }
    }
}

static void macho_record_decode_data(macho_record_input *input, xx_macho_record_state *state, const uint8_t *data, uint64_t size, xx_pd_struct *pd)
{
    uint64_t i, count = size / 8U;
    if (size % 8U) state->malformed = true;
    state->declared_count = state->payload_size / 8U;
    for (i = 0; i < count; ++i) {
        xx_macho_record record;
        xx_macho_data_in_code_record *r = &record.data_in_code;
        const uint8_t *p = data + i * 8U;
        xx_mem_zero(&record, sizeof(record));
        r->index = (uint32_t)i;
        r->entry_offset = state->payload_offset + i * 8U;
        r->offset = macho_stream_get_u32(p, input->io.big_endian);
        r->length = macho_stream_get_u16(p + 4, input->io.big_endian);
        r->kind = macho_stream_get_u16(p + 6, input->io.big_endian);
        r->address = macho_record_address(input, r->offset, r->length);
        if (!macho_stream_span(input->io.size, r->offset, r->length)) state->malformed = true;
        if (!macho_record_push(state, &record, pd)) break;
        if (xx_pd_is_stopped(pd)) { macho_record_hard_error(state, pd, "Data-in-code reading cancelled"); break; }
    }
}


static bool macho_record_work(xx_macho_record_state *state)
{
    macho_record_storage *storage = (macho_record_storage *)state->internal_state;
    if (storage->work++ >= MACHO_RECORD_TRIE_WORK_LIMIT) { state->capped = true; return false; }
    return true;
}

static bool macho_record_overlap(uint64_t a, uint64_t an, uint64_t b, uint64_t bn)
{
    return an && bn && a < b + bn && b < a + an;
}

static void macho_record_chained_fields(const uint8_t *data, bool big, xx_macho_chained_fixups_header *h)
{
    xx_mem_zero(h, sizeof(*h));
    h->fixups_version = macho_stream_get_u32(data, big);
    h->starts_offset = macho_stream_get_u32(data + 4, big);
    h->imports_offset = macho_stream_get_u32(data + 8, big);
    h->symbols_offset = macho_stream_get_u32(data + 12, big);
    h->imports_count = macho_stream_get_u32(data + 16, big);
    h->imports_format = macho_stream_get_u32(data + 20, big);
    h->symbols_format = macho_stream_get_u32(data + 24, big);
}

static bool macho_record_chained_layout(xx_macho_record_state *state, const xx_macho_chained_fixups_header *h)
{
    uint64_t size = h->size, bytes, starts_bytes = 4U + (uint64_t)h->segment_count * 4U;
    unsigned stride = h->imports_format == 1U ? 4U : h->imports_format == 2U ? 8U : h->imports_format == 3U ? 16U : 0U;
    if (h->fixups_version) { state->unsupported = true; return false; }
    if (h->symbols_format) state->unsupported = true;
    if (!stride && h->imports_count) { state->unsupported = true; return false; }
    bytes = (uint64_t)h->imports_count * stride;
    if (size < 28U || (h->imports_count && (h->imports_offset < 28U || h->symbols_offset < 28U)) ||
        h->imports_offset > size || h->symbols_offset > size || bytes > size - h->imports_offset) {
        state->malformed = true; return false;
    }
    if (h->imports_count && h->symbols_offset < (uint64_t)h->imports_offset + bytes) { state->malformed = true; return false; }
    if (h->starts_offset) {
        if (h->starts_offset < 28U || h->starts_offset > size || starts_bytes > size - h->starts_offset ||
            macho_record_overlap(h->starts_offset, starts_bytes, h->imports_offset, bytes) ||
            (h->symbols_offset && macho_record_overlap(h->starts_offset, starts_bytes, h->symbols_offset, size - h->symbols_offset))) {
            state->malformed = true; return false;
        }
    }
    return true;
}

static bool macho_record_chained_header(xx_macho_record_state *state, const uint8_t *data, uint64_t size,
                                       bool big, xx_macho_chained_fixups_header *h)
{
    if (size < 28U) { state->truncated = true; return false; }
    macho_record_chained_fields(data, big, h);
    h->file_offset = state->payload_offset;
    h->size = state->payload_size;
    if (h->starts_offset) {
        if (h->starts_offset < 28U) { state->malformed = true; return false; }
        if (h->starts_offset > size || 4U > size - h->starts_offset) { state->truncated = true; return false; }
        h->segment_count = macho_stream_get_u32(data + h->starts_offset, big);
        if ((uint64_t)h->segment_count > (size - h->starts_offset - 4U) / 4U) { state->truncated = true; return false; }
    }
    return macho_record_chained_layout(state, h);
}

static xx_macho_chained_import_record *macho_record_chained_imports(macho_record_input *input, xx_macho_record_state *state,
    const uint8_t *data, uint64_t size, const xx_macho_chained_fixups_header *h, uint32_t *decoded, xx_pd_struct *pd)
{
    uint32_t stride = h->imports_format == 1U ? 4U : h->imports_format == 2U ? 8U : h->imports_format == 3U ? 16U : 0U;
    uint64_t count = h->imports_count, i;
    xx_macho_chained_import_record *imports;
    *decoded = 0;
    state->declared_count = count;
    if (!stride || !count) return NULL;
    if (h->imports_offset > size) { state->truncated = true; return NULL; }
    if (count > MACHO_RECORD_LIMIT) { count = MACHO_RECORD_LIMIT; state->capped = true; }
    if (count > (size - h->imports_offset) / stride) { count = (size - h->imports_offset) / stride; state->truncated = true; }
    imports = count ? (xx_macho_chained_import_record *)xx_mem_calloc((size_t)count, sizeof(*imports)) : NULL;
    if (count && !imports) { macho_record_hard_error(state, pd, "Cannot allocate chained imports"); return NULL; }
    for (i = 0; i < count; ++i) {
        const uint8_t *p = data + h->imports_offset + i * stride;
        xx_macho_chained_import_record *r = &imports[i];
        r->index = (uint32_t)i;
        r->format = h->imports_format;
        r->encoded_size = stride;
        r->file_offset = state->payload_offset + h->imports_offset + i * stride;
        r->raw = stride == 16U ? macho_stream_get_u64(p, input->io.big_endian) : macho_stream_get_u32(p, input->io.big_endian);
        r->name = "";
        if (stride == 16U) {
            r->library_ordinal = (r->raw & 0xffffU) > 0xfff0U ? (int64_t)(r->raw & 0xffffU) - 0x10000 : (int64_t)(r->raw & 0xffffU);
            r->weak = ((r->raw >> 16) & 1U) != 0;
            r->name_offset = (uint32_t)(r->raw >> 32);
            r->addend = (int64_t)macho_stream_get_u64(p + 8, input->io.big_endian);
            if ((r->raw >> 17) & 0x7fffU) state->malformed = true;
        } else {
            r->library_ordinal = (r->raw & 0xffU) > 0xf0U ? (int64_t)(r->raw & 0xffU) - 0x100 : (int64_t)(r->raw & 0xffU);
            r->weak = ((r->raw >> 8) & 1U) != 0;
            r->name_offset = (uint32_t)(r->raw >> 9);
            if (stride == 8U) r->addend = (int32_t)macho_stream_get_u32(p + 4, input->io.big_endian);
        }
        if (!h->symbols_format) {
            uint64_t name_offset = (uint64_t)h->symbols_offset + r->name_offset;
            const char *name = NULL;
            if (name_offset >= size && name_offset < h->size) state->truncated = true;
            else name = macho_record_string(state, data, size, name_offset, NULL, pd);
            if (name) r->name = name;
            else if (state->failed || state->capped) break;
        }
        ++*decoded;
        if (state->kind == XX_MACHO_RECORD_CHAINED_IMPORT) {
            xx_macho_record record;
            xx_mem_zero(&record, sizeof(record));
            record.chained_import = *r;
            if (!macho_record_push(state, &record, pd)) break;
        }
        if (xx_pd_is_stopped(pd)) { macho_record_hard_error(state, pd, "Chained-import reading cancelled"); break; }
    }
    return imports;
}

static bool macho_record_mark(uint8_t *seen, uint64_t offset, uint64_t size)
{
    uint64_t i;
    for (i = 0; i < size; ++i) {
        uint64_t at = offset + i;
        uint8_t bit = (uint8_t)(1U << (at % 8U));
        if (seen[at / 8U] & bit) return false;
        seen[at / 8U] |= bit;
    }
    return true;
}

static void macho_record_walk_chain(macho_record_input *input, xx_macho_record_state *state,
    const xx_macho_chained_start_record *start, uint32_t chain_start, uint8_t *seen,
    const xx_macho_chained_import_record *imports, uint32_t import_count, xx_pd_struct *pd)
{
    uint64_t in_page = chain_start;
    uint32_t steps = 0;
    uint32_t stride = start->pointer_format == 2U || start->pointer_format == 6U || start->pointer_format == 7U || start->pointer_format == 10U || start->pointer_format == 3U ? 4U : 8U;
    const macho_stream_segment *segment;
    bool ptr64 = start->pointer_format == 2U || start->pointer_format == 6U;
    bool ptr32 = start->pointer_format == 3U;
    uint32_t width = ptr32 ? 4U : 8U;
    if (!ptr64 && !ptr32 && start->pointer_format != 1U && start->pointer_format != 7U && start->pointer_format != 9U &&
        start->pointer_format != 10U && start->pointer_format != 12U) { state->unsupported = true; return; }
    if (start->segment_index >= input->io.segment_count) { state->malformed = true; return; }
    segment = &input->io.segments[start->segment_index];
    while (steps++ < start->page_size / stride + 1U && !state->failed && !state->capped) {
        uint64_t segment_at, address_offset, raw, target;
        uint8_t bytes[8];
        xx_macho_record record;
        xx_macho_chained_fixup_record *r = &record.chained_fixup;
        int64_t pointer_addend = 0;
        if (!macho_record_work(state)) return;
        if (in_page >= start->page_size || in_page % stride || width > start->page_size - in_page ||
            (seen[in_page / 8U] & (uint8_t)(1U << (in_page % 8U)))) { state->malformed = true; return; }
        seen[in_page / 8U] |= (uint8_t)(1U << (in_page % 8U));
        segment_at = (uint64_t)start->page_index * start->page_size + in_page;
        if (segment_at > segment->file_size || width > segment->file_size - segment_at ||
            segment_at > segment->virtual_size || width > segment->virtual_size - segment_at) { state->malformed = true; return; }
        xx_mem_zero(&record, sizeof(record));
        r->name = ""; r->target = UINT64_MAX;
        r->segment_index = start->segment_index; r->page_index = start->page_index;
        r->pointer_format = start->pointer_format;
        if (!macho_record_add(segment->file_offset, segment_at, &r->file_offset) ||
            !macho_record_add(start->segment_offset, segment_at, &address_offset) ||
            !macho_record_add(input->io.image_base, address_offset, &r->address) ||
            !macho_record_read(input, state, r->file_offset, bytes, width, pd)) { state->malformed = true; return; }
        raw = ptr32 ? macho_stream_get_u32(bytes, input->io.big_endian) : macho_stream_get_u64(bytes, input->io.big_endian);
        r->raw = raw;
        if (ptr32) {
            r->bind = (raw >> 31) != 0;
            r->next = (uint32_t)((raw >> 26) & 0x1fU);
            if (r->bind) {
                r->import_index = (uint32_t)(raw & 0xfffffU);
                pointer_addend = (int64_t)((raw >> 20) & 0x3fU);
            } else {
                r->target = raw & 0x3ffffffU;
                if (r->target > start->max_valid_pointer) {
                    /* dyld's rule for a word the linker only threaded into the chain. */
                    r->plain = true;
                    r->target = (r->target - (UINT64_C(0x04000000) + start->max_valid_pointer) / 2U) & UINT32_MAX;
                }
            }
        } else if (ptr64) {
            r->bind = (raw >> 63) != 0;
            r->next = (uint32_t)((raw >> 51) & 0xfffU);
            if (r->bind) {
                r->import_index = (uint32_t)(raw & 0xffffffU);
                pointer_addend = (int64_t)((raw >> 24) & 0xffU);
                if ((raw >> 32) & 0x7ffffU) state->malformed = true;
            } else {
                target = raw & UINT64_C(0xfffffffff);
                if (start->pointer_format == 6U && !macho_record_add(input->io.image_base, target, &target)) { state->malformed = true; return; }
                r->target = target | (((raw >> 36) & 0xffU) << 56);
                if ((raw >> 44) & 0x7fU) state->malformed = true;
            }
        } else {
            r->authenticated = (raw >> 63) != 0;
            r->bind = ((raw >> 62) & 1U) != 0;
            r->next = (uint32_t)((raw >> 51) & 0x7ffU);
            if (r->authenticated) {
                r->diversity = (uint16_t)(raw >> 32);
                r->address_diversity = ((raw >> 48) & 1U) != 0;
                r->key = (uint8_t)((raw >> 49) & 3U);
            }
            if (r->bind) {
                uint64_t mask = start->pointer_format == 12U ? 0xffffffU : 0xffffU;
                r->import_index = (uint32_t)(raw & mask);
                if ((raw & UINT64_C(0xffffffff)) & ~mask) state->malformed = true;
                if (!r->authenticated) {
                    uint64_t bits = (raw >> 32) & 0x7ffffU;
                    pointer_addend = (int64_t)(bits & 0x40000U ? bits | ~UINT64_C(0x7ffff) : bits);
                }
            } else if (r->authenticated) {
                if (!macho_record_add(input->io.image_base, raw & UINT64_C(0xffffffff), &r->target)) { state->malformed = true; return; }
            } else {
                target = raw & UINT64_C(0x7ffffffffff);
                if (start->pointer_format != 1U && start->pointer_format != 10U &&
                    !macho_record_add(input->io.image_base, target, &target)) { state->malformed = true; return; }
                r->target = target | (((raw >> 43) & 0xffU) << 56);
            }
        }
        if (r->bind) {
            const xx_macho_chained_import_record *import;
            if (r->import_index >= import_count) { state->malformed = true; return; }
            import = &imports[r->import_index];
            r->name = import->name; r->library_ordinal = import->library_ordinal; r->weak = import->weak;
            if (!macho_record_signed_add(import->addend, pointer_addend, &r->addend)) { state->malformed = true; return; }
        }
        if (!macho_record_push(state, &record, pd)) return;
        if (!r->next) return;
        in_page += (uint64_t)r->next * stride;
    }
    if (!state->failed && !state->capped) state->malformed = true;
}

static void macho_record_decode_chained(macho_record_input *input, xx_macho_record_state *state, const uint8_t *data, uint64_t size, xx_pd_struct *pd)
{
    xx_macho_chained_fixups_header h;
    xx_macho_chained_import_record *imports;
    uint32_t import_count = 0, segment_index, segment_count;
    uint8_t *occupied = NULL;
    bool big = input->io.big_endian;
    if (!macho_record_chained_header(state, data, size, big, &h)) return;
    ((macho_record_storage *)state->internal_state)->header = h;
    ((macho_record_storage *)state->internal_state)->has_header = true;
    imports = macho_record_chained_imports(input, state, data, size, &h, &import_count, pd);
    if (state->kind == XX_MACHO_RECORD_CHAINED_IMPORT || state->failed || state->capped || !h.starts_offset) {
        xx_mem_free(imports); return;
    }
    if (state->kind == XX_MACHO_RECORD_CHAINED_START) state->declared_count = h.segment_count;
    segment_count = h.segment_count;
    if (segment_count > MACHO_RECORD_COMMAND_LIMIT) { segment_count = MACHO_RECORD_COMMAND_LIMIT; state->capped = true; }
    occupied = (uint8_t *)xx_mem_calloc((size_t)((size + 7U) / 8U), 1U);
    if (!occupied) { xx_mem_free(imports); macho_record_hard_error(state, pd, "Cannot allocate chained-start bounds"); return; }
    (void)macho_record_mark(occupied, 0, 28U);
    if (!macho_record_mark(occupied, h.starts_offset, 4U + (uint64_t)h.segment_count * 4U)) state->malformed = true;
    if (h.imports_count && h.imports_offset < size) {
        uint32_t stride = h.imports_format == 1U ? 4U : h.imports_format == 2U ? 8U : 16U;
        uint64_t bytes = (uint64_t)h.imports_count * stride;
        if (bytes > size - h.imports_offset) bytes = size - h.imports_offset;
        if (!macho_record_mark(occupied, h.imports_offset, bytes)) state->malformed = true;
    }
    if (h.symbols_offset && h.symbols_offset < size && !macho_record_mark(occupied, h.symbols_offset, size - h.symbols_offset)) state->malformed = true;
    for (segment_index = 0; segment_index < segment_count && !state->failed; ++segment_index) {
        uint32_t relative = macho_stream_get_u32(data + h.starts_offset + 4U + (uint64_t)segment_index * 4U, big);
        uint64_t at = (uint64_t)h.starts_offset + relative;
        uint32_t info_size, page;
        xx_macho_chained_start_record current;
        if (!relative) {
            if (state->kind == XX_MACHO_RECORD_CHAINED_START) {
                xx_macho_record record;
                xx_mem_zero(&record, sizeof(record));
                record.chained_start.segment_index = segment_index;
                record.chained_start.page_index = record.chained_start.page_start = UINT16_MAX;
                record.chained_start.file_offset = state->payload_offset + h.starts_offset + 4U + (uint64_t)segment_index * 4U;
                if (!macho_record_push(state, &record, pd)) break;
            }
            continue;
        }
        if (at > size || 22U > size - at) { state->malformed = true; continue; }
        info_size = macho_stream_get_u32(data + at, big);
        if (info_size < 22U || info_size > size - at || !macho_record_mark(occupied, at, info_size)) {
            state->malformed = true; continue;
        }
        xx_mem_zero(&current, sizeof(current));
        current.segment_index = segment_index;
        current.present = true;
        current.segment_info_offset = (uint32_t)at;
        current.size = info_size;
        current.page_size = macho_stream_get_u16(data + at + 4U, big);
        current.pointer_format = macho_stream_get_u16(data + at + 6U, big);
        current.segment_offset = macho_stream_get_u64(data + at + 8U, big);
        current.max_valid_pointer = macho_stream_get_u32(data + at + 16U, big);
        current.page_count = macho_stream_get_u16(data + at + 20U, big);
        if (!current.page_size || (current.page_size & (current.page_size - 1U)) || current.page_size < 8U ||
            current.page_count > (info_size - 22U) / 2U) { state->malformed = true; continue; }
        {
            uint64_t address;
            if (segment_index >= input->io.segment_count ||
                !macho_record_add(input->io.image_base, current.segment_offset, &address) ||
                address != input->io.segments[segment_index].virtual_address) { state->malformed = true; continue; }
        }
        if (!current.page_count && state->kind == XX_MACHO_RECORD_CHAINED_START) {
            xx_macho_record record;
            xx_mem_zero(&record, sizeof(record));
            current.page_index = current.page_start = UINT16_MAX;
            current.file_offset = state->payload_offset + at;
            record.chained_start = current;
            if (!macho_record_push(state, &record, pd)) break;
        }
        current.has_page = true;
        for (page = 0; page < current.page_count && !state->failed && !state->capped; ++page) {
            uint16_t start;
            if (!macho_record_work(state)) break;
            current.page_index = (uint16_t)page;
            current.page_start = start = macho_stream_get_u16(data + at + 22U + (uint64_t)page * 2U, big);
            current.file_offset = state->payload_offset + at + 22U + (uint64_t)page * 2U;
            if (state->kind == XX_MACHO_RECORD_CHAINED_START) {
                xx_macho_record record;
                xx_mem_zero(&record, sizeof(record)); record.chained_start = current;
                if (!macho_record_push(state, &record, pd)) break;
            } else if (start != 0xffffU) {
                uint8_t *seen = (uint8_t *)xx_mem_calloc((current.page_size + 7U) / 8U, 1U);
                if (!seen) { macho_record_hard_error(state, pd, "Cannot allocate chained-page traversal"); break; }
                if (start & 0x8000U) {
                    uint32_t extra = start & 0x7fffU, count = (info_size - 22U) / 2U;
                    if (extra < current.page_count || extra >= count) state->malformed = true;
                    else for (; extra < count && !state->failed && !state->capped; ++extra) {
                        uint16_t item;
                        if (!macho_record_work(state)) break;
                        item = macho_stream_get_u16(data + at + 22U + (uint64_t)extra * 2U, big);
                        macho_record_walk_chain(input, state, &current, item & 0x7fffU, seen, imports, import_count, pd);
                        if (item & 0x8000U) break;
                    }
                    if (extra >= count) state->malformed = true;
                } else macho_record_walk_chain(input, state, &current, start, seen, imports, import_count, pd);
                xx_mem_free(seen);
            }
            if (xx_pd_is_stopped(pd)) { macho_record_hard_error(state, pd, "Chained-fixup reading cancelled"); break; }
        }
    }
    xx_mem_free(occupied); xx_mem_free(imports);
}


static const char *macho_record_device_string(macho_record_input *input, xx_macho_record_state *state,
    uint64_t table_offset, uint64_t table_size, uint64_t index, xx_pd_struct *pd)
{
    uint64_t size;
    uint8_t *buffer;
    const char *name;
    if (index >= table_size || table_offset > (uint64_t)input->io.size ||
        table_size > (uint64_t)input->io.size - table_offset) { state->malformed = true; return ""; }
    size = table_size - index;
    if (size > XX_MACHO_STREAM_STRING_LIMIT) size = XX_MACHO_STREAM_STRING_LIMIT;
    if (input->name_work >= XX_MACHO_STREAM_TABLE_LIMIT) { state->capped = true; return ""; }
    input->name_work += size;
    buffer = (uint8_t *)xx_mem_alloc((size_t)size);
    if (!buffer) { macho_record_hard_error(state, pd, "Cannot allocate Mach-O table name"); return ""; }
    if (!macho_record_read(input, state, table_offset + index, buffer, (size_t)size, pd)) { xx_mem_free(buffer); return ""; }
    name = macho_record_string(state, buffer, size, 0, NULL, pd);
    xx_mem_free(buffer);
    return name ? name : "";
}

static const char *macho_record_symbol_name(macho_record_input *input, xx_macho_record_state *state, uint32_t index, xx_pd_struct *pd)
{
    uint32_t stride = input->io.is_64 ? 16U : 12U;
    uint8_t bytes[4];
    uint64_t offset = (uint64_t)input->symoff + (uint64_t)index * stride;
    uint32_t strx;
    if (!input->nsyms || !input->strsize) return "";
    if (index >= input->nsyms || (uint64_t)input->nsyms * stride > XX_MACHO_STREAM_TABLE_LIMIT ||
        input->strsize > XX_MACHO_STREAM_TABLE_LIMIT) { state->malformed = true; return ""; }
    if (!macho_record_read(input, state, offset, bytes, 4U, pd)) return "";
    strx = macho_stream_get_u32(bytes, input->io.big_endian);
    return macho_record_device_string(input, state, input->stroff, input->strsize, strx, pd);
}

static void macho_record_decode_dysymtab(macho_record_input *input, xx_macho_record_state *state,
    const uint8_t *data, uint64_t size, xx_pd_struct *pd)
{
    bool module = state->kind == XX_MACHO_RECORD_DYSYMTAB_MODULE;
    bool reference = state->kind == XX_MACHO_RECORD_DYSYMTAB_REFERENCE;
    bool indirect = state->kind == XX_MACHO_RECORD_DYSYMTAB_INDIRECT_SYMBOL;
    bool relocation = state->kind == XX_MACHO_RECORD_DYSYMTAB_EXTERNAL_RELOCATION || state->kind == XX_MACHO_RECORD_DYSYMTAB_LOCAL_RELOCATION;
    uint32_t stride = module ? (input->io.is_64 ? 56U : 52U) : reference || indirect ? 4U : 8U;
    uint64_t count = size / stride, i;
    bool big = input->io.big_endian;
    if (size % stride) state->malformed = true;
    if (!state->declared_count) state->declared_count = state->payload_size / stride;
    for (i = 0; i < count && !state->failed; ++i) {
        const uint8_t *p = data + i * stride;
        xx_macho_record record;
        xx_macho_dysymtab_record *r = &record.dysymtab;
        xx_mem_zero(&record, sizeof(record));
        r->index = (uint32_t)i;
        r->encoded_size = stride;
        r->file_offset = state->payload_offset + i * stride;
        r->name = "";
        r->raw = macho_stream_get_u32(p, big);
        if (module) {
            r->module_name = r->raw;
            r->iextdefsym = macho_stream_get_u32(p + 4, big); r->nextdefsym = macho_stream_get_u32(p + 8, big);
            r->irefsym = macho_stream_get_u32(p + 12, big); r->nrefsym = macho_stream_get_u32(p + 16, big);
            r->ilocalsym = macho_stream_get_u32(p + 20, big); r->nlocalsym = macho_stream_get_u32(p + 24, big);
            r->iextrel = macho_stream_get_u32(p + 28, big); r->nextrel = macho_stream_get_u32(p + 32, big);
            r->iinit_iterm = macho_stream_get_u32(p + 36, big); r->ninit_nterm = macho_stream_get_u32(p + 40, big);
            r->objc_module_info_size = macho_stream_get_u32(p + (input->io.is_64 ? 44U : 48U), big);
            r->objc_module_info_address = input->io.is_64 ? macho_stream_get_u64(p + 48, big) : macho_stream_get_u32(p + 44, big);
            if (input->strsize) r->name = macho_record_device_string(input, state, input->stroff, input->strsize, r->module_name, pd);
        } else if (reference) {
            r->symbol_index = big ? r->raw >> 8 : r->raw & 0xffffffU;
            r->flags = big ? r->raw & 0xffU : r->raw >> 24;
            r->name = macho_record_symbol_name(input, state, r->symbol_index, pd);
        } else if (indirect) {
            r->symbol_index = r->raw;
            if (!(r->raw & 0xc0000000U)) r->name = macho_record_symbol_name(input, state, r->symbol_index, pd);
        } else if (relocation) {
            uint32_t a = r->raw, info = macho_stream_get_u32(p + 4, big);
            r->raw_address = a; r->raw_info = info;
            r->scattered = (a & 0x80000000U) != 0 && input->cpu_type != 0x01000007U && input->cpu_type != 0x0100000cU;
            if (r->scattered) {
                r->relocation_address = a & 0xffffffU; r->relocation_value = info;
                r->pcrel = (uint8_t)((a >> 30) & 1U); r->length = (uint8_t)((a >> 28) & 3U);
                r->type = (uint8_t)((a >> 24) & 15U);
            } else {
                r->relocation_address = a;
                r->symbol_index = big ? info >> 8 : info & 0xffffffU;
                r->pcrel = (uint8_t)((info >> (big ? 7U : 24U)) & 1U);
                r->length = (uint8_t)((info >> (big ? 5U : 25U)) & 3U);
                r->external = (uint8_t)((info >> (big ? 4U : 27U)) & 1U);
                r->type = (uint8_t)(big ? info & 15U : info >> 28);
                if (r->external) r->name = macho_record_symbol_name(input, state, r->symbol_index, pd);
            }
        } else {
            r->symbol_index = r->raw;
            r->module_index = macho_stream_get_u32(p + 4, big);
            r->name = macho_record_symbol_name(input, state, r->symbol_index, pd);
        }
        if (!macho_record_push(state, &record, pd)) break;
        if (xx_pd_is_stopped(pd)) { macho_record_hard_error(state, pd, "Dysymtab reading cancelled"); break; }
    }
}

static xx_macho_record_state *macho_record_create(Abstractformat *format, xx_macho_record_kind_t kind,
    bool explicit_range, uint64_t offset, uint64_t size, xx_pd_struct *pd)
{
    xx_macho_record_state *state;
    macho_record_storage *storage;
    macho_record_input input;
    uint8_t *data = NULL;
    uint64_t readable = 0;
    unsigned source = (unsigned)kind, i;
    if (!format || (unsigned)kind > XX_MACHO_RECORD_DYSYMTAB_LOCAL_RELOCATION || xx_pd_is_stopped(pd)) {
        xx_pd_set_error(pd, XXFC_ERR_INVALID_ARG, "Invalid Mach-O record cursor arguments");
        return NULL;
    }
    state = (xx_macho_record_state *)xx_mem_calloc(1U, sizeof(*state));
    storage = (macho_record_storage *)xx_mem_calloc(1U, sizeof(*storage));
    if (!state || !storage) {
        xx_mem_free(state); xx_mem_free(storage);
        xx_pd_set_error(pd, XXFC_ERR_OUT_OF_MEMORY, "Cannot allocate a Mach-O record cursor");
        return NULL;
    }
    state->format = format; state->kind = kind; state->current_index = -1; state->internal_state = storage;
    if (!macho_record_input_init(&input, state, format, pd)) goto finished;
    if (source >= XX_MACHO_RECORD_REBASE_OPCODE && source <= XX_MACHO_RECORD_LAZY_BIND_OPCODE) source -= XX_MACHO_RECORD_REBASE_OPCODE;
    if (source == XX_MACHO_RECORD_CHAINED_START || source == XX_MACHO_RECORD_CHAINED_FIXUP) source = XX_MACHO_RECORD_CHAINED_IMPORT;
    if (explicit_range) { state->payload_offset = offset; state->payload_size = size; }
    else if (input.present[source]) {
        state->payload_offset = input.offsets[source]; state->payload_size = input.sizes[source];
        state->declared_count = input.counts[source];
    }
    if (!explicit_range && source >= XX_MACHO_RECORD_DYSYMTAB_TOC) {
        for (i = XX_MACHO_RECORD_DYSYMTAB_TOC; i <= XX_MACHO_RECORD_DYSYMTAB_LOCAL_RELOCATION; ++i) {
            if (i != source && macho_record_overlap(state->payload_offset, state->payload_size, input.offsets[i], input.sizes[i])) {
                state->malformed = true;
                goto finished;
            }
        }
    }
    data = macho_record_payload(&input, state, &readable, pd);
    if (!data) goto finished;
    if (kind <= XX_MACHO_RECORD_LAZY_BIND_OPCODE) macho_record_decode_dyld(&input, state, data, readable, pd);
    else if (kind == XX_MACHO_RECORD_EXPORT) macho_record_decode_exports(&input, state, data, readable, pd);
    else if (kind == XX_MACHO_RECORD_FUNCTION_START) macho_record_decode_functions(&input, state, data, readable, pd);
    else if (kind == XX_MACHO_RECORD_DATA_IN_CODE) macho_record_decode_data(&input, state, data, readable, pd);
    else if (kind <= XX_MACHO_RECORD_CHAINED_FIXUP) macho_record_decode_chained(&input, state, data, readable, pd);
    else macho_record_decode_dysymtab(&input, state, data, readable, pd);
finished:
    xx_mem_free(data);
    macho_stream_input_cleanup(&input.io);
    if (state->failed) {
        xx_macho_free_records_reading(format, state);
        return NULL;
    }
    state->total_records = storage->count;
    if (storage->count) {
        state->current_index = 0;
        state->current_record = storage->records[0];
        state->has_record = true;
    }
    return state;
}

xx_macho_record_state *xx_macho_create_records_reading(Abstractformat *self, xx_macho_record_kind_t kind, xx_pd_struct *pd)
{
    return macho_record_create(self, kind, false, 0, 0, pd);
}

xx_macho_record_state *xx_macho_create_records_reading_at(Abstractformat *self, xx_macho_record_kind_t kind,
    uint64_t offset, uint64_t size, xx_pd_struct *pd)
{
    return macho_record_create(self, kind, true, offset, size, pd);
}

const xx_macho_record *xx_macho_get_current_record(Abstractformat *self, const xx_macho_record_state *state)
{
    return self && state && state->format == self && state->has_record && !state->failed ? &state->current_record : NULL;
}

bool xx_macho_record_move_to_next(Abstractformat *self, xx_macho_record_state *state, xx_pd_struct *pd)
{
    macho_record_storage *storage;
    if (!self || !state || state->format != self || state->failed || !state->has_record) return false;
    if (xx_pd_is_stopped(pd)) {
        state->has_record = false;
        return macho_record_hard_error(state, pd, "Mach-O record cursor cancelled");
    }
    storage = (macho_record_storage *)state->internal_state;
    ++state->current_index;
    state->has_record = state->current_index < storage->count;
    if (state->has_record) state->current_record = storage->records[state->current_index];
    return state->has_record;
}

void xx_macho_free_records_reading(Abstractformat *self, xx_macho_record_state *state)
{
    macho_record_storage *storage;
    uint32_t i;
    (void)self;
    if (!state) return;
    storage = (macho_record_storage *)state->internal_state;
    if (storage) {
        for (i = 0; i < storage->string_count; ++i) xx_mem_free(storage->strings[i]);
        xx_mem_free(storage->strings); xx_mem_free(storage->records); xx_mem_free(storage);
    }
    xx_mem_free(state);
}

bool xx_macho_read_chained_fixups_header(Abstractformat *self, xx_macho_chained_fixups_header *output, xx_pd_struct *pd)
{
    macho_record_input input;
    xx_macho_record_state state;
    xx_macho_chained_fixups_header header;
    uint8_t bytes[28], count[4];
    uint64_t offset, size;
    bool result = false;
    if (!output) return false;
    xx_mem_zero(output, sizeof(*output));
    xx_mem_zero(&state, sizeof(state));
    if (!macho_record_input_init(&input, &state, self, pd)) goto finished;
    if (!input.present[XX_MACHO_RECORD_CHAINED_IMPORT]) goto finished;
    offset = input.offsets[XX_MACHO_RECORD_CHAINED_IMPORT];
    size = input.sizes[XX_MACHO_RECORD_CHAINED_IMPORT];
    if (size < 28U || !macho_record_read(&input, &state, offset, bytes, 28U, pd)) goto finished;
    macho_record_chained_fields(bytes, input.io.big_endian, &header);
    header.file_offset = offset; header.size = size;
    if (header.starts_offset) {
        if (header.starts_offset < 28U || header.starts_offset > size || 4U > size - header.starts_offset ||
            !macho_record_read(&input, &state, offset + header.starts_offset, count, 4U, pd)) goto finished;
        header.segment_count = macho_stream_get_u32(count, input.io.big_endian);
    }
    result = macho_record_chained_layout(&state, &header);
    if (result) *output = header;
finished:
    macho_stream_input_cleanup(&input.io);
    return result;
}

