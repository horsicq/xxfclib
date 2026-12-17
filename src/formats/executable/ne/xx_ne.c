/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

#include "../../xx_archive_reader_templates.h"
#include "xxfclib/rt/xx_rt.h"
#include "xx_ne_private.h"
#include "xx_ne_stream_internal.h"
#include "xxfclib/formats/executable/ne/xx_ne.h"
#include "xx_ne_defs.h"

#include "xxfclib/data/xx_data.h"
#include "xxfclib/memory/xx_memory.h"

#include <limits.h>
#include <stdio.h>
#include <string.h>

static bool xx_ne_range(const Abstractformat *format, uint64_t relative, uint64_t size, int64_t *absolute)
{
    int64_t total;
    uint64_t available;
    if (!format || !format->device || format->base_address < 0) return false;
    total = xx_io_total_size(format->device);
    if (total < format->base_address) return false;
    available = (uint64_t)(total - format->base_address);
    if (relative > available || size > available - relative || relative > (uint64_t)(INT64_MAX - format->base_address)) return false;
    if (absolute) *absolute = format->base_address + (int64_t)relative;
    return true;
}

static bool xx_ne_add_u64(uint64_t left, uint64_t right, uint64_t *result)
{
    if (!result || right > UINT64_MAX - left) return false;
    *result = left + right;
    return true;
}

static bool xx_ne_header_at(const Abstractformat *format, uint64_t relative, int64_t *absolute)
{
    int64_t offset;
    if (!xx_ne_range(format, relative, XX_NE_HEADER_SIZE, &offset) || xx_io_get_u16(format->device, offset, false) != XX_NE_SIGNATURE) return false;
    if (absolute) *absolute = offset;
    return true;
}

/* Old NE linkers stored a 16-bit header pointer at 0x3c. Some damaged files
 * retain a valid low word while the high word contains unrelated bytes. Try
 * the full pointer first, then its low word only when the full pointer does not
 * identify a complete NE header. */
static bool xx_ne_header_offset(const Abstractformat *format, uint64_t *relative, int64_t *absolute)
{
    uint32_t candidate;
    uint16_t legacy;
    if (!format || !relative || !absolute || !xx_ne_range(format, 0U, XX_NE_DOS_HEADER_SIZE, NULL) ||
        xx_io_get_u16(format->device, format->base_address, false) != UINT16_C(0x5a4d))
        return false;
    candidate = xx_io_get_u32(format->device, format->base_address + 0x3c, false);
    if (xx_ne_header_at(format, candidate, absolute)) {
        *relative = candidate;
        return true;
    }
    legacy = (uint16_t)candidate;
    if ((uint32_t)legacy != candidate && xx_ne_header_at(format, legacy, absolute)) {
        *relative = legacy;
        return true;
    }
    return false;
}

static void xx_ne_parsed_cleanup(xx_ne *parsed)
{
    if (!parsed) return;
    if (parsed->segments) xx_mem_free(parsed->segments);
    if (parsed->entries) xx_mem_free(parsed->entries);
    parsed->segments = NULL;
    parsed->entries = NULL;
}

static bool xx_ne_entry_offset(const xx_ne *parsed, uint16_t segment_index, uint16_t segment_offset, uint64_t *offset)
{
    const xx_ne_segment *segment;
    uint64_t base;
    if (!parsed || !offset || segment_index == 0U || segment_index > parsed->parsed_segment_count) return false;
    segment = &parsed->segments[segment_index - 1U];
    base = (uint64_t)segment->sector_offset << parsed->effective_alignment_shift;
    return xx_ne_add_u64(base, segment_offset, offset);
}

/* Mark entries into iterated (NSITER) segments: their segment offset is a
 * logical offset in the expanded data, so no stored file position exists. */
static void xx_ne_entry_classify(const xx_ne *parsed, xx_ne_entry *entry)
{
    const xx_ne_segment *segment;
    entry->is_iterated = false;
    entry->has_file_offset = false;
    if (entry->is_constant || entry->segment_index == 0U || entry->segment_index > parsed->parsed_segment_count) return;
    segment = &parsed->segments[entry->segment_index - 1U];
    if ((segment->flags & XX_NE_SEGMENT_ITERATED) != 0U) {
        entry->is_iterated = true;
        entry->offset = 0U;
        return;
    }
    entry->has_file_offset = segment->file_offset >= 0 && (int64_t)entry->segment_offset < segment->file_size;
}

