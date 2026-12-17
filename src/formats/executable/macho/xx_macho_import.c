/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */
#include "xx_macho_stream_internal.h"

typedef struct macho_import_entry {
    char *library_name;
    char *name;
    uint64_t address;
    int64_t offset;
} macho_import_entry;

typedef struct macho_import_stream {
    macho_import_entry *entries;
    uint32_t count;
    uint32_t next;
} macho_import_stream;

static void macho_import_free_internal(void *opaque)
{
    macho_import_stream *stream = (macho_import_stream *)opaque;
    uint32_t i;
    if (!stream) return;
    for (i = 0; i < stream->count; ++i) {
        xx_mem_free(stream->entries[i].library_name);
        xx_mem_free(stream->entries[i].name);
    }
    xx_mem_free(stream->entries);
    xx_mem_free(stream);
}

static bool macho_import_is_slot_section(uint32_t type)
{
    return type == XX_MACHO_STREAM_S_NON_LAZY_SYMBOL_POINTERS || type == XX_MACHO_STREAM_S_LAZY_SYMBOL_POINTERS ||
           type == XX_MACHO_STREAM_S_SYMBOL_STUBS || type == XX_MACHO_STREAM_S_LAZY_DYLIB_SYMBOL_POINTERS;
}

/* Map each nlist index that owns a non-lazy/lazy pointer or stub slot to the
 * slot's preferred address and absolute file offset. The first slot wins when a
 * symbol is referenced more than once. A malformed or absent indirect table
 * simply leaves every address unavailable; it never fails the import stream. */
static bool macho_import_build_slots(const macho_stream_input *input, uint64_t **slot_address, int64_t **slot_offset, xx_pd_struct *pd)
{
    uint32_t i;
    uint32_t k;
    uint64_t indirect_bytes;
    uint8_t *indirect = NULL;
    uint64_t *addresses = NULL;
    int64_t *offsets = NULL;
    bool have_slots = false;
    *slot_address = NULL;
    *slot_offset = NULL;
    if (!input->nindirectsyms || !input->nsyms) return true;
    for (i = 0; i < input->section_count; ++i) {
        const macho_stream_section *section = &input->sections[i];
        uint32_t slot_size;
        if (!macho_import_is_slot_section(section->type)) continue;
        slot_size = section->type == XX_MACHO_STREAM_S_SYMBOL_STUBS ? section->reserved2 : (input->is_64 ? 8U : 4U);
        if (slot_size && section->size / slot_size) {
            have_slots = true;
            break;
        }
    }
    if (!have_slots) return true;
    indirect_bytes = (uint64_t)input->nindirectsyms * 4U;
    if (indirect_bytes > XX_MACHO_STREAM_TABLE_LIMIT || !macho_stream_span(input->size, input->indirectsymoff, indirect_bytes)) return true;
    indirect = (uint8_t *)xx_mem_alloc((size_t)indirect_bytes);
    if (!indirect) return macho_stream_fail(pd, "Could not allocate the Mach-O indirect symbol table");
    if (!macho_stream_read(input, input->indirectsymoff, indirect, (size_t)indirect_bytes, pd)) goto failed;
    addresses = (uint64_t *)xx_mem_alloc((size_t)input->nsyms * sizeof(*addresses));
    offsets = (int64_t *)xx_mem_alloc((size_t)input->nsyms * sizeof(*offsets));
    if (!addresses || !offsets) {
        macho_stream_fail(pd, "Could not allocate Mach-O import slots");
        goto failed;
    }
    for (i = 0; i < input->nsyms; ++i) {
        addresses[i] = UINT64_MAX;
        offsets[i] = -1;
    }
    for (i = 0; i < input->section_count; ++i) {
        const macho_stream_section *section = &input->sections[i];
        uint32_t slot_size;
        uint64_t slots;
        if (!macho_import_is_slot_section(section->type)) continue;
        slot_size = section->type == XX_MACHO_STREAM_S_SYMBOL_STUBS ? section->reserved2 : (input->is_64 ? 8U : 4U);
        if (!slot_size) continue;
        slots = section->size / slot_size;
        for (k = 0; k < slots; ++k) {
            uint64_t j = (uint64_t)section->reserved1 + k;
            uint32_t symbol;
            uint64_t delta;
            if (j >= input->nindirectsyms) break;
            symbol = macho_stream_get_u32(indirect + j * 4U, input->big_endian);
            if (symbol & (XX_MACHO_STREAM_INDIRECT_SYMBOL_LOCAL | XX_MACHO_STREAM_INDIRECT_SYMBOL_ABS)) continue;
            if (symbol >= input->nsyms || addresses[symbol] != UINT64_MAX) continue;
            delta = (uint64_t)k * slot_size;
            if (delta <= UINT64_MAX - section->address) addresses[symbol] = section->address + delta;
            if ((uint64_t)section->offset + delta + slot_size <= (uint64_t)input->size) offsets[symbol] = input->base + (int64_t)((uint64_t)section->offset + delta);
        }
    }
    xx_mem_free(indirect);
    *slot_address = addresses;
    *slot_offset = offsets;
    return true;
failed:
    xx_mem_free(indirect);
    xx_mem_free(addresses);
    xx_mem_free(offsets);
    return false;
}

