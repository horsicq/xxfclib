/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */
#include "xx_linear_stream_internal.h"
#include "xxfclib/rt/xx_rt.h"

typedef struct linear_export_stream {
    linear_input input;
    char **names;
    uint64_t *module_offsets;
    uint64_t module_position, module_end;
    uint32_t modules_cached, module_capacity;
    uint64_t position, end;
    uint32_t ordinal, left, type, object;
    bool done;
} linear_export_stream;

static void linear_export_free(void *ptr)
{
    linear_export_stream *s = (linear_export_stream *)ptr;
    uint32_t i;
    if (!s) return;
    if (s->names) for (i = 0; i < 65536U; ++i) xx_mem_free(s->names[i]);
    xx_mem_free(s->module_offsets);
    xx_mem_free(s->names);
    xx_mem_free(s);
}

static bool linear_export_names(linear_export_stream *s, uint64_t at, uint64_t end, xx_pd_struct *pd)
{
    while (at < end) {
        uint32_t length, ordinal;
        char *name;
        uint64_t start = at;
        if (!linear_uint(&s->input, &at, end, 1, &length, pd)) return false;
        if (!length) return true;
        name = linear_string(&s->input, &start, end, pd);
        if (!name) return false;
        at = start;
        if (!linear_uint(&s->input, &at, end, 2, &ordinal, pd)) { xx_mem_free(name); return false; }
        if (ordinal && !s->names[ordinal]) s->names[ordinal] = name;
        else xx_mem_free(name);
    }
    return linear_error(pd, "Unterminated LE/LX name table");
}

static bool linear_export_init(linear_export_stream *s, Abstractformat *format, xx_pd_struct *pd)
{
    xx_linear_executable *le;
    uint64_t at;
    uint32_t resident;
    if (!linear_input_init(&s->input, format, pd)) return false;
    le = s->input.linear;
    if (!le->entry_table_offset) { s->done = true; return true; }
    s->names = (char **)xx_mem_calloc(65536U, sizeof(char *));
    if (!s->names) return linear_error(pd, "Cannot allocate LE/LX export names");
    at = (uint64_t)le->linear_offset + 0x58U;
    if (!linear_uint(&s->input, &at, s->input.size, 4, &resident, pd)) return false;
    if (resident) {
        at = (uint64_t)le->linear_offset + resident;
        if (!linear_export_names(s, at, linear_table_end(&s->input, at), pd)) return false;
    }
    if (le->nonresident_name_table_size) {
        at = le->nonresident_name_table_offset;
        if (!at || at > s->input.size || le->nonresident_name_table_size > s->input.size - at)
            return linear_error(pd, "Invalid LE/LX nonresident name table");
        if (!linear_export_names(s, at, at + le->nonresident_name_table_size, pd)) return false;
    }
    s->position = (uint64_t)le->linear_offset + le->entry_table_offset;
    s->end = linear_table_end(&s->input, s->position);
    return true;
}

static char *linear_forwarder(linear_export_stream *s, uint32_t module, uint32_t target, bool ordinal, xx_pd_struct *pd)
{
    xx_linear_executable *le = s->input.linear;
    uint64_t at = (uint64_t)le->linear_offset + le->import_module_table_offset;
    uint64_t end = linear_table_end(&s->input, at);
    char *library = NULL, *name = NULL, *result;
    char number[32];
    size_t size;
    if (!module || module > le->import_module_count || !le->import_module_table_offset) {
        linear_error(pd, "Invalid LE/LX forwarder module"); return NULL;
    }
    if (!s->module_offsets) {
        /* Forwarder module ordinals are WORDs. Bound storage by both that
         * namespace and the table span; build lazily to retain prefix records
         * when an unused module later in a damaged table is truncated. */
        s->module_capacity = le->import_module_count > UINT16_MAX ? UINT16_MAX : le->import_module_count;
        if (at > end) { linear_error(pd, "Invalid LE/LX module table"); return NULL; }
        if (s->module_capacity > end - at) s->module_capacity = (uint32_t)(end - at);
        if (module > s->module_capacity) { linear_error(pd, "Truncated LE/LX module table"); return NULL; }
        s->module_offsets = (uint64_t *)xx_mem_calloc(s->module_capacity, sizeof(uint64_t));
        if (!s->module_offsets) { xx_pd_set_error(pd, XXFC_ERR_OUT_OF_MEMORY, "Cannot allocate LE/LX module offsets"); return NULL; }
        s->module_position = at;
        s->module_end = end;
    }
    if (module > s->module_capacity) { linear_error(pd, "Truncated LE/LX module table"); return NULL; }
    while (s->modules_cached < module) {
        uint32_t length;
        uint64_t start = s->module_position;
        if (!linear_uint(&s->input, &s->module_position, s->module_end, 1, &length, pd)) return NULL;
        if (length > s->module_end - s->module_position) { linear_error(pd, "Truncated LE/LX module name"); return NULL; }
        s->module_offsets[s->modules_cached++] = start;
        s->module_position += length;
    }
    at = s->module_offsets[module - 1U];
    library = linear_string(&s->input, &at, s->module_end, pd);
    if (!library) return NULL;
    if (ordinal) {
        (void)xx_rt_snprintf(number, sizeof(number), "#%u", (unsigned)target);
        name = xx_str_dup(number);
    } else {
        at = (uint64_t)le->linear_offset + le->import_procedure_table_offset;
        end = linear_table_end(&s->input, at);
        if (!le->import_procedure_table_offset || at > end || target > end - at) {
            xx_mem_free(library); linear_error(pd, "Invalid LE/LX forwarder name"); return NULL;
        }
        at += target;
        name = linear_string(&s->input, &at, end, pd);
    }
    if (!name) { xx_mem_free(library); linear_error(pd, "Cannot read LE/LX forwarder"); return NULL; }
    size = strlen(library) + strlen(name) + 2U;
    result = (char *)xx_mem_alloc(size);
    if (result) (void)xx_rt_snprintf(result, size, "%s.%s", library, name);
    else linear_error(pd, "Cannot allocate LE/LX forwarder");
    xx_mem_free(library);
    xx_mem_free(name);
    return result;
}

