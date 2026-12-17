/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */
#ifndef XX_MACHO_STREAM_INTERNAL_H
#define XX_MACHO_STREAM_INTERNAL_H

#include "xxfclib/formats/executable/macho/xx_macho.h"
#include "xxfclib/data/xx_data.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/strings/xx_string.h"
#include "xxfclib/rt/xx_rt.h"
#include <limits.h>

#define XX_MACHO_STREAM_SYMBOL_LIMIT UINT32_C(1048576)
#define XX_MACHO_STREAM_STRING_LIMIT UINT32_C(65536)
#define XX_MACHO_STREAM_TABLE_LIMIT UINT32_C(64 * 1024 * 1024)
#define XX_MACHO_STREAM_MAX_DYLIBS UINT32_C(65536)
#define XX_MACHO_STREAM_MAX_SECTIONS UINT32_C(65536)

/* n_type bits (mach-o/nlist.h). */
#define XX_MACHO_STREAM_N_STAB UINT8_C(0xe0)
#define XX_MACHO_STREAM_N_PEXT UINT8_C(0x10)
#define XX_MACHO_STREAM_N_TYPE UINT8_C(0x0e)
#define XX_MACHO_STREAM_N_EXT UINT8_C(0x01)
#define XX_MACHO_STREAM_N_UNDF UINT8_C(0x00)
#define XX_MACHO_STREAM_N_ABS UINT8_C(0x02)
#define XX_MACHO_STREAM_N_SECT UINT8_C(0x0e)
#define XX_MACHO_STREAM_N_PBUD UINT8_C(0x0c)
#define XX_MACHO_STREAM_N_INDR UINT8_C(0x0a)

/* Section types that carry one indirect-symbol slot per pointer/stub. */
#define XX_MACHO_STREAM_S_NON_LAZY_SYMBOL_POINTERS UINT32_C(0x6)
#define XX_MACHO_STREAM_S_LAZY_SYMBOL_POINTERS UINT32_C(0x7)
#define XX_MACHO_STREAM_S_SYMBOL_STUBS UINT32_C(0x8)
#define XX_MACHO_STREAM_S_LAZY_DYLIB_SYMBOL_POINTERS UINT32_C(0x10)
#define XX_MACHO_STREAM_SECTION_TYPE UINT32_C(0x000000ff)

/* Indirect-symbol table sentinels (mach-o/loader.h). */
#define XX_MACHO_STREAM_INDIRECT_SYMBOL_LOCAL UINT32_C(0x80000000)
#define XX_MACHO_STREAM_INDIRECT_SYMBOL_ABS UINT32_C(0x40000000)

/* Two-level namespace library ordinals (mach-o/loader.h). */
#define XX_MACHO_STREAM_SELF_LIBRARY_ORDINAL UINT32_C(0x0)
#define XX_MACHO_STREAM_DYNAMIC_LOOKUP_ORDINAL UINT32_C(0xfe)
#define XX_MACHO_STREAM_EXECUTABLE_ORDINAL UINT32_C(0xff)

typedef struct macho_stream_segment {
    uint64_t virtual_address;
    uint64_t virtual_size;
    uint64_t file_offset;
    uint64_t file_size;
} macho_stream_segment;

typedef struct macho_stream_section {
    uint64_t address;
    uint64_t size;
    uint32_t offset;
    uint32_t type;
    uint32_t reserved1;
    uint32_t reserved2;
} macho_stream_section;

typedef struct macho_stream_nlist {
    uint32_t strx;
    uint8_t type;
    uint8_t sect;
    uint16_t desc;
    uint64_t value;
} macho_stream_nlist;

/* A bounded snapshot of the load commands and the symbol/string tables. Every
 * read goes through xx_io_read_at, which preserves the device position, so a
 * cursor never disturbs the caller's I/O cursor. */
