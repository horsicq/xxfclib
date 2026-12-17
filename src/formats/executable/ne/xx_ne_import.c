/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */
#include "xx_ne_stream_internal.h"

typedef struct ne_import_stream {
    ne_stream_input input;
    uint64_t relocations;
    uint64_t segment_offset;
    uint32_t segment_size;
    uint32_t virtual_size;
    uint32_t segment_index;
    uint32_t relocation_index;
    uint32_t relocation_count;
    uint16_t segment_flags;
    bool done;
} ne_import_stream;

static bool ne_import_next(Abstractformat *format, xx_import_state *state, xx_pd_struct *pd)
{
    ne_import_stream *stream;
    if (!format || !state || state->format != format || !state->internal_state) return false;
    stream = (ne_import_stream *)state->internal_state;
    xx_import_record_cleanup(&state->current_record);
    state->has_record = false;
    if (state->failed || stream->done) return false;
    while (ne_stream_poll(pd)) {
        unsigned char bytes[8];
        uint16_t module, target, source;
        uint64_t modules, names, name_end;
        unsigned int kind, width;
        if (stream->relocation_index == stream->relocation_count) {
            uint16_t sector;
            unsigned char count[2];
            if (stream->segment_index == ne_stream_word(&stream->input, 0x1cU)) {
                stream->done = true;
                state->total_records = state->current_index + 1;
                return false;
            }
            ++stream->segment_index;
            if (!ne_stream_segment(&stream->input, stream->segment_index, bytes, pd)) break;
            sector = xx_data_get_le16(bytes);
            stream->segment_flags = xx_data_get_le16(bytes + 4U);
            stream->relocation_count = stream->relocation_index = 0U;
            if (!sector || !(stream->segment_flags & XX_NE_SEGMENT_HAS_RELOCATIONS)) continue;
            stream->segment_offset = (uint64_t)sector << ne_stream_shift(&stream->input);
            stream->segment_size = xx_data_get_le16(bytes + 2U);
            if (!stream->segment_size) stream->segment_size = UINT32_C(65536);
            stream->virtual_size = xx_data_get_le16(bytes + 6U);
            if (!stream->virtual_size) stream->virtual_size = UINT32_C(65536);
            if (stream->virtual_size < stream->segment_size) stream->virtual_size = stream->segment_size;
            stream->relocations = stream->segment_offset + stream->segment_size;
            if (!ne_stream_read(&stream->input, stream->relocations, count, sizeof(count), pd)) break;
            stream->relocation_count = xx_data_get_le16(count);
            stream->relocations += 2U;
            if (!ne_stream_range(&stream->input, stream->relocations, (uint64_t)stream->relocation_count * 8U)) {
                ne_stream_fail(pd, "Truncated NE relocations");
                break;
            }
            continue;
        }
        if (!ne_stream_read(&stream->input, stream->relocations + (uint64_t)stream->relocation_index++ * 8U, bytes, sizeof(bytes), pd)) break;
        kind = bytes[1] & 3U;
        if (kind != 1U && kind != 2U) continue;
        module = xx_data_get_le16(bytes + 4U);
        target = xx_data_get_le16(bytes + 6U);
        source = xx_data_get_le16(bytes + 2U);
        switch (bytes[0] & 0x0fU) {
            case 0U: width = 1U; break;
            case 2U: case 5U: width = 2U; break;
            case 3U: case 13U: width = 4U; break;
            case 11U: width = 6U; break;
            default:
                ne_stream_fail(pd, "Invalid NE import source type");
                goto failed;
        }
        modules = ne_stream_table(&stream->input, 0x28U);
        names = ne_stream_table(&stream->input, 0x2aU);
        name_end = ne_stream_table_end(&stream->input, names);
        if (!module || module > ne_stream_word(&stream->input, 0x1eU)) {
            ne_stream_fail(pd, "Invalid NE import module index");
            break;
        }
        if (source >= stream->virtual_size || width > stream->virtual_size - source) {
            ne_stream_fail(pd, "Invalid NE import source offset");
            break;
        }
        if (!ne_stream_read(&stream->input, modules + ((uint64_t)module - 1U) * 2U, bytes, 2U, pd)) break;
        state->current_record.library_name = ne_stream_string(&stream->input, names + xx_data_get_le16(bytes), name_end, pd);
        if (!state->current_record.library_name) break;
        state->current_record.by_ordinal = kind == 1U;
        if (kind == 1U) state->current_record.ordinal = target;
        else {
            state->current_record.name = ne_stream_string(&stream->input, names + target, name_end, pd);
            if (!state->current_record.name) break;
        }
        /* Chained fixups remain one native import record. Iterated segment
         * bytes have no direct physical use-site offset. */
        state->current_record.offset = (stream->segment_flags & 8U) || source >= stream->segment_size || width > stream->segment_size - source ? -1 :
            format->base_address + (int64_t)(stream->segment_offset + source);
        state->current_record.address = ((uint64_t)stream->segment_index << 16U) | source;
        state->has_record = true;
        ++state->current_index;
        return true;
    }
failed:
    xx_import_record_cleanup(&state->current_record);
    state->failed = true;
    return false;
}