bool xx_linear_export_next(Abstractformat *format, xx_export_state *state, xx_pd_struct *pd)
{
    linear_export_stream *s;
    uint32_t flags, target, gate;
    if (!state || state->format != format || state->failed) return false;
    s = (linear_export_stream *)state->internal_state;
    xx_export_record_cleanup(&state->current_record);
    xx_export_record_init(&state->current_record);
    state->has_record = false;
    if (xx_pd_is_stopped(pd)) goto failed;
    while (!s->done) {
        if (!s->left) {
            if (!linear_uint(&s->input, &s->position, s->end, 1, &s->left, pd)) goto failed;
            if (!s->left) { s->done = true; break; }
            if (!linear_uint(&s->input, &s->position, s->end, 1, &s->type, pd)) goto failed;
            if (s->ordinal + s->left > 65535U) { linear_error(pd, "LE/LX export ordinal overflow"); goto failed; }
            if (!s->type) { s->ordinal += s->left; s->left = 0; continue; }
            if (s->type > 4U) { linear_error(pd, "Unsupported LE/LX entry bundle type"); goto failed; }
            if (!linear_uint(&s->input, &s->position, s->end, 2, &s->object, pd)) goto failed;
        }
        --s->left;
        ++s->ordinal;
        if (!linear_uint(&s->input, &s->position, s->end, 1, &flags, pd)) goto failed;
        if (s->type == 4) {
            uint32_t module;
            if (!linear_uint(&s->input, &s->position, s->end, 2, &module, pd) ||
                !linear_uint(&s->input, &s->position, s->end, 4, &target, pd)) goto failed;
            state->current_record.forwarder = linear_forwarder(s, module, target, (flags & 1U) != 0, pd);
            if (!state->current_record.forwarder) goto failed;
        } else {
            if (!linear_uint(&s->input, &s->position, s->end, s->type == 3 ? 4 : 2, &target, pd)) goto failed;
            if (s->type == 2 && !linear_uint(&s->input, &s->position, s->end, 2, &gate, pd)) goto failed;
            if (!linear_location(&s->input, s->object, target, 1, &state->current_record.offset, &state->current_record.address, pd)) goto failed;
        }
        state->current_record.ordinal = s->ordinal;
        if (s->names[s->ordinal]) {
            state->current_record.name = xx_str_dup(s->names[s->ordinal]);
            if (!state->current_record.name) { linear_error(pd, "Cannot allocate LE/LX export name"); goto failed; }
        }
        ++state->current_index;
        state->has_record = true;
        return true;
    }
    state->total_records = state->current_index + 1;
    return false;
failed:
    if (xx_pd_is_stopped(pd)) linear_error(pd, "LE/LX export cursor cancelled");
    xx_export_record_cleanup(&state->current_record);
    state->failed = true;
    return false;
}

xx_export_state *xx_linear_create_exports(Abstractformat *format, xx_pd_struct *pd)
{
    xx_export_state *state = (xx_export_state *)xx_mem_calloc(1, sizeof(*state));
    linear_export_stream *s = (linear_export_stream *)xx_mem_calloc(1, sizeof(*s));
    if (!state || !s) { xx_mem_free(state); xx_mem_free(s); linear_error(pd, "Cannot allocate LE/LX export cursor"); return NULL; }
    xx_export_state_init(state, format);
    state->internal_state = s;
    state->free_internal = linear_export_free;
    if (!linear_export_init(s, format, pd)) state->failed = true;
    else (void)xx_linear_export_next(format, state, pd);
    return state;
}

const xx_export_record *xx_linear_current_export(Abstractformat *format, xx_export_state *state)
{
    return state && state->format == format && state->has_record && !state->failed ? &state->current_record : NULL;
}

void xx_linear_free_exports(Abstractformat *format, xx_export_state *state)
{
    (void)format;
    xx_export_state_free(state);
}

uint64_t xx_linear_get_export_count_impl(Abstractformat *format, xx_pd_struct *pd, uint16_t signature)
{
    xx_export_state *state;
    uint64_t count = 0;
    if (!format || ((xx_linear_executable *)format)->expected_signature != signature) return 0;
    state = xx_linear_create_exports(format, pd);
    if (state) {
        while (state->has_record) { ++count; if (!xx_linear_export_next(format, state, pd)) break; }
        if (!state->failed) {
            if (xx_pd_is_stopped(pd)) xx_pd_set_error(pd, XXFC_ERR_GENERIC, "LE/LX export count cancelled");
            else format->number_of_exports = count;
        }
        xx_export_state_free(state);
    }
    return count;
}

uint64_t xx_le_get_number_of_exports(Abstractformat *format, xx_pd_struct *pd)
{
    return xx_linear_get_export_count_impl(format, pd, XX_LE_SIGNATURE);
}

const StreamExport *xx_le_get_stream_export(void)
{
    static const StreamExport stream = {xx_le_get_number_of_exports, xx_linear_create_exports, xx_linear_current_export, xx_linear_export_next, xx_linear_free_exports};
    return &stream;
}