typedef struct macho_stream_input {
    xx_io_device *device;
    int64_t base;
    int64_t size;
    bool is_64;
    bool big_endian;
    uint32_t nlist_size;
    bool has_symtab;
    bool symtab_ok;
    uint32_t symoff;
    uint32_t nsyms;
    uint32_t stroff;
    uint32_t strsize;
    uint8_t *symtab;
    uint64_t symtab_size;
    uint8_t *strtab;
    uint64_t strtab_size;
    uint32_t indirectsymoff;
    uint32_t nindirectsyms;
    char **dylibs;
    uint32_t dylib_count;
    char *id_dylib;
    bool has_trie;
    uint32_t trie_offset;
    uint32_t trie_size;
    macho_stream_segment *segments;
    uint32_t segment_count;
    macho_stream_section *sections;
    uint32_t section_count;
    uint64_t image_base;
    bool has_image_base;
} macho_stream_input;

static inline bool macho_stream_fail(xx_pd_struct *pd, const char *message)
{
    xx_pd_set_error(pd, XXFC_ERR_IO, message);
    return false;
}

static inline bool macho_stream_cancelled(xx_pd_struct *pd)
{
    xx_pd_set_error(pd, XXFC_ERR_GENERIC, "Mach-O symbol stream cancelled");
    return false;
}

static inline uint16_t macho_stream_get_u16(const uint8_t *p, bool big_endian)
{
    if (big_endian) return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
    return (uint16_t)(((uint16_t)p[1] << 8) | p[0]);
}

static inline uint32_t macho_stream_get_u32(const uint8_t *p, bool big_endian)
{
    if (big_endian) return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
    return ((uint32_t)p[3] << 24) | ((uint32_t)p[2] << 16) | ((uint32_t)p[1] << 8) | (uint32_t)p[0];
}

static inline uint64_t macho_stream_get_u64(const uint8_t *p, bool big_endian)
{
    if (big_endian) return ((uint64_t)macho_stream_get_u32(p, true) << 32) | macho_stream_get_u32(p + 4, true);
    return ((uint64_t)macho_stream_get_u32(p + 4, false) << 32) | macho_stream_get_u32(p, false);
}

static inline bool macho_stream_span(int64_t size, uint64_t offset, uint64_t length)
{
    return size >= 0 && offset <= (uint64_t)size && length <= (uint64_t)size - offset;
}

static inline bool macho_stream_read(const macho_stream_input *input, uint64_t relative, void *buffer, size_t length, xx_pd_struct *pd)
{
    if (xx_pd_is_stopped(pd)) return false;
    if (!macho_stream_span(input->size, relative, length)) return macho_stream_fail(pd, "Mach-O table outside the input");
    if (length && !xx_io_read_at(input->device, input->base + (int64_t)relative, buffer, length)) return macho_stream_fail(pd, "Could not read a Mach-O table");
    return true;
}

/* A NUL-terminated string inside a bounded buffer. The terminator must lie
 * within the buffer and within the name limit; a partial name is never used. */
static inline char *macho_stream_string_buf(const uint8_t *buffer, uint64_t size, uint64_t offset, xx_pd_struct *pd)
{
    uint64_t maximum;
    uint64_t length = 0;
    char *result;
    if (offset >= size) {
        macho_stream_fail(pd, "Invalid Mach-O string offset");
        return NULL;
    }
    maximum = size - offset;
    if (maximum > XX_MACHO_STREAM_STRING_LIMIT) maximum = XX_MACHO_STREAM_STRING_LIMIT;
    while (length < maximum && buffer[offset + length]) ++length;
    if (length >= maximum) {
        macho_stream_fail(pd, "Invalid or unterminated Mach-O string");
        return NULL;
    }
    result = xx_str_create_len((size_t)length);
    if (!result) {
        xx_pd_set_error(pd, XXFC_ERR_OUT_OF_MEMORY, "Could not allocate a Mach-O string");
        return NULL;
    }
    if (length) xx_rt_memcpy(result, buffer + offset, (size_t)length);
    return result;
}

