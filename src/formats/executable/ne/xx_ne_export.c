/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */
#include "xx_ne_stream_internal.h"

typedef struct ne_export_stream {
    ne_stream_input input;
    char **names;
    uint64_t position;
    uint64_t end;
    uint32_t ordinal;
    uint8_t bundle_type;
    uint8_t remaining;
    bool done;
} ne_export_stream;

static void ne_export_free_internal(void *opaque)
{
    ne_export_stream *stream = (ne_export_stream *)opaque;
    if (!stream) return;
    if (stream->names) {
        uint32_t i;
        for (i = 0U; i <= UINT16_MAX; ++i) xx_mem_free(stream->names[i]);
        xx_mem_free(stream->names);
    }
    xx_mem_free(stream);
}

static bool ne_export_names(ne_export_stream *stream, uint64_t at, uint64_t end, bool sized, xx_pd_struct *pd)
{
    while (at < end) {
        unsigned char bytes[258];
        uint16_t ordinal;
        unsigned int length;
        if (!ne_stream_read(&stream->input, at, bytes, 1U, pd)) return false;
        length = bytes[0];
        if (!length) return true;
        if ((uint64_t)length + 3U > end - at || !ne_stream_read(&stream->input, at, bytes, length + 3U, pd))
            return ne_stream_fail(pd, "Truncated NE export names");
        ordinal = xx_data_get_le16(bytes + length + 1U);
        if (ordinal && !stream->names[ordinal]) {
            stream->names[ordinal] = (char *)xx_mem_alloc((size_t)length + 1U);
            if (!stream->names[ordinal]) {
                xx_pd_set_error(pd, XXFC_ERR_OUT_OF_MEMORY, "Cannot allocate NE export name");
                return false;
            }
            xx_mem_copy(stream->names[ordinal], bytes + 1U, length);
            stream->names[ordinal][length] = '\0';
        }
        at += length + 3U;
    }
    /* Established linkers omit the final zero from the explicitly declared
     * nonresident size. Exact exhaustion after a complete record is valid. */
    return sized || ne_stream_fail(pd, "Unterminated NE export names");
}

static bool ne_export_next(Abstractformat *format, xx_export_state *state, xx_pd_struct *pd)
{
    ne_export_stream *stream;
    if (!format || !state || state->format != format || !state->internal_state) return false;
    stream = (ne_export_stream *)state->internal_state;
    xx_export_record_cleanup(&state->current_record);
    state->has_record = false;
    if (state->failed || stream->done) return false;
    while (ne_stream_poll(pd)) {
        unsigned char bytes[8];
        uint16_t segment, offset;
        size_t size;
        if (!stream->remaining) {
            if (stream->position >= stream->end || !ne_stream_read(&stream->input, stream->position++, bytes, 1U, pd)) {
                ne_stream_fail(pd, "Unterminated NE entry table");
                break;
            }
            stream->remaining = bytes[0];
            if (!stream->remaining) {
                stream->done = true;
                state->total_records = state->current_index + 1;
                return false;
            }
            if (stream->position >= stream->end || !ne_stream_read(&stream->input, stream->position++, &stream->bundle_type, 1U, pd)) {
                ne_stream_fail(pd, "Truncated NE entry bundle");
                break;
            }
            if (stream->ordinal + stream->remaining > UINT16_MAX) {
                ne_stream_fail(pd, "NE entry ordinal overflow");
                break;
            }
            if (!stream->bundle_type) {
                stream->ordinal += stream->remaining;
                stream->remaining = 0U;
                continue;
            }
        }
        size = stream->bundle_type == 0xffU ? 6U : 3U;
        if (size > stream->end - stream->position || !ne_stream_read(&stream->input, stream->position, bytes, size, pd)) {
            ne_stream_fail(pd, "Truncated NE entry record");
            break;
        }
        stream->position += size;
        --stream->remaining;
        ++stream->ordinal;
        if (!(bytes[0] & 1U)) continue;
        segment = stream->bundle_type == 0xffU ? bytes[3] : stream->bundle_type;
        offset = xx_data_get_le16(bytes + (stream->bundle_type == 0xffU ? 4U : 1U));
        state->current_record.ordinal = stream->ordinal;
        if (stream->bundle_type != 0xfeU) {
            uint64_t physical;
            uint32_t file_size;
            uint16_t sector;
            if (!ne_stream_segment(&stream->input, segment, bytes, pd)) break;
            sector = xx_data_get_le16(bytes);
            file_size = xx_data_get_le16(bytes + 2U);
            if (!file_size) file_size = UINT32_C(65536);
            physical = ((uint64_t)sector << ne_stream_shift(&stream->input)) + offset;
            state->current_record.address = ((uint64_t)segment << 16U) | offset;
            if (sector && !(xx_data_get_le16(bytes + 4U) & 8U) && offset < file_size && ne_stream_range(&stream->input, physical, 1U))
                state->current_record.offset = format->base_address + (int64_t)physical;
        }
        if (stream->names[stream->ordinal]) {
            size_t length = strlen(stream->names[stream->ordinal]) + 1U;
            state->current_record.name = (char *)xx_mem_alloc(length);
            if (!state->current_record.name) {
                xx_pd_set_error(pd, XXFC_ERR_OUT_OF_MEMORY, "Cannot allocate NE export record");
                break;
            }
            xx_mem_copy(state->current_record.name, stream->names[stream->ordinal], length);
        }
        state->has_record = true;
        ++state->current_index;
        return true;
    }
    xx_export_record_cleanup(&state->current_record);
    state->failed = true;
    return false;
}

