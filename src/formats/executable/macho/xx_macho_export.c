/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */
#include "xx_macho_stream_internal.h"

#define XX_MACHO_EXPORT_TRIE_DEPTH 256U
#define XX_MACHO_EXPORT_NAME_SIZE 4096U
#define XX_MACHO_EXPORT_FLAGS_KIND_MASK UINT64_C(0x03)
#define XX_MACHO_EXPORT_FLAGS_KIND_ABSOLUTE UINT64_C(0x02)
#define XX_MACHO_EXPORT_FLAGS_REEXPORT UINT64_C(0x08)
#define XX_MACHO_EXPORT_FLAGS_STUB_AND_RESOLVER UINT64_C(0x10)

typedef struct macho_export_entry {
    char *name;
    char *forwarder;
    uint64_t address;
    int64_t offset;
} macho_export_entry;

typedef struct macho_export_stream {
    macho_export_entry *entries;
    uint32_t count;
    uint32_t next;
} macho_export_stream;

typedef struct macho_export_trie {
    const macho_stream_input *input;
    const uint8_t *data;
    uint64_t size;
    uint8_t *visited;
    char name[XX_MACHO_EXPORT_NAME_SIZE];
    macho_export_stream *stream;
    uint32_t capacity;
    xx_pd_struct *pd;
} macho_export_trie;

static void macho_export_free_internal(void *opaque)
{
    macho_export_stream *stream = (macho_export_stream *)opaque;
    uint32_t i;
    if (!stream) return;
    for (i = 0; i < stream->count; ++i) {
        xx_mem_free(stream->entries[i].name);
        xx_mem_free(stream->entries[i].forwarder);
    }
    xx_mem_free(stream->entries);
    xx_mem_free(stream);
}

/* Takes ownership of name/forwarder on success; frees them on failure. */
static bool macho_export_push(macho_export_stream *stream, uint32_t *capacity, char *name, char *forwarder, uint64_t address, int64_t offset, xx_pd_struct *pd)
{
    if (stream->count >= XX_MACHO_STREAM_SYMBOL_LIMIT) {
        xx_mem_free(name);
        xx_mem_free(forwarder);
        return macho_stream_fail(pd, "Mach-O export stream exceeds the symbol limit");
    }
    if (stream->count == *capacity) {
        uint32_t next = *capacity ? *capacity * 2U : 256U;
        macho_export_entry *grown;
        if (next > XX_MACHO_STREAM_SYMBOL_LIMIT) next = XX_MACHO_STREAM_SYMBOL_LIMIT;
        grown = (macho_export_entry *)xx_mem_realloc(stream->entries, (size_t)next * sizeof(*grown));
        if (!grown) {
            xx_mem_free(name);
            xx_mem_free(forwarder);
            return macho_stream_fail(pd, "Could not allocate Mach-O export records");
        }
        stream->entries = grown;
        *capacity = next;
    }
    stream->entries[stream->count].name = name;
    stream->entries[stream->count].forwarder = forwarder;
    stream->entries[stream->count].address = address;
    stream->entries[stream->count].offset = offset;
    ++stream->count;
    return true;
}

static char *macho_export_forwarder(const char *library, const char *name)
{
    size_t library_length;
    size_t name_length;
    char *result;
    if (!library) return xx_str_dup(name);
    library_length = xx_rt_strlen(library);
    name_length = xx_rt_strlen(name);
    result = xx_str_create_len(library_length + 1U + name_length);
    if (!result) return NULL;
    if (library_length) xx_rt_memcpy(result, library, library_length);
    result[library_length] = '.';
    xx_rt_memcpy(result + library_length + 1U, name, name_length + 1U);
    return result;
}