static inline void macho_stream_input_cleanup(macho_stream_input *input)
{
    uint32_t i;
    if (!input) return;
    for (i = 0; i < input->dylib_count; ++i) xx_mem_free(input->dylibs[i]);
    xx_mem_free(input->dylibs);
    xx_mem_free(input->id_dylib);
    xx_mem_free(input->symtab);
    xx_mem_free(input->strtab);
    xx_mem_free(input->segments);
    xx_mem_free(input->sections);
    xx_mem_zero(input, sizeof(*input));
}

static inline bool macho_stream_add_dylib(macho_stream_input *input, char *name, xx_pd_struct *pd)
{
    char **grown;
    if (input->dylib_count >= XX_MACHO_STREAM_MAX_DYLIBS) {
        xx_mem_free(name);
        return macho_stream_fail(pd, "Too many Mach-O dylib commands");
    }
    grown = (char **)xx_mem_realloc(input->dylibs, (size_t)(input->dylib_count + 1U) * sizeof(*grown));
    if (!grown) {
        xx_mem_free(name);
        xx_pd_set_error(pd, XXFC_ERR_OUT_OF_MEMORY, "Could not allocate Mach-O dylib names");
        return false;
    }
    input->dylibs = grown;
    input->dylibs[input->dylib_count++] = name;
    return true;
}

static inline bool macho_stream_add_section(macho_stream_input *input, const macho_stream_section *section, xx_pd_struct *pd)
{
    macho_stream_section *grown;
    if (input->section_count >= XX_MACHO_STREAM_MAX_SECTIONS) return true;
    grown = (macho_stream_section *)xx_mem_realloc(input->sections, (size_t)(input->section_count + 1U) * sizeof(*grown));
    if (!grown) return macho_stream_fail(pd, "Could not allocate Mach-O sections");
    input->sections = grown;
    input->sections[input->section_count++] = *section;
    return true;
}

static inline bool macho_stream_add_segment(macho_stream_input *input, const macho_stream_segment *segment, xx_pd_struct *pd)
{
    macho_stream_segment *grown = (macho_stream_segment *)xx_mem_realloc(input->segments, (size_t)(input->segment_count + 1U) * sizeof(*grown));
    if (!grown) return macho_stream_fail(pd, "Could not allocate Mach-O segments");
    input->segments = grown;
    input->segments[input->segment_count++] = *segment;
    if (!input->has_image_base && segment->file_offset == 0 && segment->file_size > 0) {
        input->image_base = segment->virtual_address;
        input->has_image_base = true;
    }
    return true;
}

/* Parse one dylib_command name (LC_LOAD_DYLIB / WEAK / REEXPORT / LAZY /
 * UPWARD / ID_DYLIB). The name offset is relative to the command start. */
static inline bool macho_stream_dylib_name(macho_stream_input *input, const uint8_t *command, uint32_t command_size, bool is_id, xx_pd_struct *pd)
{
    uint32_t name_offset;
    char *name;
    if (command_size < 24) return macho_stream_fail(pd, "Short Mach-O dylib command");
    name_offset = macho_stream_get_u32(command + 8, input->big_endian);
    if (name_offset < 24 || name_offset >= command_size) return macho_stream_fail(pd, "Invalid Mach-O dylib name offset");
    name = macho_stream_string_buf(command, command_size, name_offset, pd);
    if (!name) return false;
    if (is_id) {
        if (!input->id_dylib) input->id_dylib = name;
        else xx_mem_free(name);
        return true;
    }
    return macho_stream_add_dylib(input, name, pd);
}

