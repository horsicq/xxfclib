/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */
#include "xx_ne_stream_internal.h"

typedef struct ne_resource_stream {
    ne_stream_input input;
    uint64_t table;
    uint64_t end;
    uint64_t position;
    uint16_t type;
    uint16_t remaining;
    uint16_t shift;
    bool done;
} ne_resource_stream;

static bool ne_resource_id(ne_resource_stream *stream, uint16_t native_id, uint32_t *id, char **name, xx_pd_struct *pd)
{
    if (native_id & UINT16_C(0x8000)) {
        *id = native_id & UINT16_C(0x7fff);
        return true;
    }
    *id = UINT32_MAX;
    *name = ne_stream_string(&stream->input, stream->table + native_id, stream->end, pd);
    if (*name) {
        /* NE has no resource-name codepage tag. Use Windows ANSI (1252),
         * preserving its undefined bytes as C1 scalars, without consulting the
         * host locale. Resource records require UTF-8 rather than ANSI bytes. */
        static const uint16_t high[32] = {
            0x20ac,0x0081,0x201a,0x0192,0x201e,0x2026,0x2020,0x2021,
            0x02c6,0x2030,0x0160,0x2039,0x0152,0x008d,0x017d,0x008f,
            0x0090,0x2018,0x2019,0x201c,0x201d,0x2022,0x2013,0x2014,
            0x02dc,0x2122,0x0161,0x203a,0x0153,0x009d,0x017e,0x0178
        };
        size_t length = strlen(*name), i, used = 0U;
        char *utf8 = (char *)xx_mem_alloc(length * 3U + 1U);
        if (!utf8) {
            xx_pd_set_error(pd, XXFC_ERR_OUT_OF_MEMORY, "Cannot allocate NE resource name");
            return false;
        }
        for (i = 0U; i < length; ++i) {
            uint32_t scalar = (unsigned char)(*name)[i];
            if (scalar >= 0x80U && scalar < 0xa0U) scalar = high[scalar - 0x80U];
            if (scalar < 0x80U) utf8[used++] = (char)scalar;
            else if (scalar < 0x800U) {
                utf8[used++] = (char)(0xc0U | (scalar >> 6U));
                utf8[used++] = (char)(0x80U | (scalar & 0x3fU));
            } else {
                utf8[used++] = (char)(0xe0U | (scalar >> 12U));
                utf8[used++] = (char)(0x80U | ((scalar >> 6U) & 0x3fU));
                utf8[used++] = (char)(0x80U | (scalar & 0x3fU));
            }
        }
        utf8[used] = '\0';
        xx_mem_free(*name);
        *name = utf8;
    }
    return *name != NULL;
}

static bool ne_resource_next(Abstractformat *format, xx_resource_state *state, xx_pd_struct *pd)
{
    ne_resource_stream *stream;
    if (!format || !state || state->format != format || !state->internal_state) return false;
    stream = (ne_resource_stream *)state->internal_state;
    xx_resource_record_cleanup(&state->current_record);
    state->has_record = false;
    if (state->failed || stream->done) return false;
    while (ne_stream_poll(pd)) {
        unsigned char bytes[12];
        uint64_t offset, size;
        if (!stream->remaining) {
            if (stream->position > stream->end || stream->end - stream->position < 2U ||
                !ne_stream_read(&stream->input, stream->position, bytes, 2U, pd)) {
                ne_stream_fail(pd, "Unterminated NE resource types");
                break;
            }
            stream->type = xx_data_get_le16(bytes);
            if (!stream->type) {
                stream->done = true;
                state->total_records = state->current_index + 1;
                return false;
            }
            if (stream->end - stream->position < 8U || !ne_stream_read(&stream->input, stream->position, bytes, 8U, pd)) {
                ne_stream_fail(pd, "Truncated NE resource type");
                break;
            }
            stream->remaining = xx_data_get_le16(bytes + 2U);
            stream->position += 8U;
            if ((uint64_t)stream->remaining * 12U > stream->end - stream->position) {
                ne_stream_fail(pd, "Truncated NE resource names");
                break;
            }
            continue;
        }
        if (!ne_stream_read(&stream->input, stream->position, bytes, sizeof(bytes), pd)) break;
        stream->position += sizeof(bytes);
        --stream->remaining;
        offset = (uint64_t)xx_data_get_le16(bytes) << stream->shift;
        size = (uint64_t)xx_data_get_le16(bytes + 2U) << stream->shift;
        if (!ne_stream_range(&stream->input, offset, size)) {
            ne_stream_fail(pd, "NE resource data outside input");
            break;
        }
        if (!ne_resource_id(stream, stream->type, &state->current_record.type_id, &state->current_record.type_name, pd) ||
            !ne_resource_id(stream, xx_data_get_le16(bytes + 6U), &state->current_record.name_id, &state->current_record.name, pd)) break;
        state->current_record.offset = format->base_address + (int64_t)offset;
        state->current_record.size = (int64_t)size;
        state->current_record.language_id = UINT32_MAX;
        state->has_record = true;
        ++state->current_index;
        return true;
    }
    xx_resource_record_cleanup(&state->current_record);
    state->failed = true;
    return false;
}