static xx_import_state *ne_import_create(Abstractformat *format, xx_pd_struct *pd)
{
    xx_import_state *state;
    ne_import_stream *stream;
    uint64_t modules;
    uint32_t count;
    if (!format) return NULL;
    state = (xx_import_state *)xx_mem_calloc(1U, sizeof(*state));
    stream = (ne_import_stream *)xx_mem_calloc(1U, sizeof(*stream));
    if (!state || !stream) {
        xx_mem_free(state);
        xx_mem_free(stream);
        xx_pd_set_error(pd, XXFC_ERR_OUT_OF_MEMORY, "Cannot allocate NE import cursor");
        return NULL;
    }
    xx_import_state_init(state, format);
    state->internal_state = stream;
    state->free_internal = xx_mem_free;
    if (!ne_stream_input_init(&stream->input, format, pd)) {
        state->failed = true;
        return state;
    }
    modules = ne_stream_table(&stream->input, 0x28U);
    count = ne_stream_word(&stream->input, 0x1eU);
    if (!modules || !count || !ne_stream_table(&stream->input, 0x2aU) || !ne_stream_table(&stream->input, 0x22U)) {
        stream->done = true;
        state->total_records = 0;
        return state;
    }
    if (modules > stream->input.size || (uint64_t)count * 2U > ne_stream_table_end(&stream->input, modules) - modules) {
        state->failed = true;
        ne_stream_fail(pd, "Truncated NE module references");
        return state;
    }
    (void)ne_import_next(format, state, pd);
    return state;
}

static const xx_import_record *ne_import_current(Abstractformat *format, xx_import_state *state)
{
    return state && state->format == format && state->has_record ? &state->current_record : NULL;
}

static void ne_import_free(Abstractformat *format, xx_import_state *state)
{
    (void)format;
    xx_import_state_free(state);
}

uint64_t xx_ne_get_number_of_imports(Abstractformat *format, xx_pd_struct *pd)
{
    xx_import_state *state = ne_import_create(format, pd);
    uint64_t count = 0U;
    if (state) {
        do { if (state->has_record) ++count; } while (ne_import_next(format, state, pd));
        ne_import_free(format, state);
    }
    return count;
}

const StreamImport *xx_ne_get_stream_import(void)
{
    static const StreamImport stream = {xx_ne_get_number_of_imports, ne_import_create, ne_import_current, ne_import_next, ne_import_free};
    return &stream;
}

/* ------------------------------------------------- module reference cursor */

typedef struct ne_module_stream {
    ne_stream_input input;
    uint64_t table;
    uint64_t names;
    uint64_t names_end;
    uint32_t declared;
    uint32_t available;
    uint32_t next;
} ne_module_stream;

static bool ne_module_fill(ne_module_stream *stream, xx_ne_module_reference *record, xx_pd_struct *pd)
{
    unsigned char word[2];
    uint64_t at = stream->table + (uint64_t)stream->next * 2U;
    xx_mem_zero(record, sizeof(*record));
    if (!ne_stream_read(&stream->input, at, word, sizeof(word), pd)) return false;
    record->index = stream->next + 1U;
    record->offset = stream->input.format->base_address + (int64_t)at;
    record->name_offset = xx_data_get_le16(word);
    record->name_file_offset = -1;
    if (stream->names && ne_stream_name_into(&stream->input, stream->names + record->name_offset, stream->names_end, record->name, &record->name_length)) {
        record->name_valid = true;
        record->name_file_offset = stream->input.format->base_address + (int64_t)(stream->names + record->name_offset);
    }
    return true;
}