static inline bool macho_stream_parse_segment_command(macho_stream_input *input, const uint8_t *command, uint32_t command_size, xx_pd_struct *pd)
{
    macho_stream_segment segment;
    uint32_t section_count;
    uint32_t section_size;
    uint32_t header_size;
    uint32_t i;
    bool wide = input->is_64;
    header_size = wide ? 72U : 56U;
    section_size = wide ? 80U : 68U;
    if (command_size < header_size) return macho_stream_fail(pd, "Short Mach-O segment command");
    xx_mem_zero(&segment, sizeof(segment));
    if (wide) {
        segment.virtual_address = macho_stream_get_u64(command + 24, input->big_endian);
        segment.virtual_size = macho_stream_get_u64(command + 32, input->big_endian);
        segment.file_offset = macho_stream_get_u64(command + 40, input->big_endian);
        segment.file_size = macho_stream_get_u64(command + 48, input->big_endian);
        section_count = macho_stream_get_u32(command + 64, input->big_endian);
    } else {
        segment.virtual_address = macho_stream_get_u32(command + 24, input->big_endian);
        segment.virtual_size = macho_stream_get_u32(command + 28, input->big_endian);
        segment.file_offset = macho_stream_get_u32(command + 32, input->big_endian);
        segment.file_size = macho_stream_get_u32(command + 36, input->big_endian);
        section_count = macho_stream_get_u32(command + 48, input->big_endian);
    }
    if ((uint64_t)section_count > (command_size - header_size) / section_size) return macho_stream_fail(pd, "Invalid Mach-O section count");
    if (!macho_stream_add_segment(input, &segment, pd)) return false;
    for (i = 0; i < section_count; ++i) {
        const uint8_t *p = command + header_size + (uint64_t)i * section_size;
        macho_stream_section section;
        xx_mem_zero(&section, sizeof(section));
        if (wide) {
            section.address = macho_stream_get_u64(p + 32, input->big_endian);
            section.size = macho_stream_get_u64(p + 40, input->big_endian);
            section.offset = macho_stream_get_u32(p + 48, input->big_endian);
            section.type = macho_stream_get_u32(p + 64, input->big_endian) & XX_MACHO_STREAM_SECTION_TYPE;
            section.reserved1 = macho_stream_get_u32(p + 68, input->big_endian);
            section.reserved2 = macho_stream_get_u32(p + 72, input->big_endian);
        } else {
            section.address = macho_stream_get_u32(p + 32, input->big_endian);
            section.size = macho_stream_get_u32(p + 36, input->big_endian);
            section.offset = macho_stream_get_u32(p + 40, input->big_endian);
            section.type = macho_stream_get_u32(p + 56, input->big_endian) & XX_MACHO_STREAM_SECTION_TYPE;
            section.reserved1 = macho_stream_get_u32(p + 60, input->big_endian);
            section.reserved2 = macho_stream_get_u32(p + 64, input->big_endian);
        }
        if (!macho_stream_add_section(input, &section, pd)) return false;
    }
    return true;
}

/* Read the load commands and the symbol/string tables into bounded buffers.
 * A missing LC_SYMTAB is not an error (empty cursors); a present but malformed
 * one is. Returns false with a pd error on a hard failure. */