static bool xx_ne_parse_entries(Abstractformat *format, xx_ne *parsed, uint64_t available, uint64_t *format_end, uint64_t *export_count)
{
    uint64_t table_relative;
    uint64_t table_size;
    uint64_t current = 0U;
    uint64_t capacity;
    uint32_t ordinal = 1U;
    int64_t absolute;
    uint16_t initial_segment;
    uint16_t initial_offset;

    if (!format || !parsed || !format_end || !xx_ne_add_u64(parsed->ne_offset, parsed->entry_table_offset, &table_relative) || table_relative > available) return true;
    table_size = parsed->entry_table_offset ? parsed->entry_table_size : 0U;
    if (table_size > available - table_relative) table_size = available - table_relative;
    parsed->parsed_entry_table_size = (uint32_t)table_size;
    if (table_relative + table_size > *format_end) *format_end = table_relative + table_size;

    /* Every materialized table record consumes at least three bytes. */
    capacity = table_size / 3U + 2U;
    if (capacity > SIZE_MAX / sizeof(*parsed->entries)) return false;
    parsed->entries = (xx_ne_entry *)xx_mem_calloc((size_t)capacity, sizeof(*parsed->entries));
    if (!parsed->entries) return false;

    initial_segment = (uint16_t)(parsed->initial_cs_ip >> 16U);
    initial_offset = (uint16_t)parsed->initial_cs_ip;
    if (initial_segment != 0U) {
        xx_ne_entry *entry = &parsed->entries[parsed->entry_count++];
        entry->segment_index = initial_segment;
        entry->segment_offset = initial_offset;
        entry->offset = initial_offset;
        entry->is_initial = true;
        entry->kind = XX_NE_ENTRY_KIND_INITIAL;
        (void)xx_ne_entry_offset(parsed, initial_segment, initial_offset, &entry->offset);
        xx_ne_entry_classify(parsed, entry);
    }

    if (!xx_ne_range(format, table_relative, table_size, &absolute)) return false;
    while (current + 2U <= table_size) {
        uint8_t count = xx_io_get_u8(format->device, absolute + (int64_t)current);
        uint8_t bundle_type = xx_io_get_u8(format->device, absolute + (int64_t)current + 1);
        uint64_t record_size;
        uint8_t index;
        current += 2U;
        if (count == 0U) break;
        if (bundle_type == 0U) {
            ordinal += count;
            continue;
        }
        record_size = bundle_type == 0xffU ? 6U : 3U;
        for (index = 0U; index < count; ++index, ++ordinal) {
            xx_ne_entry *entry;
            uint16_t segment_index;
            uint16_t segment_offset;
            if (record_size > table_size - current || parsed->entry_count >= capacity) return true;
            if (bundle_type == 0xffU) {
                segment_index = xx_io_get_u8(format->device, absolute + (int64_t)current + 3);
                segment_offset = xx_io_get_u16(format->device, absolute + (int64_t)current + 4, false);
            } else {
                segment_index = bundle_type;
                segment_offset = xx_io_get_u16(format->device, absolute + (int64_t)current + 1, false);
            }
            entry = &parsed->entries[parsed->entry_count++];
            entry->ordinal = ordinal;
            entry->segment_index = segment_index;
            entry->segment_offset = segment_offset;
            entry->is_movable = bundle_type == 0xffU;
            entry->bundle_type = bundle_type;
            entry->flags = xx_io_get_u8(format->device, absolute + (int64_t)current);
            entry->kind = bundle_type == 0xffU ? XX_NE_ENTRY_KIND_MOVABLE : bundle_type == 0xfeU ? XX_NE_ENTRY_KIND_CONSTANT : XX_NE_ENTRY_KIND_FIXED;
            entry->is_constant = bundle_type == 0xfeU;
            if (entry->flags & 1U) ++*export_count;
            entry->offset = 0U;
            /* A constant bundle has no segment: its "offset" is a value. */
            if (!entry->is_constant) (void)xx_ne_entry_offset(parsed, segment_index, segment_offset, &entry->offset);
            xx_ne_entry_classify(parsed, entry);
            current += record_size;
        }
    }
    return true;
}

static xx_os_t xx_ne_os(uint8_t target)
{
    switch (target) {
        case 1:
        case 0x81: return XX_OS_OS2;
        case 2:
        case 4:
        case 0x82: return XX_OS_WINDOWS;
        case 3: return XX_OS_DOS;
        default: return XX_OS_UNKNOWN;
    }
}