static bool macho_export_build_nlist(const macho_stream_input *input, macho_export_stream *stream, xx_pd_struct *pd)
{
    uint32_t capacity = 0;
    uint32_t i;
    macho_stream_nlist symbol;
    for (i = 0; i < input->nsyms; ++i) {
        char *name;
        char *forwarder = NULL;
        uint64_t address;
        int64_t offset;
        uint8_t kind;
        if (xx_pd_is_stopped(pd)) return macho_stream_cancelled(pd);
        if (!macho_stream_read_nlist(input, i, &symbol) || !macho_stream_is_export(&symbol)) continue;
        name = macho_stream_string_buf(input->strtab, input->strtab_size, symbol.strx, pd);
        if (!name) return false;
        kind = symbol.type & XX_MACHO_STREAM_N_TYPE;
        if (kind == XX_MACHO_STREAM_N_INDR) {
            /* N_INDR's native value is the string-table index of the target. */
            if (symbol.value >= input->strtab_size) {
                xx_mem_free(name);
                return macho_stream_fail(pd, "Invalid Mach-O indirect export target");
            }
            forwarder = macho_stream_string_buf(input->strtab, input->strtab_size, symbol.value, pd);
            if (!forwarder) {
                xx_mem_free(name);
                return false;
            }
            address = UINT64_MAX;
            offset = -1;
        } else {
            address = symbol.value;
            offset = macho_stream_address_offset(input, address);
        }
        if (!macho_export_push(stream, &capacity, name, forwarder, address, offset, pd)) return false;
    }
    return true;
}

static bool macho_export_trie_uleb(const macho_export_trie *trie, uint64_t *cursor, uint64_t end, uint64_t *value)
{
    uint64_t result = 0;
    unsigned shift = 0;
    while (*cursor < end && shift < 64) {
        uint8_t byte = trie->data[(*cursor)++];
        if (shift == 63 && (byte & 0x7e)) return false;
        result |= (uint64_t)(byte & 0x7f) << shift;
        if (!(byte & 0x80)) {
            *value = result;
            return true;
        }
        shift += 7;
    }
    return false;
}

static uint64_t macho_export_trie_address(const macho_export_trie *trie, uint64_t flags, uint64_t value)
{
    if ((flags & XX_MACHO_EXPORT_FLAGS_KIND_MASK) == XX_MACHO_EXPORT_FLAGS_KIND_ABSOLUTE) return value;
    if (!trie->input->has_image_base) return UINT64_MAX;
    if (value > UINT64_MAX - trie->input->image_base) return UINT64_MAX;
    return trie->input->image_base + value;
}

