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