static xx_export_state *ne_export_create(Abstractformat *format, xx_pd_struct *pd)
{
    xx_export_state *state;
    ne_export_stream *stream;
    uint64_t names, end;
    if (!format) return NULL;
    state = (xx_export_state *)xx_mem_calloc(1U, sizeof(*state));
    stream = (ne_export_stream *)xx_mem_calloc(1U, sizeof(*stream));
    if (!state || !stream) {
        xx_mem_free(state);
        xx_mem_free(stream);
        xx_pd_set_error(pd, XXFC_ERR_OUT_OF_MEMORY, "Cannot allocate NE export cursor");
        return NULL;
    }
    xx_export_state_init(state, format);
    state->internal_state = stream;
    state->free_internal = ne_export_free_internal;
    if (!ne_stream_input_init(&stream->input, format, pd)) goto failed;
    stream->position = ne_stream_table(&stream->input, 4U);
    stream->end = stream->position + ne_stream_word(&stream->input, 6U);
    if (!stream->position || stream->end == stream->position) {
        stream->done = true;
        state->total_records = 0;
        return state;
    }
    if (!ne_stream_range(&stream->input, stream->position, stream->end - stream->position)) {
        ne_stream_fail(pd, "Truncated NE entry table");
        goto failed;
    }
    stream->names = (char **)xx_mem_calloc(UINT32_C(65536), sizeof(*stream->names));
    if (!stream->names) {
        xx_pd_set_error(pd, XXFC_ERR_OUT_OF_MEMORY, "Cannot allocate NE export name index");
        goto failed;
    }
    names = ne_stream_table(&stream->input, 0x26U);
    if (names && !ne_export_names(stream, names, ne_stream_table_end(&stream->input, names), false, pd)) goto failed;
    names = xx_data_get_le32(stream->input.header + 0x2cU);
    end = names + ne_stream_word(&stream->input, 0x20U);
    if (names && end != names) {
        if (!ne_stream_range(&stream->input, names, end - names)) {
            ne_stream_fail(pd, "Truncated NE nonresident names");
            goto failed;
        }
        if (!ne_export_names(stream, names, end, true, pd)) goto failed;
    }
    (void)ne_export_next(format, state, pd);
    return state;
failed:
    state->failed = true;
    return state;
}

static const xx_export_record *ne_export_current(Abstractformat *format, xx_export_state *state)
{
    return state && state->format == format && state->has_record ? &state->current_record : NULL;
}

static void ne_export_free(Abstractformat *format, xx_export_state *state)
{
    (void)format;
    xx_export_state_free(state);
}

uint64_t xx_ne_get_number_of_exports(Abstractformat *format, xx_pd_struct *pd)
{
    xx_export_state *state = ne_export_create(format, pd);
    uint64_t count = 0U;
    if (state) {
        do { if (state->has_record) ++count; } while (ne_export_next(format, state, pd));
        ne_export_free(format, state);
    }
    return count;
}

const StreamExport *xx_ne_get_stream_export(void)
{
    static const StreamExport stream = {xx_ne_get_number_of_exports, ne_export_create, ne_export_current, ne_export_next, ne_export_free};
    return &stream;
}

/* ------------------------------------------------------------ name cursor */

#define NE_NAME_TABLE_LIMIT UINT32_C(65536)

typedef struct ne_name_stream {
    ne_stream_input input;
    uint64_t position;
    uint64_t end;
    uint32_t table;  /* 0 = resident, 1 = non-resident, 2 = done */
    uint32_t index;
    bool started;
} ne_name_stream;