static bool xx_ne_parse(Abstractformat *format, xx_ne *parsed, xx_pd_struct *pd)
{
    int64_t total;
    uint64_t available;
    uint64_t ne_offset;
    uint64_t table_relative;
    uint64_t table_size;
    uint64_t format_end;
    uint64_t import_count = 0U;
    uint64_t export_count = 0U;
    uint64_t resource_count = 0U;
    int64_t absolute;
    uint16_t index;

    if (!parsed) return false;
    xx_mem_zero(parsed, sizeof(*parsed));
    if (!format || !format->device || format->base_address < 0 || xx_pd_is_stopped(pd)) return false;
    total = xx_io_total_size(format->device);
    if (total < format->base_address) return false;
    available = (uint64_t)(total - format->base_address);
    if (available < XX_NE_DOS_HEADER_SIZE || xx_io_get_u16(format->device, format->base_address, false) != UINT16_C(0x5a4d)) return false;

    if (!xx_ne_header_offset(format, &ne_offset, &absolute)) return false;

    parsed->ne_offset = (uint32_t)ne_offset;
    parsed->entry_table_offset = xx_io_get_u16(format->device, absolute + 4, false);
    parsed->entry_table_size = xx_io_get_u16(format->device, absolute + 6, false);
    parsed->file_load_crc = xx_io_get_u32(format->device, absolute + 8, false);
    parsed->flags = xx_io_get_u16(format->device, absolute + 0x0c, false);
    parsed->initial_cs_ip = xx_io_get_u32(format->device, absolute + 0x14, false);
    parsed->initial_ss_sp = xx_io_get_u32(format->device, absolute + 0x18, false);
    parsed->segment_count = xx_io_get_u16(format->device, absolute + 0x1c, false);
    parsed->module_reference_count = xx_io_get_u16(format->device, absolute + 0x1e, false);
    parsed->nonresident_name_table_size = xx_io_get_u16(format->device, absolute + 0x20, false);
    parsed->segment_table_offset = xx_io_get_u16(format->device, absolute + 0x22, false);
    parsed->resource_table_offset = xx_io_get_u16(format->device, absolute + 0x24, false);
    parsed->resident_name_table_offset = xx_io_get_u16(format->device, absolute + 0x26, false);
    parsed->module_reference_table_offset = xx_io_get_u16(format->device, absolute + 0x28, false);
    parsed->imported_name_table_offset = xx_io_get_u16(format->device, absolute + 0x2a, false);
    parsed->nonresident_name_table_offset = xx_io_get_u32(format->device, absolute + 0x2c, false);
    parsed->movable_entry_count = xx_io_get_u16(format->device, absolute + 0x30, false);
    parsed->alignment_shift = xx_io_get_u16(format->device, absolute + 0x32, false);
    parsed->resource_segment_count = xx_io_get_u16(format->device, absolute + 0x34, false);
    parsed->target_os = xx_io_get_u8(format->device, absolute + 0x36);
    parsed->other_flags = xx_io_get_u8(format->device, absolute + 0x37);
    parsed->expected_version = xx_io_get_u16(format->device, absolute + 0x3e, false);
    parsed->effective_alignment_shift = parsed->alignment_shift == 0U ? 9U :
        (parsed->alignment_shift > XX_NE_MAX_ALIGNMENT_SHIFT ? XX_NE_MAX_ALIGNMENT_SHIFT : parsed->alignment_shift);

    table_relative = ne_offset + parsed->segment_table_offset;
    table_size = (uint64_t)parsed->segment_count * XX_NE_SEGMENT_RECORD_SIZE;
    if (table_relative > available) table_size = 0U;
    else if (table_size > available - table_relative) table_size = available - table_relative;
    parsed->parsed_segment_count = (uint16_t)(table_size / XX_NE_SEGMENT_RECORD_SIZE);
    table_size = (uint64_t)parsed->parsed_segment_count * XX_NE_SEGMENT_RECORD_SIZE;
    if (table_size != 0U && !xx_ne_range(format, table_relative, table_size, &absolute)) return false;
    if (parsed->parsed_segment_count != 0U) {
        parsed->segments = (xx_ne_segment *)xx_mem_alloc((size_t)parsed->parsed_segment_count * sizeof(*parsed->segments));
        if (!parsed->segments) return false;
        xx_mem_zero(parsed->segments, (size_t)parsed->parsed_segment_count * sizeof(*parsed->segments));
    }

    format_end = ne_offset + XX_NE_HEADER_SIZE;
    if (table_relative + table_size > format_end) format_end = table_relative + table_size;
    for (index = 0U; index < parsed->parsed_segment_count; ++index) {
        xx_ne_segment *segment = &parsed->segments[index];
        uint64_t record_relative = table_relative + (uint64_t)index * XX_NE_SEGMENT_RECORD_SIZE;
        uint64_t segment_relative;
        uint64_t declared_size;
        uint64_t clipped_size = 0U;
        uint64_t segment_end;
        int64_t record_absolute;
        (void)xx_ne_range(format, record_relative, XX_NE_SEGMENT_RECORD_SIZE, &record_absolute);
        segment->sector_offset = xx_io_get_u16(format->device, record_absolute, false);
        segment->file_size_field = xx_io_get_u16(format->device, record_absolute + 2, false);
        segment->flags = xx_io_get_u16(format->device, record_absolute + 4, false);
        segment->minimum_allocation = xx_io_get_u16(format->device, record_absolute + 6, false);
        declared_size = segment->file_size_field ? segment->file_size_field : UINT64_C(0x10000);
        if (segment->sector_offset == 0U) {
            segment->file_offset = -1;
            segment->file_size = 0;
            continue;
        }
        segment_relative = (uint64_t)segment->sector_offset << parsed->effective_alignment_shift;
        if (segment_relative < available) {
            clipped_size = declared_size;
            if (clipped_size > available - segment_relative) clipped_size = available - segment_relative;
        }
        segment->file_offset = clipped_size != 0U ? (int64_t)segment_relative : -1;
        segment->file_size = (int64_t)clipped_size;
        if (clipped_size != 0U && xx_ne_add_u64(segment_relative, clipped_size, &segment_end) && segment_end > format_end) format_end = segment_end;

        if ((segment->flags & XX_NE_SEGMENT_HAS_RELOCATIONS) != 0U && xx_ne_add_u64(segment_relative, declared_size, &segment_end) &&
            xx_ne_range(format, segment_end, 2U, &record_absolute)) {
            uint16_t relocation_count = xx_io_get_u16(format->device, record_absolute, false);
            uint64_t relocation_size = UINT64_C(2) + (uint64_t)relocation_count * UINT64_C(8);
            if (xx_ne_range(format, segment_end, relocation_size, &record_absolute)) {
                uint16_t relocation_index;
                uint64_t relocation_end = segment_end + relocation_size;
                if (relocation_end > format_end) format_end = relocation_end;
                for (relocation_index = 0U; relocation_index < relocation_count; ++relocation_index) {
                    uint8_t target = xx_io_get_u8(format->device, record_absolute + 2 + (int64_t)relocation_index * 8 + 1) & 3U;
                    if (target == 1U || target == 2U) ++import_count;
                }
            }
        }
    }

    if (!xx_ne_parse_entries(format, parsed, available, &format_end, &export_count)) return false;

    if (parsed->resource_table_offset != 0U && parsed->resident_name_table_offset > parsed->resource_table_offset &&
        xx_ne_add_u64(ne_offset, parsed->resource_table_offset, &table_relative) && table_relative < available) {
        uint64_t declared_span = (uint64_t)parsed->resident_name_table_offset - parsed->resource_table_offset;
        uint64_t bounded_span = declared_span < available - table_relative ? declared_span : available - table_relative;
        parsed->parsed_resource_table_size = (uint32_t)bounded_span;
        if (table_relative + bounded_span > format_end) format_end = table_relative + bounded_span;
    }

    if (parsed->resource_table_offset != 0U && parsed->resource_table_offset != parsed->resident_name_table_offset &&
        xx_ne_add_u64(ne_offset, parsed->resource_table_offset, &table_relative) && xx_ne_range(format, table_relative, 2U, &absolute)) {
        uint16_t resource_shift = xx_io_get_u16(format->device, absolute, false);
        uint64_t current = table_relative + 2U;
        if (resource_shift <= 47U) {
            while (xx_ne_range(format, current, XX_NE_RESOURCE_TYPE_SIZE, &absolute)) {
                uint16_t type = xx_io_get_u16(format->device, absolute, false);
                uint16_t count;
                uint64_t names_size;
                uint16_t resource_index;
                if (type == 0U) {
                    current += 2U;
                    if (current > format_end) format_end = current;
                    break;
                }
                count = xx_io_get_u16(format->device, absolute + 2, false);
                names_size = (uint64_t)count * XX_NE_RESOURCE_NAME_SIZE;
                if (!xx_ne_range(format, current + XX_NE_RESOURCE_TYPE_SIZE, names_size, &absolute)) break;
                resource_count += count;
                for (resource_index = 0U; resource_index < count; ++resource_index) {
                    int64_t name_absolute = absolute + (int64_t)resource_index * XX_NE_RESOURCE_NAME_SIZE;
                    uint64_t resource_relative = (uint64_t)xx_io_get_u16(format->device, name_absolute, false) << resource_shift;
                    uint64_t resource_size = (uint64_t)xx_io_get_u16(format->device, name_absolute + 2, false) << resource_shift;
                    uint64_t resource_end;
                    if (xx_ne_range(format, resource_relative, resource_size, NULL) && xx_ne_add_u64(resource_relative, resource_size, &resource_end) &&
                        resource_end > format_end)
                        format_end = resource_end;
                }
                current += XX_NE_RESOURCE_TYPE_SIZE + names_size;
                if (current > format_end) format_end = current;
            }
        }
    }

    if (parsed->nonresident_name_table_offset != 0U && parsed->nonresident_name_table_offset < available) {
        uint64_t bounded_span = parsed->nonresident_name_table_size;
        uint64_t end;
        if (bounded_span > available - parsed->nonresident_name_table_offset) bounded_span = available - parsed->nonresident_name_table_offset;
        parsed->parsed_nonresident_name_table_size = (uint32_t)bounded_span;
        end = (uint64_t)parsed->nonresident_name_table_offset + bounded_span;
        if (end > format_end) format_end = end;
    }

    if (format_end > available) format_end = available;
    parsed->format.format_size = (int64_t)format_end;
    parsed->format.overlay_offset = format_end < available ? format->base_address + (int64_t)format_end : -1;
    parsed->format.overlay_size = format_end < available ? (int64_t)(available - format_end) : 0;
    parsed->format.number_of_imports = parsed->module_reference_count && parsed->module_reference_table_offset &&
        parsed->imported_name_table_offset && parsed->segment_table_offset ? import_count : 0U;
    parsed->format.number_of_exports = export_count;
    parsed->format.number_of_resources = resource_count;
    return !xx_pd_is_stopped(pd);
}