static bool macho_export_trie_node(macho_export_trie *trie, uint64_t node, unsigned depth)
{
    uint64_t cursor;
    uint64_t terminal_size;
    uint64_t terminal_end;
    uint64_t prefix;
    uint8_t children;
    uint8_t child;
    if (depth > XX_MACHO_EXPORT_TRIE_DEPTH || node >= trie->size || xx_pd_is_stopped(trie->pd)) return macho_stream_fail(trie->pd, "Malformed Mach-O export trie");
    if (trie->visited[node >> 3] & (uint8_t)(1u << (node & 7))) return true;
    trie->visited[node >> 3] |= (uint8_t)(1u << (node & 7));
    cursor = node;
    if (!macho_export_trie_uleb(trie, &cursor, trie->size, &terminal_size) || terminal_size > trie->size - cursor) return macho_stream_fail(trie->pd, "Malformed Mach-O export trie");
    terminal_end = cursor + terminal_size;
    if (terminal_size) {
        uint64_t flags = 0;
        uint64_t value = 0;
        char *name;
        if (!trie->name[0] || !macho_export_trie_uleb(trie, &cursor, terminal_end, &flags)) return macho_stream_fail(trie->pd, "Malformed Mach-O export trie");
        name = xx_str_dup(trie->name);
        if (!name) return macho_stream_fail(trie->pd, "Could not allocate a Mach-O export name");
        if (flags & XX_MACHO_EXPORT_FLAGS_REEXPORT) {
            uint64_t ordinal = 0;
            uint64_t start;
            uint64_t length = 0;
            char *imported;
            char *forwarder;
            const char *library;
            const char *public_name;
            if (!macho_export_trie_uleb(trie, &cursor, terminal_end, &ordinal)) {
                xx_mem_free(name);
                return macho_stream_fail(trie->pd, "Malformed Mach-O export trie");
            }
            start = cursor;
            while (cursor < terminal_end && trie->data[cursor]) {
                ++cursor;
                ++length;
            }
            if (cursor >= terminal_end || length > XX_MACHO_STREAM_STRING_LIMIT) {
                xx_mem_free(name);
                return macho_stream_fail(trie->pd, "Malformed Mach-O export trie");
            }
            imported = xx_str_create_len((size_t)length);
            if (!imported) {
                xx_mem_free(name);
                return macho_stream_fail(trie->pd, "Could not allocate a Mach-O export name");
            }
            if (length) xx_rt_memcpy(imported, trie->data + start, (size_t)length);
            ++cursor;
            if (cursor != terminal_end) {
                xx_mem_free(imported);
                xx_mem_free(name);
                return macho_stream_fail(trie->pd, "Malformed Mach-O export trie");
            }
            library = macho_stream_library_name(trie->input, (uint32_t)ordinal);
            public_name = imported[0] ? imported : trie->name;
            forwarder = macho_export_forwarder(library, public_name);
            xx_mem_free(imported);
            if (!forwarder) {
                xx_mem_free(name);
                return macho_stream_fail(trie->pd, "Could not allocate a Mach-O export forwarder");
            }
            if (!macho_export_push(trie->stream, &trie->capacity, name, forwarder, UINT64_MAX, -1, trie->pd)) return false;
        } else {
            uint64_t address;
            int64_t offset;
            if (!macho_export_trie_uleb(trie, &cursor, terminal_end, &value)) {
                xx_mem_free(name);
                return macho_stream_fail(trie->pd, "Malformed Mach-O export trie");
            }
            address = macho_export_trie_address(trie, flags, value);
            if (flags & XX_MACHO_EXPORT_FLAGS_STUB_AND_RESOLVER) {
                uint64_t resolver = 0;
                if (!macho_export_trie_uleb(trie, &cursor, terminal_end, &resolver)) {
                    xx_mem_free(name);
                    return macho_stream_fail(trie->pd, "Malformed Mach-O export trie");
                }
            }
            if (cursor != terminal_end) {
                xx_mem_free(name);
                return macho_stream_fail(trie->pd, "Malformed Mach-O export trie");
            }
            offset = address != UINT64_MAX ? macho_stream_address_offset(trie->input, address) : -1;
            if (!macho_export_push(trie->stream, &trie->capacity, name, NULL, address, offset, trie->pd)) return false;
        }
    }
    cursor = terminal_end;
    if (cursor >= trie->size) return macho_stream_fail(trie->pd, "Malformed Mach-O export trie");
    children = trie->data[cursor++];
    prefix = xx_rt_strlen(trie->name);
    for (child = 0; child < children; ++child) {
        uint64_t edge_length = 0;
        uint64_t child_node = 0;
        bool terminated = false;
        while (cursor < trie->size && prefix + edge_length + 1U < sizeof(trie->name)) {
            uint8_t byte = trie->data[cursor++];
            if (!byte) {
                terminated = true;
                break;
            }
            trie->name[prefix + edge_length++] = (char)byte;
        }
        if (!terminated || prefix + edge_length + 1U >= sizeof(trie->name)) return macho_stream_fail(trie->pd, "Malformed Mach-O export trie");
        trie->name[prefix + edge_length] = '\0';
        if (!macho_export_trie_uleb(trie, &cursor, trie->size, &child_node)) return macho_stream_fail(trie->pd, "Malformed Mach-O export trie");
        if (!macho_export_trie_node(trie, child_node, depth + 1)) return false;
        trie->name[prefix] = '\0';
    }
    return true;
}

static bool macho_export_build_trie(const macho_stream_input *input, macho_export_stream *stream, xx_pd_struct *pd)
{
    macho_export_trie trie;
    uint8_t *data = NULL;
    bool result = false;
    if (input->trie_size > XX_MACHO_STREAM_TABLE_LIMIT) return macho_stream_fail(pd, "Mach-O export trie too large");
    xx_mem_zero(&trie, sizeof(trie));
    trie.input = input;
    trie.stream = stream;
    trie.pd = pd;
    data = (uint8_t *)xx_mem_alloc(input->trie_size ? input->trie_size : 1U);
    trie.visited = (uint8_t *)xx_mem_calloc((size_t)(input->trie_size + 7U) / 8U, 1U);
    if (!data || !trie.visited) {
        macho_stream_fail(pd, "Could not allocate the Mach-O export trie");
        goto finished;
    }
    if (!macho_stream_read(input, input->trie_offset, data, input->trie_size, pd)) goto finished;
    trie.data = data;
    trie.size = input->trie_size;
    if (trie.size && !macho_export_trie_node(&trie, 0, 0)) goto finished;
    result = true;
finished:
    xx_mem_free(data);
    xx_mem_free(trie.visited);
    return result;
}