static inline bool macho_stream_input_init(macho_stream_input *input, Abstractformat *format, xx_pd_struct *pd)
{
    const xx_macho *macho = (const xx_macho *)format;
    int64_t total;
    uint32_t header_size;
    uint32_t commands_size;
    uint8_t *commands;
    uint64_t position;
    uint32_t index;
    bool result = false;
    xx_mem_zero(input, sizeof(*input));
    if (!format || !format->device || format->base_address < 0) return macho_stream_fail(pd, "Invalid Mach-O stream input");
    if (xx_pd_is_stopped(pd)) return macho_stream_cancelled(pd);
    total = xx_io_total_size(format->device);
    if (total < format->base_address) return macho_stream_fail(pd, "Invalid Mach-O device size");
    input->device = format->device;
    input->base = format->base_address;
    input->size = total - format->base_address;
    input->is_64 = macho->is_64;
    input->big_endian = format->endian == XX_ENDIAN_BIG;
    input->nlist_size = input->is_64 ? 16U : 12U;
    header_size = input->is_64 ? 32U : 28U;
    commands_size = macho->commands_size;
    if (commands_size > XX_MACHO_STREAM_TABLE_LIMIT) return macho_stream_fail(pd, "Mach-O load commands too large");
    if (!macho_stream_span(input->size, header_size, commands_size)) return macho_stream_fail(pd, "Mach-O load commands outside the input");
    commands = (uint8_t *)xx_mem_alloc(commands_size ? commands_size : 1U);
    if (!commands) return macho_stream_fail(pd, "Could not allocate Mach-O load commands");
    if (commands_size && !macho_stream_read(input, header_size, commands, commands_size, pd)) goto finished;
    position = 0;
    for (index = 0; index < macho->command_count; ++index) {
        uint32_t command;
        uint32_t command_size;
        const uint8_t *p;
        if (xx_pd_is_stopped(pd)) {
            macho_stream_cancelled(pd);
            goto finished;
        }
        if (commands_size - position < 8) break;
        p = commands + position;
        command = macho_stream_get_u32(p, input->big_endian);
        command_size = macho_stream_get_u32(p + 4, input->big_endian);
        if (command_size < 8 || command_size > commands_size - position) break;
        switch (command) {
            case XX_MACHO_LOAD_SYMTAB:
                if (command_size >= 24 && !input->has_symtab) {
                    input->has_symtab = true;
                    input->symoff = macho_stream_get_u32(p + 8, input->big_endian);
                    input->nsyms = macho_stream_get_u32(p + 12, input->big_endian);
                    input->stroff = macho_stream_get_u32(p + 16, input->big_endian);
                    input->strsize = macho_stream_get_u32(p + 20, input->big_endian);
                }
                break;
            case XX_MACHO_LOAD_DYSYMTAB:
                if (command_size >= 80) {
                    input->indirectsymoff = macho_stream_get_u32(p + 56, input->big_endian);
                    input->nindirectsyms = macho_stream_get_u32(p + 60, input->big_endian);
                }
                break;
            case XX_MACHO_LOAD_DYLIB:
            case XX_MACHO_LOAD_WEAK_DYLIB:
            case XX_MACHO_LOAD_REEXPORT_DYLIB:
            case XX_MACHO_LOAD_LAZY_DYLIB:
            case XX_MACHO_LOAD_UPWARD_DYLIB:
                if (!macho_stream_dylib_name(input, p, command_size, false, pd)) goto finished;
                break;
            case XX_MACHO_LOAD_ID_DYLIB:
                if (!macho_stream_dylib_name(input, p, command_size, true, pd)) goto finished;
                break;
            case XX_MACHO_LOAD_DYLD_INFO:
            case XX_MACHO_LOAD_DYLD_INFO_ONLY:
                if (command_size >= 48 && !input->has_trie) {
                    uint32_t export_size = macho_stream_get_u32(p + 44, input->big_endian);
                    if (export_size) {
                        input->has_trie = true;
                        input->trie_offset = macho_stream_get_u32(p + 40, input->big_endian);
                        input->trie_size = export_size;
                    }
                }
                break;
            case XX_MACHO_LOAD_DYLD_EXPORTS_TRIE:
                if (command_size >= 16) {
                    uint32_t export_size = macho_stream_get_u32(p + 12, input->big_endian);
                    if (export_size) {
                        input->has_trie = true;
                        input->trie_offset = macho_stream_get_u32(p + 8, input->big_endian);
                        input->trie_size = export_size;
                    }
                }
                break;
            case XX_MACHO_LOAD_SEGMENT:
            case XX_MACHO_LOAD_SEGMENT_64:
                if ((command == XX_MACHO_LOAD_SEGMENT_64) == input->is_64) {
                    if (!macho_stream_parse_segment_command(input, p, command_size, pd)) goto finished;
                }
                break;
            default: break;
        }
        position += command_size;
    }
    if (input->has_symtab) {
        uint64_t symtab_bytes = (uint64_t)input->nsyms * input->nlist_size;
        input->symtab_ok = input->nsyms <= XX_MACHO_STREAM_SYMBOL_LIMIT && symtab_bytes <= XX_MACHO_STREAM_TABLE_LIMIT &&
                           input->strsize <= XX_MACHO_STREAM_TABLE_LIMIT && macho_stream_span(input->size, input->symoff, symtab_bytes) &&
                           macho_stream_span(input->size, input->stroff, input->strsize) && (input->nsyms == 0 || input->strsize > 0);
        if (!input->symtab_ok) {
            macho_stream_fail(pd, "Mach-O symbol table outside the input");
            goto finished;
        }
        if (symtab_bytes) {
            input->symtab = (uint8_t *)xx_mem_alloc((size_t)symtab_bytes);
            if (!input->symtab || !macho_stream_read(input, input->symoff, input->symtab, (size_t)symtab_bytes, pd)) goto finished;
            input->symtab_size = symtab_bytes;
        }
        if (input->strsize) {
            input->strtab = (uint8_t *)xx_mem_alloc(input->strsize);
            if (!input->strtab || !macho_stream_read(input, input->stroff, input->strtab, input->strsize, pd)) goto finished;
            input->strtab_size = input->strsize;
        }
    }
    if (input->has_trie && !macho_stream_span(input->size, input->trie_offset, input->trie_size)) {
        macho_stream_fail(pd, "Mach-O export trie outside the input");
        goto finished;
    }
    result = true;
finished:
    xx_mem_free(commands);
    if (!result) macho_stream_input_cleanup(input);
    return result;
}