static void xx_ne_vtable_destroy(Abstractformat *format)
{
    xx_ne_destroy((xx_ne *)format);
}

void xx_ne_init(xx_ne *ne, xx_io_device *device, int64_t base_address)
{
    if (!ne) return;
    xx_mem_zero(ne, sizeof(*ne));
    xx_format_init(&ne->format, device, base_address);
    ne->format.endian = XX_ENDIAN_LITTLE;
    ne->format.file_type = XX_FILE_TYPE_NE;
    ne->format.os = XX_OS_UNKNOWN;
    ne->format.arch = XX_ARCH_X86_16;
    ne->format.format_type = XX_TYPE_CONSOLE_APPLICATION;
    ne->format.is_executable = true;
    xx_format_set_mime_type(&ne->format, "application/x-ne-executable");
    xx_format_set_extension(&ne->format, "exe");
    ne->format.check_is_valid = xx_ne_check_is_valid;
    ne->format.handle_base_info = xx_ne_handle_base_info;
    ne->format.get_format_size = xx_ne_get_format_size;
    ne->format.get_memory_map = xx_ne_get_memory_map;
    ne->format.destroy = xx_ne_vtable_destroy;
}

xx_ne *xx_ne_create(xx_io_device *device, int64_t base_address)
XX_ARCHIVE_CREATE_BODY(xx_ne, ne, xx_ne_init, device, base_address)