bool xx_ne_module_reference_move_to_next(Abstractformat *format, xx_ne_module_reference_state *state, xx_pd_struct *pd)
{
    ne_module_stream *stream;
    if (!format || !state || state->format != format || !state->internal_state) return false;
    stream = (ne_module_stream *)state->internal_state;
    state->has_record = false;
    if (state->failed) return false;
    if (stream->next >= stream->available) {
        state->total_records = state->current_index + 1;
        return false;
    }
    if (!ne_module_fill(stream, &state->current_record, pd)) {
        state->failed = true;
        return false;
    }
    ++stream->next;
    state->has_record = true;
    ++state->current_index;
    return true;
}

xx_ne_module_reference_state *xx_ne_create_module_references_reading(Abstractformat *format, xx_pd_struct *pd)
{
    xx_ne_module_reference_state *state;
    ne_module_stream *stream;
    if (!format) return NULL;
    state = (xx_ne_module_reference_state *)xx_mem_calloc(1U, sizeof(*state));
    stream = (ne_module_stream *)xx_mem_calloc(1U, sizeof(*stream));
    if (!state || !stream) {
        xx_mem_free(state);
        xx_mem_free(stream);
        xx_pd_set_error(pd, XXFC_ERR_OUT_OF_MEMORY, "Cannot allocate NE module reference cursor");
        return NULL;
    }
    state->format = format;
    state->internal_state = stream;
    state->current_index = -1;
    if (!ne_stream_input_init(&stream->input, format, pd)) {
        state->failed = true;
        return state;
    }
    stream->table = ne_stream_table(&stream->input, 0x28U);
    stream->declared = ne_stream_word(&stream->input, 0x1eU);
    stream->names = ne_stream_table(&stream->input, 0x2aU);
    stream->names_end = stream->names ? ne_stream_table_end(&stream->input, stream->names) : 0U;
    if (stream->table && stream->declared) {
        uint64_t fit = stream->table < stream->input.size ? (stream->input.size - stream->table) / 2U : 0U;
        stream->available = fit < stream->declared ? (uint32_t)fit : stream->declared;
        state->damaged = stream->available < stream->declared;
    }
    (void)xx_ne_module_reference_move_to_next(format, state, pd);
    return state;
}

const xx_ne_module_reference *xx_ne_get_current_module_reference(Abstractformat *format, xx_ne_module_reference_state *state)
{
    return state && state->format == format && state->has_record ? &state->current_record : NULL;
}

void xx_ne_free_module_references_reading(Abstractformat *format, xx_ne_module_reference_state *state)
{
    (void)format;
    if (!state) return;
    xx_mem_free(state->internal_state);
    xx_mem_free(state);
}

uint64_t xx_ne_get_number_of_module_references(Abstractformat *format, xx_pd_struct *pd)
{
    xx_ne_module_reference_state *state = xx_ne_create_module_references_reading(format, pd);
    uint64_t count = 0U;
    if (state) {
        while (state->has_record) {
            ++count;
            (void)xx_ne_module_reference_move_to_next(format, state, pd);
        }
        xx_ne_free_module_references_reading(format, state);
    }
    return count;
}

/* ------------------------------------------------------ relocation cursor */

typedef struct ne_relocation_stream {
    ne_stream_input input;
    ne_segment_info segment;
    uint64_t records;      /* position of the first 8-byte record */
    uint64_t modules;
    uint64_t names;
    uint64_t names_end;
    uint32_t module_count;
    uint32_t segment_number;
    uint32_t last_segment;
    uint32_t index;
    uint32_t available;
    bool in_segment;
} ne_relocation_stream;

