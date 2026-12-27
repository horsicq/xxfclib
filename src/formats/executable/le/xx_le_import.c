/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */
#include "xx_linear_stream_internal.h"

typedef struct linear_import_stream {
    linear_input input;
    char **modules;
    uint32_t module_count, page;
    uint64_t position, page_end, records, records_end, sources;
    uint32_t sources_left, source_type, target_type, module, target, source;
    bool ready;
} linear_import_stream;

static void linear_import_free(void *ptr)
{
    linear_import_stream *s = (linear_import_stream *)ptr;
    uint32_t i;
    if (!s) return;
    for (i = 0; i < s->module_count; ++i) xx_mem_free(s->modules[i]);
    xx_mem_free(s->modules);
    xx_mem_free(s);
}

static bool linear_import_init(linear_import_stream *s, Abstractformat *format, xx_pd_struct *pd)
{
    xx_linear_executable *le;
    uint64_t at, end;
    uint32_t i, first;
    if (!linear_input_init(&s->input, format, pd)) return false;
    le = s->input.linear;
    if (!le->fixup_record_table_offset || !le->fixup_page_table_offset || !le->module_page_count) return true;
    at = (uint64_t)le->linear_offset + le->fixup_page_table_offset;
    end = linear_table_end(&s->input, at);
    if (at > end || ((uint64_t)le->module_page_count + 1U) * 4U > end - at)
        return linear_error(pd, "Truncated LE/LX fixup page table");
    if (!linear_uint(&s->input, &at, end, 4, &first, pd) || first != 0)
        return linear_error(pd, "Invalid LE/LX first fixup page");
    s->records = (uint64_t)le->linear_offset + le->fixup_record_table_offset;
    s->records_end = linear_table_end(&s->input, s->records);
    s->position = s->page_end = s->records;
    s->module_count = le->import_module_count;
    at = (uint64_t)le->linear_offset + le->import_module_table_offset;
    end = linear_table_end(&s->input, at);
    if (s->module_count && (!le->import_module_table_offset || at > end || s->module_count > end - at || sizeof(*s->modules) > SIZE_MAX / s->module_count)) {
        s->module_count = 0;
        return linear_error(pd, "Invalid LE/LX import module table");
    }
    s->modules = (char **)xx_mem_calloc(s->module_count, sizeof(char *));
    if (s->module_count && !s->modules) { s->module_count = 0; return linear_error(pd, "Cannot allocate LE/LX modules"); }
    for (i = 0; i < s->module_count; ++i) {
        s->modules[i] = linear_string(&s->input, &at, end, pd);
        if (!s->modules[i]) return false;
    }
    s->ready = true;
    return true;
}

/* Internal targets must also be decoded to stay synchronized. A source list
 * exposes each use, retaining its own relocation location. */
static bool linear_import_fixup(linear_import_stream *s, xx_pd_struct *pd)
{
    uint32_t flags, value, count = 0;
    uint64_t *at = &s->position;
    unsigned module_width, target_width;
    if (!linear_uint(&s->input, at, s->page_end, 1, &s->source_type, pd) ||
        !linear_uint(&s->input, at, s->page_end, 1, &flags, pd)) return false;
    if ((s->source_type & 0x0fU) != 0 && (s->source_type & 0x0fU) != 2 && (s->source_type & 0x0fU) != 3 &&
        (s->source_type & 0x0fU) != 5 && (s->source_type & 0x0fU) != 6 && (s->source_type & 0x0fU) != 7 && (s->source_type & 0x0fU) != 8)
        return linear_error(pd, "Invalid LE/LX fixup source type");
    if (!linear_uint(&s->input, at, s->page_end, (s->source_type & 0x20U) ? 1 : 2, &value, pd)) return false;
    if (s->source_type & 0x20U) count = value;
    else s->source = value;
    s->target_type = flags & 3U;
    module_width = flags & 0x40U ? 2 : 1;
    target_width = flags & 0x10U ? 4 : 2;
    if (!linear_uint(&s->input, at, s->page_end, module_width, &s->module, pd)) return false;
    s->target = 0;
    if (s->target_type == 0) {
        if ((s->source_type & 0x0fU) != 2 && !linear_uint(&s->input, at, s->page_end, target_width, &s->target, pd)) return false;
    } else if (s->target_type == 1) {
        if (!linear_uint(&s->input, at, s->page_end, flags & 0x80U ? 1 : target_width, &s->target, pd)) return false;
    } else if (s->target_type == 2) {
        if (!linear_uint(&s->input, at, s->page_end, target_width, &s->target, pd)) return false;
    }
    if ((flags & 4U) && !linear_uint(&s->input, at, s->page_end, flags & 0x20U ? 4 : 2, &value, pd)) return false;
    s->sources = *at;
    if ((uint64_t)count * 2U > s->page_end - *at) return linear_error(pd, "Truncated LE/LX fixup source list");
    *at += (uint64_t)count * 2U;
    s->sources_left = s->source_type & 0x20U ? count : 1U;
    return true;
}