void xx_ne_destroy(xx_ne *ne)
{
    if (!ne) return;
    if (ne->segments) xx_mem_free(ne->segments);
    if (ne->entries) xx_mem_free(ne->entries);
    ne->segments = NULL;
    ne->entries = NULL;
    xx_format_cleanup_extra_parameters(&ne->format);
}

void xx_ne_free(xx_ne *ne)
{
    if (!ne) return;
    xx_ne_destroy(ne);
    xx_mem_free(ne);
}

bool xx_ne_check_is_valid(Abstractformat *format, xx_pd_struct *pd)
{
    xx_ne parsed;
    bool result = xx_ne_parse(format, &parsed, pd);
    xx_ne_parsed_cleanup(&parsed);
    return result;
}

bool xx_ne_handle_base_info(Abstractformat *format, xx_pd_struct *pd)
{
    xx_ne parsed;
    xx_ne *ne;
    Abstractformat saved;
    bool parsed_ok;
    if (!format) return false;
    parsed_ok = xx_ne_parse(format, &parsed, pd);
    if (!parsed_ok) {
        xx_ne_parsed_cleanup(&parsed);
        xx_pd_set_error(pd, xx_pd_is_stopped(pd) ? XXFC_ERR_GENERIC : XXFC_ERR_IO,
                        xx_pd_is_stopped(pd) ? "NE reading cancelled" : "Invalid or truncated NE executable");
        if (format) {
            format->is_valid = false;
            format->base_info_handled = false;
            xx_format_invalidate_memory_map(format);
        }
        return false;
    }
    ne = (xx_ne *)format;
    saved = ne->format;
    if (ne->segments) xx_mem_free(ne->segments);
    if (ne->entries) xx_mem_free(ne->entries);
    *ne = parsed;
    ne->format = saved;
    parsed.segments = NULL;
    parsed.entries = NULL;
    ne->format.file_type = XX_FILE_TYPE_NE;
    ne->format.os = xx_ne_os(ne->target_os);
    ne->format.arch = ((ne->flags & XX_NE_FLAG_80386) != 0U || ne->target_os == 4U || ne->target_os == 5U) ? XX_ARCH_X86 : XX_ARCH_X86_16;
    ne->format.format_type = (ne->flags & XX_NE_FLAG_LIBRARY) != 0U ? XX_TYPE_LIBRARY : XX_TYPE_CONSOLE_APPLICATION;
    if (ne->format.format_type == XX_TYPE_LIBRARY) xx_format_set_extension(&ne->format, "dll");
    else xx_format_set_extension(&ne->format, "exe");
    ne->format.format_size = parsed.format.format_size;
    ne->format.overlay_offset = parsed.format.overlay_offset;
    ne->format.overlay_size = parsed.format.overlay_size;
    ne->format.number_of_imports = parsed.format.number_of_imports;
    ne->format.number_of_exports = parsed.format.number_of_exports;
    ne->format.number_of_resources = parsed.format.number_of_resources;
    ne->format.is_valid = true;
    ne->format.base_info_handled = true;
    /* Keep the forgiving header parse: a damaged stream contributes only the
     * records yielded before failure. Reuse cursor validation (including names
     * and payload bounds), with bounded cursor storage and cancellation polls.
     * Preserve the caller diagnostic so table damage does not change header success. */
    {
        xx_pd_struct counts_pd = xx_pd_init();
        xx_pd_struct *scan_pd = pd ? pd : &counts_pd;
        int saved_error = scan_pd->last_error;
        char saved_message[sizeof(scan_pd->error_string)];
        memcpy(saved_message, scan_pd->error_string, sizeof(saved_message));
#if XXFC_ENABLE_STREAM_IMPORT
        ne->format.number_of_imports = xx_ne_get_number_of_imports(format, scan_pd);
#endif
#if XXFC_ENABLE_STREAM_EXPORT
        ne->format.number_of_exports = xx_ne_get_number_of_exports(format, scan_pd);
#endif
#if XXFC_ENABLE_STREAM_RESOURCES
        ne->format.number_of_resources = xx_ne_get_number_of_resources(format, scan_pd);
#endif
        if (xx_pd_is_stopped(scan_pd)) {
            ne->format.number_of_imports = saved.number_of_imports;
            ne->format.number_of_exports = saved.number_of_exports;
            ne->format.number_of_resources = saved.number_of_resources;
            ne->format.base_info_handled = false;
            xx_pd_set_error(pd, XXFC_ERR_GENERIC, "NE reading cancelled");
            xx_format_invalidate_memory_map(&ne->format);
            return false;
        }
        scan_pd->last_error = saved_error;
        memcpy(scan_pd->error_string, saved_message, sizeof(saved_message));
    }
    xx_format_invalidate_memory_map(&ne->format);
    return true;
}