static uint64_t macho_import_count(const macho_stream_input *input)
{
    uint64_t count = 0;
    uint32_t i;
    macho_stream_nlist symbol;
    for (i = 0; i < input->nsyms; ++i) {
        if (macho_stream_read_nlist(input, i, &symbol) && macho_stream_is_import(&symbol)) ++count;
    }
    return count;
}

static bool macho_import_build_entries(const macho_stream_input *input, macho_import_stream *stream, xx_pd_struct *pd)
{
    uint64_t *slot_address = NULL;
    int64_t *slot_offset = NULL;
    uint64_t count;
    uint32_t i;
    uint32_t used = 0;
    bool result = false;
    macho_stream_nlist symbol;
    if (!macho_import_build_slots(input, &slot_address, &slot_offset, pd)) goto finished;
    count = macho_import_count(input);
    if (count > XX_MACHO_STREAM_SYMBOL_LIMIT) {
        macho_stream_fail(pd, "Mach-O import stream exceeds the symbol limit");
        goto finished;
    }
    if (count) {
        stream->entries = (macho_import_entry *)xx_mem_calloc((size_t)count, sizeof(*stream->entries));
        if (!stream->entries) {
            macho_stream_fail(pd, "Could not allocate Mach-O import records");
            goto finished;
        }
    }
    for (i = 0; i < input->nsyms; ++i) {
        macho_import_entry *entry;
        const char *library;
        uint32_t ordinal;
        if (xx_pd_is_stopped(pd)) {
            macho_stream_cancelled(pd);
            goto finished;
        }
        if (!macho_stream_read_nlist(input, i, &symbol) || !macho_stream_is_import(&symbol)) continue;
        entry = &stream->entries[used];
        entry->name = macho_stream_string_buf(input->strtab, input->strtab_size, symbol.strx, pd);
        if (!entry->name) goto finished;
        ordinal = (uint32_t)(symbol.desc >> 8) & 0xffU;
        library = macho_stream_library_name(input, ordinal);
        if (library) {
            entry->library_name = xx_str_dup(library);
            if (!entry->library_name) {
                macho_stream_fail(pd, "Could not allocate a Mach-O import library name");
                goto finished;
            }
        }
        entry->address = slot_address ? slot_address[i] : UINT64_MAX;
        entry->offset = slot_offset ? slot_offset[i] : -1;
        ++used;
    }
    stream->count = used;
    result = true;
finished:
    xx_mem_free(slot_address);
    xx_mem_free(slot_offset);
    return result;
}