bool xx_linear_import_next(Abstractformat *format, xx_import_state *state, xx_pd_struct *pd)
{
    linear_import_stream *s;
    xx_linear_executable *le;
    if (!state || state->format != format || state->failed) return false;
    s = (linear_import_stream *)state->internal_state;
    le = s->input.linear;
    xx_import_record_cleanup(&state->current_record);
    xx_import_record_init(&state->current_record);
    state->has_record = false;
    if (xx_pd_is_stopped(pd)) goto failed;
    if (!s->ready) goto exhausted;
    for (;;) {
        if (s->sources_left && (s->target_type == 1 || s->target_type == 2)) {
            uint32_t i;
            int64_t source;
            unsigned width;
            if (s->source_type & 0x20U) {
                if (!linear_uint(&s->input, &s->sources, s->page_end, 2, &s->source, pd)) goto failed;
            }
            --s->sources_left;
            if (!s->module || s->module > s->module_count) { linear_error(pd, "Invalid LE/LX import module ordinal"); goto failed; }
            state->current_record.library_name = xx_str_dup(s->modules[s->module - 1U]);
            if (!state->current_record.library_name) { linear_error(pd, "Cannot allocate LE/LX import name"); goto failed; }
            state->current_record.by_ordinal = s->target_type == 1;
            if (s->target_type == 1) state->current_record.ordinal = s->target;
            else {
                uint64_t at = (uint64_t)le->linear_offset + le->import_procedure_table_offset;
                uint64_t end = linear_table_end(&s->input, at);
                if (!le->import_procedure_table_offset || at > end || s->target > end - at) { linear_error(pd, "Invalid LE/LX import name offset"); goto failed; }
                at += s->target;
                state->current_record.name = linear_string(&s->input, &at, end, pd);
                if (!state->current_record.name) goto failed;
            }
            source = (int16_t)(uint16_t)s->source;
            switch (s->source_type & 15U) {
                case 0: width = 1; break;
                case 2:
                case 5: width = 2; break;
                case 6: width = 6; break;
                default: width = 4; break;
            }
            if (source >= (int64_t)le->page_size || source < 1 - (int64_t)width) {
                linear_error(pd, "Invalid LE/LX fixup source offset"); goto failed;
            }
            for (i = 0; i < le->object_count; ++i) {
                xx_linear_object *obj = &le->objects[i];
                uint64_t page = s->page - 1U;
                int64_t displacement;
                if (!obj->first_page || page < obj->first_page - 1U || page - (obj->first_page - 1U) >= obj->page_count) continue;
                displacement = (int64_t)((page - (obj->first_page - 1U)) * le->page_size) + source;
                if (displacement < 0) { linear_error(pd, "LE/LX fixup precedes its object"); goto failed; }
                if (!linear_location(&s->input, i + 1U, (uint64_t)displacement, width, &state->current_record.offset, &state->current_record.address, pd)) goto failed;
                break;
            }
            ++state->current_index;
            state->has_record = true;
            return true;
        }
        s->sources_left = 0;
        if (s->position < s->page_end) {
            if (!linear_import_fixup(s, pd)) goto failed;
            continue;
        }
        if (s->page >= le->module_page_count) goto exhausted;
        {
            uint64_t at = (uint64_t)le->linear_offset + le->fixup_page_table_offset + ((uint64_t)s->page + 1U) * 4U;
            uint32_t end;
            if (!linear_uint(&s->input, &at, s->input.size, 4, &end, pd)) goto failed;
            ++s->page;
            if (s->records > s->records_end || end > s->records_end - s->records || s->records + end < s->position) {
                linear_error(pd, "Invalid LE/LX fixup page bounds"); goto failed;
            }
            s->page_end = s->records + end;
        }
    }
exhausted:
    state->total_records = state->current_index + 1;
    return false;
failed:
    if (xx_pd_is_stopped(pd)) linear_error(pd, "LE/LX import cursor cancelled");
    xx_import_record_cleanup(&state->current_record);
    state->failed = true;
    return false;
}

xx_import_state *xx_linear_create_imports(Abstractformat *format, xx_pd_struct *pd)
{
    xx_import_state *state = (xx_import_state *)xx_mem_calloc(1, sizeof(*state));
    linear_import_stream *s = (linear_import_stream *)xx_mem_calloc(1, sizeof(*s));
    if (!state || !s) { xx_mem_free(state); xx_mem_free(s); linear_error(pd, "Cannot allocate LE/LX import cursor"); return NULL; }
    xx_import_state_init(state, format);
    state->internal_state = s;
    state->free_internal = linear_import_free;
    if (!linear_import_init(s, format, pd)) state->failed = true;
    else (void)xx_linear_import_next(format, state, pd);
    return state;
}

const xx_import_record *xx_linear_current_import(Abstractformat *format, xx_import_state *state)
{
    return state && state->format == format && state->has_record && !state->failed ? &state->current_record : NULL;
}

void xx_linear_free_imports(Abstractformat *format, xx_import_state *state)
{
    (void)format;
    xx_import_state_free(state);
}

uint64_t xx_linear_get_import_count_impl(Abstractformat *format, xx_pd_struct *pd, uint16_t signature)
{
    xx_import_state *state;
    uint64_t count = 0;
    if (!format || ((xx_linear_executable *)format)->expected_signature != signature) return 0;
    state = xx_linear_create_imports(format, pd);
    if (state) {
        while (state->has_record) { ++count; if (!xx_linear_import_next(format, state, pd)) break; }
        if (!state->failed) {
            if (xx_pd_is_stopped(pd)) xx_pd_set_error(pd, XXFC_ERR_GENERIC, "LE/LX import count cancelled");
            else format->number_of_imports = count;
        }
        xx_import_state_free(state);
    }
    return count;
}

uint64_t xx_le_get_number_of_imports(Abstractformat *format, xx_pd_struct *pd)
{
    return xx_linear_get_import_count_impl(format, pd, XX_LE_SIGNATURE);
}

const StreamImport *xx_le_get_stream_import(void)
{
    static const StreamImport stream = {xx_le_get_number_of_imports, xx_linear_create_imports, xx_linear_current_import, xx_linear_import_next, xx_linear_free_imports};
    return &stream;
}