int64_t xx_ne_get_format_size(Abstractformat *format, xx_pd_struct *pd)
{
    return format && (format->base_info_handled || xx_ne_handle_base_info(format, pd)) ? format->format_size : -1;
}

bool xx_ne_get_memory_map(Abstractformat *format, xx_memory_map_mode_t mode, xx_memory_map *output, xx_pd_struct *pd)
{
    xx_ne *ne = (xx_ne *)format;
    int64_t total;
    int64_t binary_size;
    int64_t header_size;
    int64_t first_load = -1;
    uint64_t module;
    uint16_t index;
    if (!format || !output || !format->device || !format->base_info_handled || format->base_address < 0 || xx_pd_is_stopped(pd)) return false;
    if (mode == XX_MEMORY_MAP_MODE_UNKNOWN) mode = XX_MEMORY_MAP_MODE_SEGMENTS;
    if (mode != XX_MEMORY_MAP_MODE_SEGMENTS) return false;
    total = xx_io_total_size(format->device);
    if (total < format->base_address) return false;
    binary_size = total - format->base_address;
    header_size = (int64_t)ne->ne_offset + XX_NE_HEADER_SIZE;
    if (header_size > binary_size) header_size = binary_size;
    module = format->module_address != XX_INVALID_ADDRESS ? format->module_address : 0U;

    output->binary_offset = format->base_address;
    output->binary_size = binary_size;
    output->module_address = module;
    output->is_image = format->is_mapped;
    output->file_type = format->file_type;
    output->format_type = format->format_type;
    output->endian = format->endian;
    output->arch = format->arch;
    output->mode = mode;
    output->entry_point_address = XX_INVALID_ADDRESS;
    output->code_base = -1;
    output->start_load_offset = format->base_address + header_size;

    if (!xx_memory_map_add_part(output, format->base_address, header_size, module, 0x200, XX_FILE_PART_HEADER, 0, "NE header", false)) return false;
    for (index = 0U; index < ne->parsed_segment_count; ++index) {
        const xx_ne_segment *segment = &ne->segments[index];
        uint64_t displacement = (uint64_t)segment->sector_offset << ne->effective_alignment_shift;
        uint64_t address;
        int64_t virtual_size = segment->minimum_allocation ? segment->minimum_allocation : INT64_C(0x10000);
        int64_t offset = -1;
        char name[XX_MEMORY_RECORD_NAME_SIZE];
        if (!xx_ne_add_u64(module, displacement, &address) || address == XX_INVALID_ADDRESS) return false;
        if (segment->file_offset >= 0) {
            if (segment->file_offset > INT64_MAX - format->base_address) return false;
            offset = format->base_address + segment->file_offset;
            if (first_load < 0 || offset < first_load) first_load = offset;
        }
        if (virtual_size < segment->file_size) virtual_size = segment->file_size;
        (void)xx_rt_snprintf(name, sizeof(name), "Segment %u", (unsigned)index + 1U);
        if (!xx_memory_map_add_part(output, offset, segment->file_size, address, virtual_size, XX_FILE_PART_SEGMENT, (int32_t)index + 1, name, false)) return false;
    }
    if (first_load >= 0) output->start_load_offset = first_load;
    {
        uint16_t entry_segment = (uint16_t)(ne->initial_cs_ip >> 16U);
        uint16_t entry_offset = (uint16_t)ne->initial_cs_ip;
        if (entry_segment != 0U && entry_segment <= ne->parsed_segment_count) {
            const xx_ne_segment *segment = &ne->segments[entry_segment - 1U];
            uint64_t displacement = (uint64_t)segment->sector_offset << ne->effective_alignment_shift;
            uint64_t code;
            if (xx_ne_add_u64(module, displacement, &code) && code <= (uint64_t)INT64_MAX) {
                output->code_base = (int64_t)code;
                (void)xx_ne_add_u64(code, entry_offset, &output->entry_point_address);
            }
        }
    }
    if (format->overlay_size > 0 && !xx_memory_map_add_part(output, format->overlay_offset, format->overlay_size, XX_INVALID_ADDRESS, 0, XX_FILE_PART_OVERLAY,
                                                            (int32_t)ne->parsed_segment_count + 1, "Overlay", false))
        return false;
    return !xx_pd_is_stopped(pd) && xx_memory_map_finalize(output);
}

uint16_t xx_ne_get_number_of_segments(const xx_ne *ne)
{
    return ne ? ne->parsed_segment_count : 0U;
}

const xx_ne_segment *xx_ne_get_segment(const xx_ne *ne, uint16_t index)
{
    return ne && ne->segments && index < ne->parsed_segment_count ? &ne->segments[index] : NULL;
}

uint32_t xx_ne_get_number_of_entries(const xx_ne *ne)
{
    return ne ? ne->entry_count : 0U;
}

const xx_ne_entry *xx_ne_get_entry(const xx_ne *ne, uint32_t index)
{
    return ne && ne->entries && index < ne->entry_count ? &ne->entries[index] : NULL;
}