static xx_resource_state *ne_resource_create(Abstractformat *format, xx_pd_struct *pd)
{
    xx_resource_state *state;
    ne_resource_stream *stream;
    unsigned char bytes[2];
    if (!format) return NULL;
    state = (xx_resource_state *)xx_mem_calloc(1U, sizeof(*state));
    stream = (ne_resource_stream *)xx_mem_calloc(1U, sizeof(*stream));
    if (!state || !stream) {
        xx_mem_free(state);
        xx_mem_free(stream);
        xx_pd_set_error(pd, XXFC_ERR_OUT_OF_MEMORY, "Cannot allocate NE resource cursor");
        return NULL;
    }
    xx_resource_state_init(state, format);
    state->internal_state = stream;
    state->free_internal = xx_mem_free;
    if (!ne_stream_input_init(&stream->input, format, pd)) goto failed;
    stream->table = ne_stream_table(&stream->input, 0x24U);
    if (!stream->table || stream->table == ne_stream_table(&stream->input, 0x26U)) {
        stream->done = true;
        state->total_records = 0;
        return state;
    }
    stream->end = ne_stream_table_end(&stream->input, stream->table);
    if (stream->table >= stream->end || stream->end - stream->table < 2U ||
        !ne_stream_read(&stream->input, stream->table, bytes, sizeof(bytes), pd)) {
        ne_stream_fail(pd, "Truncated NE resource table");
        goto failed;
    }
    stream->shift = xx_data_get_le16(bytes);
    /* A 16-bit value shifted by at most 47 is representable by int64_t.
     * The subsequent physical range check rejects oversized file references. */
    if (stream->shift > 47U) {
        ne_stream_fail(pd, "Invalid NE resource alignment");
        goto failed;
    }
    stream->position = stream->table + 2U;
    (void)ne_resource_next(format, state, pd);
    return state;
failed:
    state->failed = true;
    return state;
}

static const xx_resource_record *ne_resource_current(Abstractformat *format, xx_resource_state *state)
{
    return state && state->format == format && state->has_record ? &state->current_record : NULL;
}

static void ne_resource_free(Abstractformat *format, xx_resource_state *state)
{
    (void)format;
    xx_resource_state_free(state);
}

uint64_t xx_ne_get_number_of_resources(Abstractformat *format, xx_pd_struct *pd)
{
    xx_resource_state *state = ne_resource_create(format, pd);
    uint64_t count = 0U;
    if (state) {
        do { if (state->has_record) ++count; } while (ne_resource_next(format, state, pd));
        ne_resource_free(format, state);
    }
    return count;
}

const StreamResources *xx_ne_get_stream_resources(void)
{
    static const StreamResources stream = {xx_ne_get_number_of_resources, ne_resource_create, ne_resource_current, ne_resource_next, ne_resource_free};
    return &stream;
}

/* --------------------------------------------------- OS/2 resource cursor */

typedef struct ne_os2_resource_stream {
    ne_stream_input input;
    uint64_t table;
    uint32_t declared;
    uint32_t available;
    uint32_t segment_count;
    uint32_t next;
} ne_os2_resource_stream;