bool xx_macho_import_move_to_next(Abstractformat *format, xx_import_state *state, xx_pd_struct *pd)
{
    macho_import_stream *stream;
    const macho_import_entry *entry;
    if (!format || !state || state->format != format || !state->internal_state) return false;
    stream = (macho_import_stream *)state->internal_state;
    xx_import_record_cleanup(&state->current_record);
    state->has_record = false;
    if (stream->next >= stream->count) {
        state->total_records = stream->count;
        return false;
    }
    if (xx_pd_is_stopped(pd)) {
        state->failed = true;
        return macho_stream_cancelled(pd);
    }
    entry = &stream->entries[stream->next];
    state->current_record.name = xx_str_dup(entry->name);
    if (!state->current_record.name) {
        state->failed = true;
        return macho_stream_fail(pd, "Could not allocate a Mach-O import name");
    }
    if (entry->library_name) {
        state->current_record.library_name = xx_str_dup(entry->library_name);
        if (!state->current_record.library_name) {
            state->failed = true;
            return macho_stream_fail(pd, "Could not allocate a Mach-O import library name");
        }
    }
    state->current_record.address = entry->address;
    state->current_record.offset = entry->offset;
    state->current_index = stream->next;
    ++stream->next;
    state->has_record = true;
    return true;
}

xx_import_state *xx_macho_create_imports_reading(Abstractformat *format, xx_pd_struct *pd)
{
    xx_import_state *state;
    macho_import_stream *stream;
    macho_stream_input input;
    if (!format) return NULL;
    if (xx_pd_is_stopped(pd)) {
        macho_stream_cancelled(pd);
        return NULL;
    }
    if (!format->base_info_handled && !xx_format_handle_base_info(format, pd)) return NULL;
    if (!format->is_valid) return NULL;
    state = (xx_import_state *)xx_mem_calloc(1U, sizeof(*state));
    stream = (macho_import_stream *)xx_mem_calloc(1U, sizeof(*stream));
    if (!state || !stream) {
        xx_mem_free(state);
        xx_mem_free(stream);
        macho_stream_fail(pd, "Could not allocate a Mach-O import stream");
        return NULL;
    }
    xx_import_state_init(state, format);
    state->internal_state = stream;
    state->free_internal = macho_import_free_internal;
    if (!macho_stream_input_init(&input, format, pd) || !macho_import_build_entries(&input, stream, pd)) {
        macho_stream_input_cleanup(&input);
        xx_import_state_free(state);
        return NULL;
    }
    macho_stream_input_cleanup(&input);
    state->total_records = stream->count;
    (void)xx_macho_import_move_to_next(format, state, pd);
    if (state->failed) {
        xx_import_state_free(state);
        return NULL;
    }
    return state;
}

const xx_import_record *xx_macho_get_current_import(Abstractformat *format, xx_import_state *state)
{
    return format && state && state->format == format && state->has_record && !state->failed ? &state->current_record : NULL;
}

void xx_macho_free_imports_reading(Abstractformat *format, xx_import_state *state)
{
    (void)format;
    xx_import_state_free(state);
}

uint64_t xx_macho_get_number_of_imports(Abstractformat *format, xx_pd_struct *pd)
{
    macho_stream_input input;
    uint64_t count = 0;
    if (!format || xx_pd_is_stopped(pd)) return 0;
    if (!format->base_info_handled && !xx_format_handle_base_info(format, pd)) return 0;
    if (!format->is_valid) return 0;
    if (macho_stream_input_init(&input, format, pd)) {
        count = macho_import_count(&input);
        macho_stream_input_cleanup(&input);
    }
    return count;
}

const StreamImport *xx_macho_get_stream_import(void)
{
    static const StreamImport stream = {.get_number_of_imports = xx_macho_get_number_of_imports,
                                        .create_imports_reading = xx_macho_create_imports_reading,
                                        .get_current_import = xx_macho_get_current_import,
                                        .import_move_to_next = xx_macho_import_move_to_next,
                                        .free_imports_reading = xx_macho_free_imports_reading};
    return &stream;
}