bool xx_ne_get_dos_header(const xx_ne *ne, xx_ne_dos_header *header)
{
    const Abstractformat *format = xx_ne_to_format_const(ne);
    unsigned char bytes[XX_NE_DOS_HEADER_SIZE];
    int64_t absolute;
    unsigned int index;
    if (!header) return false;
    xx_mem_zero(header, sizeof(*header));
    if (!xx_ne_range(format, 0U, XX_NE_DOS_HEADER_SIZE, &absolute) || !xx_io_read_at(format->device, absolute, bytes, sizeof(bytes))) return false;
    header->e_magic = xx_data_get_le16(bytes);
    header->e_cblp = xx_data_get_le16(bytes + 0x02);
    header->e_cp = xx_data_get_le16(bytes + 0x04);
    header->e_crlc = xx_data_get_le16(bytes + 0x06);
    header->e_cparhdr = xx_data_get_le16(bytes + 0x08);
    header->e_minalloc = xx_data_get_le16(bytes + 0x0a);
    header->e_maxalloc = xx_data_get_le16(bytes + 0x0c);
    header->e_ss = xx_data_get_le16(bytes + 0x0e);
    header->e_sp = xx_data_get_le16(bytes + 0x10);
    header->e_csum = xx_data_get_le16(bytes + 0x12);
    header->e_ip = xx_data_get_le16(bytes + 0x14);
    header->e_cs = xx_data_get_le16(bytes + 0x16);
    header->e_lfarlc = xx_data_get_le16(bytes + 0x18);
    header->e_ovno = xx_data_get_le16(bytes + 0x1a);
    for (index = 0U; index < 4U; ++index) header->e_res[index] = xx_data_get_le16(bytes + 0x1c + index * 2U);
    header->e_oemid = xx_data_get_le16(bytes + 0x24);
    header->e_oeminfo = xx_data_get_le16(bytes + 0x26);
    for (index = 0U; index < 10U; ++index) header->e_res2[index] = xx_data_get_le16(bytes + 0x28 + index * 2U);
    header->e_lfanew = xx_data_get_le32(bytes + 0x3c);
    return true;
}

int64_t xx_ne_get_header_offset(const xx_ne *ne)
{
    uint64_t relative;
    int64_t absolute;
    return xx_ne_header_offset(xx_ne_to_format_const(ne), &relative, &absolute) ? (int64_t)relative : -1;
}

bool xx_ne_get_header(const xx_ne *ne, xx_ne_header *header)
{
    const Abstractformat *format = xx_ne_to_format_const(ne);
    unsigned char bytes[XX_NE_HEADER_SIZE];
    uint64_t relative;
    int64_t absolute;
    if (!header) return false;
    xx_mem_zero(header, sizeof(*header));
    if (!xx_ne_header_offset(format, &relative, &absolute) || !xx_io_read_at(format->device, absolute, bytes, sizeof(bytes))) return false;
    header->signature = xx_data_get_le16(bytes);
    header->linker_version = bytes[0x02];
    header->linker_revision = bytes[0x03];
    header->entry_table_offset = xx_data_get_le16(bytes + 0x04);
    header->entry_table_size = xx_data_get_le16(bytes + 0x06);
    header->file_load_crc = xx_data_get_le32(bytes + 0x08);
    header->flags = xx_data_get_le16(bytes + 0x0c);
    header->auto_data_segment = xx_data_get_le16(bytes + 0x0e);
    header->heap_size = xx_data_get_le16(bytes + 0x10);
    header->stack_size = xx_data_get_le16(bytes + 0x12);
    header->initial_cs_ip = xx_data_get_le32(bytes + 0x14);
    header->initial_ss_sp = xx_data_get_le32(bytes + 0x18);
    header->segment_count = xx_data_get_le16(bytes + 0x1c);
    header->module_reference_count = xx_data_get_le16(bytes + 0x1e);
    header->nonresident_name_table_size = xx_data_get_le16(bytes + 0x20);
    header->segment_table_offset = xx_data_get_le16(bytes + 0x22);
    header->resource_table_offset = xx_data_get_le16(bytes + 0x24);
    header->resident_name_table_offset = xx_data_get_le16(bytes + 0x26);
    header->module_reference_table_offset = xx_data_get_le16(bytes + 0x28);
    header->imported_name_table_offset = xx_data_get_le16(bytes + 0x2a);
    header->nonresident_name_table_offset = xx_data_get_le32(bytes + 0x2c);
    header->movable_entry_count = xx_data_get_le16(bytes + 0x30);
    header->alignment_shift = xx_data_get_le16(bytes + 0x32);
    header->resource_segment_count = xx_data_get_le16(bytes + 0x34);
    header->target_os = bytes[0x36];
    header->other_flags = bytes[0x37];
    header->gangload_offset = xx_data_get_le16(bytes + 0x38);
    header->gangload_size = xx_data_get_le16(bytes + 0x3a);
    header->minimum_code_swap_size = xx_data_get_le16(bytes + 0x3c);
    header->expected_windows_version = xx_data_get_le16(bytes + 0x3e);
    return true;
}

/* ------------------------------------------- iterated segment expansion */