/* Relocation block of one segment: position of the count word. */
static bool ne_relocation_block(const ne_stream_input *input, const ne_segment_info *segment, uint64_t *at)
{
    if (!(segment->flags & XX_NE_SEGMENT_HAS_RELOCATIONS) || !segment->stored) return false;
    *at = segment->offset + segment->declared_size;
    return ne_stream_range(input, *at, 2U);
}

static void ne_relocation_decode(ne_relocation_stream *stream, const unsigned char bytes[8], xx_ne_relocation *record)
{
    record->segment_number = (uint16_t)stream->segment_number;
    record->index = stream->index;
    record->offset = stream->input.format->base_address + (int64_t)(stream->records + (uint64_t)stream->index * 8U);
    record->source_type = bytes[0];
    record->flags = bytes[1];
    record->target_type = (xx_ne_relocation_target_t)(bytes[1] & 3U);
    record->is_additive = (bytes[1] & 4U) != 0U;
    record->source_offset = xx_data_get_le16(bytes + 2U);
    record->target1 = xx_data_get_le16(bytes + 4U);
    record->target2 = xx_data_get_le16(bytes + 6U);
    record->source_file_offset = -1;
    if (!(stream->segment.flags & XX_NE_SEGMENT_ITERATED) && (uint64_t)record->source_offset < stream->segment.stored)
        record->source_file_offset = stream->input.format->base_address + (int64_t)(stream->segment.offset + record->source_offset);
    switch (record->target_type) {
        case XX_NE_RELOCATION_INTERNAL_REFERENCE:
            record->target_segment = bytes[4];
            record->is_movable_target = bytes[4] == 0xffU;
            record->target_offset = record->target2;
            break;
        case XX_NE_RELOCATION_IMPORT_ORDINAL:
        case XX_NE_RELOCATION_IMPORT_NAME: {
            unsigned char word[2];
            record->module_index = record->target1;
            if (record->module_index && record->module_index <= stream->module_count && stream->modules &&
                ne_stream_range(&stream->input, stream->modules + ((uint64_t)record->module_index - 1U) * 2U, 2U) &&
                xx_io_read_at(stream->input.format->device,
                              stream->input.format->base_address + (int64_t)(stream->modules + ((uint64_t)record->module_index - 1U) * 2U), word, 2U)) {
                record->module_index_valid = true;
                record->module_name_valid = stream->names &&
                    ne_stream_name_into(&stream->input, stream->names + xx_data_get_le16(word), stream->names_end, record->module_name, &record->module_name_length);
            }
            if (record->target_type == XX_NE_RELOCATION_IMPORT_ORDINAL) record->ordinal = record->target2;
            else {
                record->name_offset = record->target2;
                record->name_valid = stream->names &&
                    ne_stream_name_into(&stream->input, stream->names + record->name_offset, stream->names_end, record->name, &record->name_length);
            }
            break;
        }
        default:
            record->os_fixup_type = record->target1;
            break;
    }
}

bool xx_ne_relocation_move_to_next(Abstractformat *format, xx_ne_relocation_state *state, xx_pd_struct *pd)
{
    ne_relocation_stream *stream;
    if (!format || !state || state->format != format || !state->internal_state) return false;
    stream = (ne_relocation_stream *)state->internal_state;
    state->has_record = false;
    if (state->failed) return false;
    while (ne_stream_poll(pd)) {
        unsigned char bytes[8];
        if (!stream->in_segment) {
            uint64_t at;
            uint16_t declared;
            if (stream->segment_number >= stream->last_segment) {
                state->total_records = state->current_index + 1;
                return false;
            }
            ++stream->segment_number;
            stream->index = stream->available = 0U;
            if (!ne_stream_segment_info(&stream->input, stream->segment_number, &stream->segment, pd)) {
                if (xx_pd_is_stopped(pd)) break;
                continue;
            }
            if (!ne_relocation_block(&stream->input, &stream->segment, &at)) continue;
            if (!ne_stream_read(&stream->input, at, bytes, 2U, pd)) break;
            declared = xx_data_get_le16(bytes);
            stream->records = at + 2U;
            stream->available = (uint32_t)((stream->input.size - stream->records) / 8U < declared ? (stream->input.size - stream->records) / 8U : declared);
            if (stream->available < declared) state->damaged = true;
            stream->in_segment = true;
        }
        if (stream->index >= stream->available) {
            stream->in_segment = false;
            continue;
        }
        if (!ne_stream_read(&stream->input, stream->records + (uint64_t)stream->index * 8U, bytes, 8U, pd)) break;
        xx_mem_zero(&state->current_record, sizeof(state->current_record));
        ne_relocation_decode(stream, bytes, &state->current_record);
        ++stream->index;
        state->has_record = true;
        ++state->current_index;
        return true;
    }
    state->failed = true;
    return false;
}