bool xx_macho_export_move_to_next(Abstractformat *format, xx_export_state *state, xx_pd_struct *pd)
{
    macho_export_stream *stream;
    const macho_export_entry *entry;
    if (!format || !state || state->format != format || !state->internal_state) return false;
    stream = (macho_export_stream *)state->internal_state;
    xx_export_record_cleanup(&state->current_record);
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
        return macho_stream_fail(pd, "Could not allocate a Mach-O export name");
    }
    if (entry->forwarder) {
        state->current_record.forwarder = xx_str_dup(entry->forwarder);
        if (!state->current_record.forwarder) {
            state->failed = true;
            return macho_stream_fail(pd, "Could not allocate a Mach-O export forwarder");
        }
    }
    state->current_record.address = entry->address;
    state->current_record.offset = entry->offset;
    state->current_index = stream->next;
    ++stream->next;
    state->has_record = true;
    return true;
}

xx_export_state *xx_macho_create_exports_reading(Abstractformat *format, xx_pd_struct *pd)
{
    xx_export_state *state;
    macho_export_stream *stream;
    macho_stream_input input;
    bool built;
    if (!format) return NULL;
    if (xx_pd_is_stopped(pd)) {
        macho_stream_cancelled(pd);
        return NULL;
    }
    if (!format->base_info_handled && !xx_format_handle_base_info(format, pd)) return NULL;
    if (!format->is_valid) return NULL;
    state = (xx_export_state *)xx_mem_calloc(1U, sizeof(*state));
    stream = (macho_export_stream *)xx_mem_calloc(1U, sizeof(*stream));
    if (!state || !stream) {
        xx_mem_free(state);
        xx_mem_free(stream);
        macho_stream_fail(pd, "Could not allocate a Mach-O export stream");
        return NULL;
    }
    xx_export_state_init(state, format);
    state->internal_state = stream;
    state->free_internal = macho_export_free_internal;
    if (!macho_stream_input_init(&input, format, pd)) {
        macho_stream_input_cleanup(&input);
        xx_export_state_free(state);
        return NULL;
    }
    if (!macho_export_build_nlist(&input, stream, pd)) {
        macho_stream_input_cleanup(&input);
        xx_export_state_free(state);
        return NULL;
    }
    if (!stream->count && input.has_trie) built = macho_export_build_trie(&input, stream, pd);
    else built = true;
    macho_stream_input_cleanup(&input);
    if (!built) {
        xx_export_state_free(state);
        return NULL;
    }
    state->total_records = stream->count;
    (void)xx_macho_export_move_to_next(format, state, pd);
    if (state->failed) {
        xx_export_state_free(state);
        return NULL;
    }
    return state;
}

const xx_export_record *xx_macho_get_current_export(Abstractformat *format, xx_export_state *state)
{
    return format && state && state->format == format && state->has_record && !state->failed ? &state->current_record : NULL;
}

void xx_macho_free_exports_reading(Abstractformat *format, xx_export_state *state)
{
    (void)format;
    xx_export_state_free(state);
}

uint64_t xx_macho_get_number_of_exports(Abstractformat *format, xx_pd_struct *pd)
{
    xx_export_state *state = xx_macho_create_exports_reading(format, pd);
    uint64_t count = 0;
    if (state) {
        count = (uint64_t)state->total_records;
        xx_macho_free_exports_reading(format, state);
    }
    return count;
}

const StreamExport *xx_macho_get_stream_export(void)
{
    static const StreamExport stream = {.get_number_of_exports = xx_macho_get_number_of_exports,
                                        .create_exports_reading = xx_macho_create_exports_reading,
                                        .get_current_export = xx_macho_get_current_export,
                                        .export_move_to_next = xx_macho_export_move_to_next,
                                        .free_exports_reading = xx_macho_free_exports_reading};
    return &stream;
}