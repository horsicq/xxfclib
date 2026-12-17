/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */
#include "xx_linear_stream_internal.h"

typedef struct linear_resource_stream {
    linear_input input;
    uint32_t index;
    uint64_t position, end, windows_position, windows_end;
} linear_resource_stream;

static bool linear_resource_init(linear_resource_stream *s, Abstractformat *format, xx_pd_struct *pd)
{
    xx_linear_executable *le;
    if (!linear_input_init(&s->input, format, pd)) return false;
    le = s->input.linear;
    s->position = (uint64_t)le->linear_offset + le->resource_table_offset;
    s->end = linear_table_end(&s->input, s->position);
    if (le->resource_count && (!le->resource_table_offset || s->position > s->end || (uint64_t)le->resource_count * 14U > s->end - s->position))
        return linear_error(pd, "Invalid LE/LX resource table");
    if (le->signature == XX_LE_SIGNATURE && le->windows_resource_size) {
        s->windows_position = le->windows_resource_offset;
        if (!s->windows_position || s->windows_position > s->input.size || le->windows_resource_size > s->input.size - s->windows_position)
            return linear_error(pd, "Invalid VxD resource table");
        s->windows_end = s->windows_position + le->windows_resource_size;
    }
    return true;
}

/* VxD resources use the Windows 16-bit .RES encoding: ANSI ASCIIZ or
 * 0xff + WORD identifiers, WORD flags, DWORD length, then raw bytes. */