static void ne_name_open_table(ne_name_stream *stream)
{
    stream->index = 0U;
    stream->position = stream->end = 0U;
    if (stream->table == 0U) {
        stream->position = ne_stream_table(&stream->input, 0x26U);
        if (stream->position) stream->end = ne_stream_table_end(&stream->input, stream->position);
    } else if (stream->table == 1U) {
        uint64_t start = xx_data_get_le32(stream->input.header + 0x2cU);
        uint64_t size = ne_stream_word(&stream->input, 0x20U);
        if (start && start < stream->input.size) {
            stream->position = start;
            stream->end = start + (size < stream->input.size - start ? size : stream->input.size - start);
        }
    }
    if (stream->end > stream->input.size) stream->end = stream->input.size;
}

bool xx_ne_name_move_to_next(Abstractformat *format, xx_ne_name_state *state, xx_pd_struct *pd)
{
    ne_name_stream *stream;
    if (!format || !state || state->format != format || !state->internal_state) return false;
    stream = (ne_name_stream *)state->internal_state;
    state->has_record = false;
    if (state->failed) return false;
    while (ne_stream_poll(pd)) {
        unsigned char size;
        unsigned char ordinal[2];
        xx_ne_name *record = &state->current_record;
        if (!stream->started) {
            stream->started = true;
            ne_name_open_table(stream);
        }
        if (stream->table >= 2U) {
            state->total_records = state->current_index + 1;
            return false;
        }
        if (!stream->position || stream->position >= stream->end || stream->index >= NE_NAME_TABLE_LIMIT ||
            !xx_io_read_at(format->device, format->base_address + (int64_t)stream->position, &size, 1U) || !size) {
            ++stream->table;
            ne_name_open_table(stream);
            continue;
        }
        if ((uint64_t)size + 3U > stream->end - stream->position) {
            state->damaged = true;
            ++stream->table;
            ne_name_open_table(stream);
            continue;
        }
        xx_mem_zero(record, sizeof(*record));
        if (!ne_stream_read(&stream->input, stream->position + 1U, record->name, size, pd) ||
            !ne_stream_read(&stream->input, stream->position + 1U + size, ordinal, 2U, pd))
            break;
        record->name[size] = '\0';
        record->length = size;
        record->index = stream->index;
        record->is_resident = stream->table == 0U;
        record->is_module_name = stream->index == 0U;
        record->ordinal = xx_data_get_le16(ordinal);
        record->offset = format->base_address + (int64_t)stream->position;
        stream->position += (uint64_t)size + 3U;
        ++stream->index;
        state->has_record = true;
        ++state->current_index;
        return true;
    }
    state->failed = true;
    return false;
}

xx_ne_name_state *xx_ne_create_names_reading(Abstractformat *format, xx_pd_struct *pd)
{
    xx_ne_name_state *state;
    ne_name_stream *stream;
    if (!format) return NULL;
    state = (xx_ne_name_state *)xx_mem_calloc(1U, sizeof(*state));
    stream = (ne_name_stream *)xx_mem_calloc(1U, sizeof(*stream));
    if (!state || !stream) {
        xx_mem_free(state);
        xx_mem_free(stream);
        xx_pd_set_error(pd, XXFC_ERR_OUT_OF_MEMORY, "Cannot allocate NE name cursor");
        return NULL;
    }
    state->format = format;
    state->internal_state = stream;
    state->current_index = -1;
    if (!ne_stream_input_init(&stream->input, format, pd)) {
        state->failed = true;
        return state;
    }
    (void)xx_ne_name_move_to_next(format, state, pd);
    return state;
}

const xx_ne_name *xx_ne_get_current_name(Abstractformat *format, xx_ne_name_state *state)
{
    return state && state->format == format && state->has_record ? &state->current_record : NULL;
}

void xx_ne_free_names_reading(Abstractformat *format, xx_ne_name_state *state)
{
    (void)format;
    if (!state) return;
    xx_mem_free(state->internal_state);
    xx_mem_free(state);
}

uint64_t xx_ne_get_number_of_names(Abstractformat *format, xx_pd_struct *pd)
{
    xx_ne_name_state *state = xx_ne_create_names_reading(format, pd);
    uint64_t count = 0U;
    if (state) {
        while (state->has_record) {
            ++count;
            (void)xx_ne_name_move_to_next(format, state, pd);
        }
        xx_ne_free_names_reading(format, state);
    }
    return count;
}