/* Walk the stored iteration records of a segment. Every record consumes at
 * least four stored bytes, so the walk ends after at most 16384 records; the
 * logical output is bounded by the minimum allocation (0 = 65536). records
 * and output are optional. */
static xx_ne_expand_status_t xx_ne_iterate(Abstractformat *format, uint16_t segment_number, xx_ne_iteration_record *records, uint32_t capacity,
                                           uint32_t *count, uint8_t *output, uint32_t output_capacity, uint32_t *size, xx_pd_struct *pd)
{
    ne_stream_input input;
    ne_segment_info segment;
    uint8_t *stored;
    uint64_t position = 0U;
    uint32_t logical = 0U, found = 0U, limit;
    xx_ne_expand_status_t status = XX_NE_EXPAND_OK;
    if (count) *count = 0U;
    if (size) *size = 0U;
    if (!format || !ne_stream_input_init(&input, format, pd) || !ne_stream_segment_info(&input, segment_number, &segment, pd) || !segment.stored)
        return XX_NE_EXPAND_ERROR;
    stored = (uint8_t *)xx_mem_alloc((size_t)segment.stored);
    if (!stored) {
        xx_pd_set_error(pd, XXFC_ERR_OUT_OF_MEMORY, "Cannot allocate NE segment buffer");
        return XX_NE_EXPAND_ERROR;
    }
    if (!ne_stream_read(&input, segment.offset, stored, (size_t)segment.stored, pd)) {
        xx_mem_free(stored);
        return XX_NE_EXPAND_ERROR;
    }
    if (!(segment.flags & XX_NE_SEGMENT_ITERATED)) {
        if (output) xx_mem_copy(output, stored, (size_t)(segment.stored < output_capacity ? segment.stored : output_capacity));
        if (size) *size = (uint32_t)segment.stored;
        xx_mem_free(stored);
        return XX_NE_EXPAND_NOT_ITERATED;
    }
    limit = segment.minimum_allocation ? segment.minimum_allocation : UINT32_C(65536);
    while (position + XX_NE_ITERATION_RECORD_SIZE <= segment.stored) {
        uint16_t iterations = xx_data_get_le16(stored + position);
        uint16_t length = xx_data_get_le16(stored + position + 2U);
        uint64_t total = (uint64_t)iterations * length;
        uint32_t produced;
        if ((found & 255U) == 0U && xx_pd_is_stopped(pd)) {
            xx_pd_set_error(pd, XXFC_ERR_GENERIC, "NE segment expansion cancelled");
            xx_mem_free(stored);
            return XX_NE_EXPAND_ERROR;
        }
        if ((uint64_t)length > segment.stored - position - XX_NE_ITERATION_RECORD_SIZE) {
            status = XX_NE_EXPAND_TRUNCATED;
            break;
        }
        produced = total > (uint64_t)(limit - logical) ? limit - logical : (uint32_t)total;
        if (produced < total) status = XX_NE_EXPAND_CLIPPED;
        if (records && found < capacity) {
            xx_ne_iteration_record *record = &records[found];
            record->offset = format->base_address + (int64_t)(segment.offset + position);
            record->count = iterations;
            record->length = length;
            record->data_offset = record->offset + (int64_t)XX_NE_ITERATION_RECORD_SIZE;
            record->logical_offset = logical;
            record->logical_size = produced;
        }
        if (output && length) {
            uint32_t done;
            const uint8_t *pattern = stored + position + XX_NE_ITERATION_RECORD_SIZE;
            for (done = 0U; done < produced && logical + done < output_capacity;) {
                uint32_t chunk = produced - done;
                uint32_t phase = done % length;
                if (chunk > (uint32_t)length - phase) chunk = (uint32_t)length - phase;
                if (chunk > output_capacity - (logical + done)) chunk = output_capacity - (logical + done);
                xx_mem_copy(output + logical + done, pattern + phase, chunk);
                done += chunk;
            }
        }
        logical += produced;
        ++found;
        position += XX_NE_ITERATION_RECORD_SIZE + length;
    }
    if (status == XX_NE_EXPAND_OK && (position != segment.stored || segment.stored < segment.declared_size)) status = XX_NE_EXPAND_TRUNCATED;
    xx_mem_free(stored);
    if (count) *count = found;
    if (size) *size = logical;
    return status;
}

xx_ne_expand_status_t xx_ne_get_iteration_records(Abstractformat *format, uint16_t segment_number, xx_ne_iteration_record *records, uint32_t capacity,
                                                  uint32_t *count, xx_pd_struct *pd)
{
    if (!count || (!records && capacity)) return XX_NE_EXPAND_ERROR;
    return xx_ne_iterate(format, segment_number, records, capacity, count, NULL, 0U, NULL, pd);
}

xx_ne_expand_status_t xx_ne_expand_segment(Abstractformat *format, uint16_t segment_number, uint8_t *buffer, uint32_t capacity, uint32_t *size,
                                           xx_pd_struct *pd)
{
    if (!size || (!buffer && capacity)) return XX_NE_EXPAND_ERROR;
    return xx_ne_iterate(format, segment_number, NULL, 0U, NULL, buffer, capacity, size, pd);
}