bool xx_ne_os2_resource_move_to_next(Abstractformat *format, xx_ne_os2_resource_state *state, xx_pd_struct *pd)
{
    ne_os2_resource_stream *stream;
    unsigned char bytes[4];
    xx_ne_os2_resource *record;
    if (!format || !state || state->format != format || !state->internal_state) return false;
    stream = (ne_os2_resource_stream *)state->internal_state;
    state->has_record = false;
    if (state->failed) return false;
    if (stream->next >= stream->available) {
        state->total_records = state->current_index + 1;
        return false;
    }
    if (!ne_stream_read(&stream->input, stream->table + (uint64_t)stream->next * 4U, bytes, sizeof(bytes), pd)) {
        state->failed = true;
        return false;
    }
    record = &state->current_record;
    xx_mem_zero(record, sizeof(*record));
    record->index = stream->next;
    record->entry_offset = format->base_address + (int64_t)(stream->table + (uint64_t)stream->next * 4U);
    record->type_id = xx_data_get_le16(bytes);
    record->name_id = xx_data_get_le16(bytes + 2U);
    record->offset = -1;
    /* Resource i is in segment cseg - cres + 1 + i (1-based). */
    if (stream->segment_count >= stream->declared) {
        uint32_t number = stream->segment_count - stream->declared + 1U + stream->next;
        ne_segment_info segment;
        if (ne_stream_segment_info(&stream->input, number, &segment, pd)) {
            record->segment_number = (uint16_t)number;
            record->segment_flags = segment.flags;
            record->minimum_allocation = segment.minimum_allocation;
            if (segment.stored) {
                record->offset = format->base_address + (int64_t)segment.offset;
                record->size = (int64_t)segment.stored;
            }
        } else {
            if (xx_pd_is_stopped(pd)) {
                state->failed = true;
                return false;
            }
            state->damaged = true;
        }
    } else state->damaged = true;
    ++stream->next;
    state->has_record = true;
    ++state->current_index;
    return true;
}

bool xx_ne_has_os2_resources(Abstractformat *format, xx_pd_struct *pd)
{
    ne_stream_input input;
    if (!ne_stream_input_init(&input, format, pd)) return false;
    return input.header[0x36] == 1U && ne_stream_word(&input, 0x34U) != 0U && ne_stream_table(&input, 0x24U) != 0U;
}

xx_ne_os2_resource_state *xx_ne_create_os2_resources_reading(Abstractformat *format, xx_pd_struct *pd)
{
    xx_ne_os2_resource_state *state;
    ne_os2_resource_stream *stream;
    if (!format) return NULL;
    state = (xx_ne_os2_resource_state *)xx_mem_calloc(1U, sizeof(*state));
    stream = (ne_os2_resource_stream *)xx_mem_calloc(1U, sizeof(*stream));
    if (!state || !stream) {
        xx_mem_free(state);
        xx_mem_free(stream);
        xx_pd_set_error(pd, XXFC_ERR_OUT_OF_MEMORY, "Cannot allocate NE OS/2 resource cursor");
        return NULL;
    }
    state->format = format;
    state->internal_state = stream;
    state->current_index = -1;
    if (!ne_stream_input_init(&stream->input, format, pd)) {
        state->failed = true;
        return state;
    }
    stream->table = ne_stream_table(&stream->input, 0x24U);
    stream->declared = ne_stream_word(&stream->input, 0x34U);
    stream->segment_count = ne_stream_word(&stream->input, 0x1cU);
    if (stream->input.header[0x36] == 1U && stream->table && stream->declared) {
        uint64_t end = ne_stream_table_end(&stream->input, stream->table);
        uint64_t fit = stream->table < end ? (end - stream->table) / 4U : 0U;
        stream->available = fit < stream->declared ? (uint32_t)fit : stream->declared;
        state->damaged = stream->available < stream->declared;
    }
    (void)xx_ne_os2_resource_move_to_next(format, state, pd);
    return state;
}

const xx_ne_os2_resource *xx_ne_get_current_os2_resource(Abstractformat *format, xx_ne_os2_resource_state *state)
{
    return state && state->format == format && state->has_record ? &state->current_record : NULL;
}

void xx_ne_free_os2_resources_reading(Abstractformat *format, xx_ne_os2_resource_state *state)
{
    (void)format;
    if (!state) return;
    xx_mem_free(state->internal_state);
    xx_mem_free(state);
}

uint64_t xx_ne_get_number_of_os2_resources(Abstractformat *format, xx_pd_struct *pd)
{
    xx_ne_os2_resource_state *state = xx_ne_create_os2_resources_reading(format, pd);
    uint64_t count = 0U;
    if (state) {
        while (state->has_record) {
            ++count;
            (void)xx_ne_os2_resource_move_to_next(format, state, pd);
        }
        xx_ne_free_os2_resources_reading(format, state);
    }
    return count;
}