static inline bool macho_stream_read_nlist(const macho_stream_input *input, uint32_t index, macho_stream_nlist *out)
{
    uint64_t offset = (uint64_t)index * input->nlist_size;
    const uint8_t *p;
    if (offset + input->nlist_size > input->symtab_size) return false;
    p = input->symtab + offset;
    out->strx = macho_stream_get_u32(p, input->big_endian);
    out->type = p[4];
    out->sect = p[5];
    out->desc = macho_stream_get_u16(p + 6, input->big_endian);
    out->value = input->is_64 ? macho_stream_get_u64(p + 8, input->big_endian) : macho_stream_get_u32(p + 8, input->big_endian);
    return true;
}

static inline bool macho_stream_is_import(const macho_stream_nlist *symbol)
{
    return (symbol->type & XX_MACHO_STREAM_N_STAB) == 0 && (symbol->type & XX_MACHO_STREAM_N_TYPE) == XX_MACHO_STREAM_N_UNDF &&
           (symbol->type & XX_MACHO_STREAM_N_EXT) != 0;
}

static inline bool macho_stream_is_export(const macho_stream_nlist *symbol)
{
    uint8_t kind = symbol->type & XX_MACHO_STREAM_N_TYPE;
    return (symbol->type & XX_MACHO_STREAM_N_STAB) == 0 && (symbol->type & XX_MACHO_STREAM_N_PEXT) == 0 && (symbol->type & XX_MACHO_STREAM_N_EXT) != 0 &&
           kind != XX_MACHO_STREAM_N_UNDF && kind != XX_MACHO_STREAM_N_PBUD;
}

/* Absolute device offset of a preferred VM address inside a file-backed segment. */
static inline int64_t macho_stream_address_offset(const macho_stream_input *input, uint64_t address)
{
    uint32_t i;
    for (i = 0; i < input->segment_count; ++i) {
        const macho_stream_segment *segment = &input->segments[i];
        uint64_t delta;
        if (address < segment->virtual_address) continue;
        delta = address - segment->virtual_address;
        if (delta >= segment->file_size) continue;
        if (segment->file_offset + delta > (uint64_t)input->size) continue;
        return input->base + (int64_t)(segment->file_offset + delta);
    }
    return -1;
}

/* Resolve a two-level library ordinal to a borrowed dylib name. */
static inline const char *macho_stream_library_name(const macho_stream_input *input, uint32_t ordinal)
{
    if (ordinal >= 1 && ordinal <= input->dylib_count) return input->dylibs[ordinal - 1U];
    if (ordinal == XX_MACHO_STREAM_SELF_LIBRARY_ORDINAL) return input->id_dylib;
    return NULL;
}

#endif