static bool linear_resource_id(linear_resource_stream *s, uint32_t *id, char **name, xx_pd_struct *pd)
{
    uint32_t byte;
    uint64_t start = s->windows_position;
    size_t size;
    if (!linear_uint(&s->input, &s->windows_position, s->windows_end, 1, &byte, pd)) return false;
    if (byte == 0xffU) return linear_uint(&s->input, &s->windows_position, s->windows_end, 2, id, pd);
    while (byte) {
        if (s->windows_position - start > 65535U) return linear_error(pd, "VxD resource identifier too long");
        if (!linear_uint(&s->input, &s->windows_position, s->windows_end, 1, &byte, pd)) return false;
    }
    size = (size_t)(s->windows_position - start);
    *id = UINT32_MAX;
    *name = (char *)xx_mem_alloc(size);
    if (!*name) return linear_error(pd, "Cannot allocate VxD resource identifier");
    if (!linear_read(&s->input, start, *name, size, pd)) return false;
    {
        /* Match NE resource names: deterministic Windows ANSI (1252), with
         * undefined C1 bytes preserved as scalars. size is bounded to 65536. */
        static const uint16_t high[32] = {
            0x20ac,0x0081,0x201a,0x0192,0x201e,0x2026,0x2020,0x2021,
            0x02c6,0x2030,0x0160,0x2039,0x0152,0x008d,0x017d,0x008f,
            0x0090,0x2018,0x2019,0x201c,0x201d,0x2022,0x2013,0x2014,
            0x02dc,0x2122,0x0161,0x203a,0x0153,0x009d,0x017e,0x0178
        };
        size_t i, used = 0;
        char *utf8 = (char *)xx_mem_alloc((size - 1U) * 3U + 1U);
        if (!utf8) { xx_pd_set_error(pd, XXFC_ERR_OUT_OF_MEMORY, "Cannot allocate VxD resource name"); return false; }
        for (i = 0; i + 1U < size; ++i) {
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
        utf8[used] = 0;
        xx_mem_free(*name);
        *name = utf8;
    }
    return true;
}

bool xx_linear_resource_next(Abstractformat *format, xx_resource_state *state, xx_pd_struct *pd)
{
    linear_resource_stream *s;
    xx_linear_executable *le;
    xx_resource_record *record;
    uint32_t size, object, displacement, flags;
    uint64_t address;
    if (!state || state->format != format || state->failed) return false;
    s = (linear_resource_stream *)state->internal_state;
    le = s->input.linear;
    record = &state->current_record;
    xx_resource_record_cleanup(record);
    state->has_record = false;
    if (xx_pd_is_stopped(pd)) goto failed;
    if (s->index < le->resource_count) {
        if (!linear_uint(&s->input, &s->position, s->end, 2, &record->type_id, pd) ||
            !linear_uint(&s->input, &s->position, s->end, 2, &record->name_id, pd) ||
            !linear_uint(&s->input, &s->position, s->end, 4, &size, pd) ||
            !linear_uint(&s->input, &s->position, s->end, 2, &object, pd) ||
            !linear_uint(&s->input, &s->position, s->end, 4, &displacement, pd)) goto failed;
        ++s->index;
        record->size = size;
        if (!linear_location(&s->input, object, displacement, size, &record->offset, &address, pd)) goto failed;
    } else if (s->windows_position < s->windows_end) {
        if (!linear_resource_id(s, &record->type_id, &record->type_name, pd) ||
            !linear_resource_id(s, &record->name_id, &record->name, pd) ||
            !linear_uint(&s->input, &s->windows_position, s->windows_end, 2, &flags, pd) ||
            !linear_uint(&s->input, &s->windows_position, s->windows_end, 4, &size, pd)) goto failed;
        if (size > s->windows_end - s->windows_position) { linear_error(pd, "Truncated VxD resource data"); goto failed; }
        record->offset = format->base_address + (int64_t)s->windows_position;
        record->size = size;
        s->windows_position += size;
    } else {
        state->total_records = state->current_index + 1;
        return false;
    }
    ++state->current_index;
    state->has_record = true;
    return true;
failed:
    if (xx_pd_is_stopped(pd)) linear_error(pd, "LE/LX resource cursor cancelled");
    xx_resource_record_cleanup(record);
    state->failed = true;
    return false;
}

xx_resource_state *xx_linear_create_resources(Abstractformat *format, xx_pd_struct *pd)
{
    xx_resource_state *state = (xx_resource_state *)xx_mem_calloc(1, sizeof(*state));
    linear_resource_stream *s = (linear_resource_stream *)xx_mem_calloc(1, sizeof(*s));
    if (!state || !s) { xx_mem_free(state); xx_mem_free(s); linear_error(pd, "Cannot allocate LE/LX resource cursor"); return NULL; }
    xx_resource_state_init(state, format);
    state->internal_state = s;
    state->free_internal = xx_mem_free;
    if (!linear_resource_init(s, format, pd)) state->failed = true;
    else (void)xx_linear_resource_next(format, state, pd);
    return state;
}

const xx_resource_record *xx_linear_current_resource(Abstractformat *format, xx_resource_state *state)
{
    return state && state->format == format && state->has_record && !state->failed ? &state->current_record : NULL;
}

void xx_linear_free_resources(Abstractformat *format, xx_resource_state *state)
{
    (void)format;
    xx_resource_state_free(state);
}

uint64_t xx_linear_get_resource_count_impl(Abstractformat *format, xx_pd_struct *pd, uint16_t signature)
{
    xx_resource_state *state;
    uint64_t count = 0;
    if (!format || ((xx_linear_executable *)format)->expected_signature != signature) return 0;
    state = xx_linear_create_resources(format, pd);
    if (state) {
        while (state->has_record) { ++count; if (!xx_linear_resource_next(format, state, pd)) break; }
        if (!state->failed) {
            if (xx_pd_is_stopped(pd)) xx_pd_set_error(pd, XXFC_ERR_GENERIC, "LE/LX resource count cancelled");
            else format->number_of_resources = count;
        }
        xx_resource_state_free(state);
    }
    return count;
}

uint64_t xx_le_get_number_of_resources(Abstractformat *format, xx_pd_struct *pd)
{
    return xx_linear_get_resource_count_impl(format, pd, XX_LE_SIGNATURE);
}

const StreamResources *xx_le_get_stream_resources(void)
{
    static const StreamResources stream = {xx_le_get_number_of_resources, xx_linear_create_resources, xx_linear_current_resource, xx_linear_resource_next, xx_linear_free_resources};
    return &stream;
}