xx_ne_relocation_state *xx_ne_create_relocations_reading(Abstractformat *format, uint16_t segment_number, xx_pd_struct *pd)
{
    xx_ne_relocation_state *state;
    ne_relocation_stream *stream;
    if (!format) return NULL;
    state = (xx_ne_relocation_state *)xx_mem_calloc(1U, sizeof(*state));
    stream = (ne_relocation_stream *)xx_mem_calloc(1U, sizeof(*stream));
    if (!state || !stream) {
        xx_mem_free(state);
        xx_mem_free(stream);
        xx_pd_set_error(pd, XXFC_ERR_OUT_OF_MEMORY, "Cannot allocate NE relocation cursor");
        return NULL;
    }
    state->format = format;
    state->internal_state = stream;
    state->current_index = -1;
    if (!ne_stream_input_init(&stream->input, format, pd)) {
        state->failed = true;
        return state;
    }
    stream->modules = ne_stream_table(&stream->input, 0x28U);
    stream->module_count = ne_stream_word(&stream->input, 0x1eU);
    stream->names = ne_stream_table(&stream->input, 0x2aU);
    stream->names_end = stream->names ? ne_stream_table_end(&stream->input, stream->names) : 0U;
    stream->last_segment = ne_stream_segment_records(&stream->input);
    if (segment_number) {
        if (segment_number <= stream->last_segment) {
            stream->segment_number = segment_number - 1U;
            stream->last_segment = segment_number;
        } else stream->last_segment = 0U;
    }
    (void)xx_ne_relocation_move_to_next(format, state, pd);
    return state;
}

const xx_ne_relocation *xx_ne_get_current_relocation(Abstractformat *format, xx_ne_relocation_state *state)
{
    return state && state->format == format && state->has_record ? &state->current_record : NULL;
}

void xx_ne_free_relocations_reading(Abstractformat *format, xx_ne_relocation_state *state)
{
    (void)format;
    if (!state) return;
    xx_mem_free(state->internal_state);
    xx_mem_free(state);
}

bool xx_ne_get_relocation(Abstractformat *format, uint16_t segment_number, uint32_t index, xx_ne_relocation *record, xx_pd_struct *pd)
{
    xx_ne_relocation_state *state;
    ne_relocation_stream *stream;
    bool found = false;
    if (!format || !record || !segment_number) return false;
    state = xx_ne_create_relocations_reading(format, segment_number, pd);
    if (!state) return false;
    stream = (ne_relocation_stream *)state->internal_state;
    if (state->has_record && stream->in_segment && index < stream->available) {
        if (index) {
            stream->index = index;
            state->current_index = (int64_t)index - 1;
            (void)xx_ne_relocation_move_to_next(format, state, pd);
        }
        if (state->has_record && state->current_record.index == index) {
            xx_mem_copy(record, &state->current_record, sizeof(*record));
            found = true;
        }
    }
    xx_ne_free_relocations_reading(format, state);
    return found;
}

uint64_t xx_ne_get_number_of_relocations(Abstractformat *format, uint16_t segment_number, xx_pd_struct *pd)
{
    xx_ne_relocation_state *state = xx_ne_create_relocations_reading(format, segment_number, pd);
    uint64_t count = 0U;
    if (state) {
        while (state->has_record) {
            ++count;
            (void)xx_ne_relocation_move_to_next(format, state, pd);
        }
        xx_ne_free_relocations_reading(format, state);
    }
    return count;
}

bool xx_ne_get_segment_relocation_table(Abstractformat *format, uint16_t segment_number, int64_t *offset, uint16_t *declared_count, xx_pd_struct *pd)
{
    ne_stream_input input;
    ne_segment_info segment;
    unsigned char bytes[2];
    uint64_t at;
    if (offset) *offset = -1;
    if (declared_count) *declared_count = 0U;
    if (!ne_stream_input_init(&input, format, pd) || !ne_stream_segment_info(&input, segment_number, &segment, pd) ||
        !ne_relocation_block(&input, &segment, &at) || !ne_stream_read(&input, at, bytes, 2U, pd))
        return false;
    if (offset) *offset = format->base_address + (int64_t)at;
    if (declared_count) *declared_count = xx_data_get_le16(bytes);
    return true;
}

xx_ne_chain_status_t xx_ne_get_relocation_chain(Abstractformat *format, const xx_ne_relocation *relocation, uint16_t *offsets, uint32_t capacity,
                                                uint32_t *count, xx_pd_struct *pd)
{
    uint8_t *data = NULL;
    uint8_t *visited;
    uint32_t size = 0U, found = 0U;
    uint32_t site;
    xx_ne_chain_status_t result = XX_NE_CHAIN_END;
    ne_stream_input input;
    ne_segment_info segment;
    if (count) *count = 0U;
    if (!format || !relocation || !count || (!offsets && capacity)) return XX_NE_CHAIN_ERROR;
    if (relocation->is_additive) {
        if (capacity) offsets[0] = relocation->source_offset;
        *count = 1U;
        return capacity || !offsets ? XX_NE_CHAIN_END : XX_NE_CHAIN_CAPACITY;
    }
    /* Plain segments: read each 2-byte link from the file on demand (a chain
     * usually has few sites; reading the whole segment per call made a page
     * per relocation quadratic). Iterated segments: links live in the
     * expanded image, so expand once into a 64 KiB buffer. */
    if (!ne_stream_input_init(&input, format, pd) || !ne_stream_segment_info(&input, relocation->segment_number, &segment, pd) || !segment.stored)
        return XX_NE_CHAIN_ERROR;
    visited = (uint8_t *)xx_mem_calloc(UINT32_C(8192), 1U);
    if (segment.flags & XX_NE_SEGMENT_ITERATED) data = (uint8_t *)xx_mem_alloc(UINT32_C(65536));
    if (!visited || ((segment.flags & XX_NE_SEGMENT_ITERATED) && !data)) {
        xx_mem_free(data);
        xx_mem_free(visited);
        xx_pd_set_error(pd, XXFC_ERR_OUT_OF_MEMORY, "Cannot allocate NE relocation chain buffer");
        return XX_NE_CHAIN_ERROR;
    }
    if (data) {
        if (xx_ne_expand_segment(format, relocation->segment_number, data, UINT32_C(65536), &size, pd) == XX_NE_EXPAND_ERROR) result = XX_NE_CHAIN_ERROR;
    } else size = (uint32_t)segment.stored;
    if (size > UINT32_C(65536)) size = UINT32_C(65536);
    site = relocation->source_offset;
    while (result == XX_NE_CHAIN_END) {
        uint16_t next;
        if (visited[site >> 3U] & (1U << (site & 7U))) {
            result = XX_NE_CHAIN_LOOP;
            break;
        }
        visited[site >> 3U] = (uint8_t)(visited[site >> 3U] | (1U << (site & 7U)));
        if (offsets && found >= capacity) {
            result = XX_NE_CHAIN_CAPACITY;
            break;
        }
        if (offsets) offsets[found] = (uint16_t)site;
        ++found;
        if (site + 2U > size) {
            result = XX_NE_CHAIN_OUTSIDE_DATA;
            break;
        }
        if (data) next = xx_data_get_le16(data + site);
        else {
            unsigned char word[2];
            if (!ne_stream_read(&input, segment.offset + site, word, 2U, pd)) {
                result = XX_NE_CHAIN_ERROR;
                break;
            }
            next = xx_data_get_le16(word);
        }
        if (next == UINT16_C(0xffff)) break;
        if ((found & 1023U) == 0U && xx_pd_is_stopped(pd)) {
            result = XX_NE_CHAIN_ERROR;
            break;
        }
        site = next;
    }
    xx_mem_free(data);
    xx_mem_free(visited);
    *count = found;
    return result;
}
