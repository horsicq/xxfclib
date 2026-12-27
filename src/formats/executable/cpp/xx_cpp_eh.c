/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT */
#include "xxfclib/formats/executable/cpp/xx_cpp_eh.h"
#include "xxfclib/formats/executable/dwarf/xx_query_cfi.h"
#include <stdlib.h>
#include <string.h>

enum {
    NAME_LIMIT = 4096,
    STATE_LIMIT = 1 << 16,    /* Of one function, as the compiler counts them. */
    TRY_LIMIT = 1 << 14,
    SITE_LIMIT = 1 << 17,
    CHAIN_LIMIT = 1024,       /* Actions of one call site. */
    FUNCTION_LIMIT = 1 << 20, /* Of one program. */
    TOTAL_LIMIT = 1 << 22,    /* Of each other array. */
    WORK_LIMIT = 1 << 27      /* Steps of all searches together: damaged counts must not cost hours. */
};
#define NONE XX_CPP_EH_NONE

typedef struct reader {
    const xx_cpp_image *image;
    const xx_cpp_eh_source *source; /* NULL for a single FuncInfo. */
    xx_cpp_eh_program *out;
    size_t function_room, handler_room, state_room, order_room, try_room, range_room;
    uint32_t work;
    bool failed; /* Out of memory. */
} reader;

/* ---- arrays ---- */
static bool grow(reader *r, void **items, size_t count, size_t *room, size_t limit, size_t element)
{
    if (count < *room) return true;
    if (count >= limit) return false;
    const size_t wanted = count ? count * 2 : 64;
    void *grown = wanted <= SIZE_MAX / element ? realloc(*items, wanted * element) : NULL;
    if (!grown) {
        r->failed = true;
        return false;
    }
    *items = grown;
    *room = wanted;
    return true;
}
#define PUSH(r, items, item, count, room, limit) (grow((r), (void **)&(r)->out->items, (r)->out->count, &(r)->room, (limit), sizeof(*(r)->out->items)) ? ((r)->out->items[(r)->out->count++] = (item), true) : false)
static bool add_handler(reader *r, xx_cpp_eh_handler h, uint32_t *index)
{
    *index = (uint32_t)r->out->handler_count;
    return PUSH(r, handlers, h, handler_count, handler_room, TOTAL_LIMIT);
}
static bool add_state(reader *r, xx_cpp_eh_state s) { return PUSH(r, states, s, state_count, state_room, TOTAL_LIMIT); }
static bool add_order(reader *r, uint32_t handler) { return PUSH(r, order, handler, order_count, order_room, TOTAL_LIMIT); }
static bool add_range(reader *r, uint64_t begin, uint64_t end, uint32_t state)
{
    xx_cpp_eh_program *p = r->out;
    if (begin >= end) return true;
    return PUSH(r, ranges, ((xx_cpp_eh_range){begin, end, state}), range_count, range_room, TOTAL_LIMIT) && p->ranges;
}
static bool step(reader *r, uint32_t cost)
{
    if (r->work < cost) return false;
    r->work -= cost;
    return true;
}

/* ---- bytes ---- */
static bool place(const xx_cpp_image *m, uint64_t address, size_t size, size_t *at)
{
    if (address < m->address || address - m->address >= m->size || m->size - (size_t)(address - m->address) < size) return false;
    *at = (size_t)(address - m->address);
    for (size_t i = 0; m->valid && i < size; i++)
        if (!m->valid[*at + i]) return false;
    return true;
}
static bool number(const xx_cpp_image *m, uint64_t address, unsigned size, uint64_t *value)
{
    size_t at;
    if (!place(m, address, size, &at)) return false;
    *value = 0;
    for (unsigned i = 0; i < size; i++) *value |= (uint64_t)m->data[at + (m->big_endian ? size - 1 - i : i)] << (8 * i);
    return true;
}
/* Reads `count` words of 32 bits. */
static bool words(const xx_cpp_image *m, uint64_t address, uint32_t *value, unsigned count)
{
    for (unsigned i = 0; i < count; i++) {
        uint64_t v;
        if (!number(m, address + 4 * i, 4, &v)) return false;
        value[i] = (uint32_t)v;
    }
    return true;
}
static bool in_code(const xx_cpp_image *m, uint64_t address)
{
    for (size_t i = 0; i < m->code_count; i++)
        if (address >= m->code[i].address && address - m->code[i].address < m->code[i].size) return true;
    return false;
}
/* A NUL-terminated name of printable characters, or NULL. */
static const char *name_at(const xx_cpp_image *m, uint64_t address)
{
    size_t at, n = 0;
    if (!place(m, address, 1, &at)) return NULL;
    while (at + n < m->size && n < NAME_LIMIT && (!m->valid || m->valid[at + n]) && m->data[at + n]) {
        if (m->data[at + n] <= 32 || m->data[at + n] >= 127) return NULL;
        n++;
    }
    return !n || at + n >= m->size || n >= NAME_LIMIT || (m->valid && !m->valid[at + n]) ? NULL : (const char *)m->data + at;
}
static bool uleb(const xx_cpp_image *m, uint64_t *at, uint64_t *value)
{
    *value = 0;
    for (unsigned shift = 0; shift < 64; shift += 7) {
        uint64_t b;
        if (!number(m, (*at)++, 1, &b)) return false;
        if (shift == 63 && b > 1) return false;
        *value |= (b & 0x7f) << shift;
        if (!(b & 0x80)) return true;
    }
    return false;
}
static bool sleb(const xx_cpp_image *m, uint64_t *at, int64_t *value)
{
    uint64_t v = 0;
    for (unsigned shift = 0; shift < 63; shift += 7) {
        uint64_t b;
        if (!number(m, (*at)++, 1, &b)) return false;
        v |= (b & 0x7f) << shift;
        if (!(b & 0x80)) {
            if (b & 0x40) v |= ~UINT64_C(0) << (shift + 7);
            *value = (int64_t)v;
            return true;
        }
    }
    return false;
}

/* ---- functions and what was half read ---- */
typedef struct mark {
    size_t handlers, states, order, tries, ranges;
} mark;
static mark marked(const xx_cpp_eh_program *p) { return (mark){p->handler_count, p->state_count, p->order_count, p->try_count, p->range_count}; }
static void open_function(xx_cpp_eh_program *p, xx_cpp_eh_function *f)
{
    f->first_handler = (uint32_t)p->handler_count;
    f->first_state = (uint32_t)p->state_count;
    f->first_try = (uint32_t)p->try_count;
    f->first_range = (uint32_t)p->range_count;
}
static void close_function(xx_cpp_eh_program *p, xx_cpp_eh_function *f)
{
    f->handler_count = (uint32_t)p->handler_count - f->first_handler;
    f->state_count = (uint32_t)p->state_count - f->first_state;
    f->try_count = (uint32_t)p->try_count - f->first_try;
    f->range_count = (uint32_t)p->range_count - f->first_range;
}
/* Everything that was read since is unsound. */
static bool withdraw(xx_cpp_eh_program *p, mark m, xx_cpp_eh_function *f)
{
    p->handler_count = m.handlers;
    p->state_count = m.states;
    p->order_count = m.order;
    p->try_count = m.tries;
    p->range_count = m.ranges;
    f->first_handler = f->handler_count = f->first_state = f->state_count = f->first_try = f->try_count = f->first_range = f->range_count = 0;
    f->is_noexcept = f->synchronous = false;
    f->format = XX_CPP_EH_UNKNOWN;
    return false;
}
static xx_cpp_eh_handler blank(uint32_t function) { return (xx_cpp_eh_handler){.kind = XX_CPP_EH_CLEANUP, .function = function, .group = NONE}; }

/* ---- Visual C++: what both forms of FuncInfo say ---- */
typedef struct unwind_entry {
    int32_t to;
    uint32_t handler;
} unwind_entry;
/* The reference of a table: relative to the image, on x86 an address. */
static uint64_t absolute(const reader *r, uint32_t v) { return !v ? 0 : r->image->pointer_size == 4 ? v : r->image->base + v; }
static bool ms_type(const reader *r, uint64_t type, const char **name)
{
    /* { vtable of type_info; a buffer; ".?AVErr@@" } */
    size_t at;
    if (!place(r->image, type, 2 * r->image->pointer_size + 2, &at)) return false;
    *name = name_at(r->image, type + 2 * r->image->pointer_size);
    return *name && **name == '.';
}
/* One state after the other gets its list: the clean-ups on the way out, and
 * at the lowest state of a try block the block's handlers. */
static bool make_states(reader *r, uint32_t function, const unwind_entry *unwind, uint32_t state_count, uint32_t first_try)
{
    xx_cpp_eh_program *p = r->out;
    const uint32_t tries = (uint32_t)p->try_count - first_try;
    for (uint32_t s = 0; s < state_count; s++) {
        xx_cpp_eh_state state = {function, (int32_t)s, unwind[s].to, 0, (uint32_t)p->order_count, 0};
        for (int32_t at = (int32_t)s; at >= 0; at = unwind[at].to) {
            if (!step(r, 1 + tries)) return false;
            if (unwind[at].handler != NONE && !add_order(r, unwind[at].handler)) return false;
            for (uint32_t t = 0; t < tries; t++) {
                const xx_cpp_eh_try *block = p->tries + first_try + t;
                if (block->low != at || (int32_t)s > block->high) continue;
                for (uint32_t h = 0; h < block->handler_count; h++)
                    if (!add_order(r, block->first_handler + h)) return false;
            }
        }
        state.count = (uint32_t)p->order_count - state.first;
        if (!add_state(r, state)) return false;
    }
    return true;
}
/* Handler types and their flags as both forms have them. */
static bool add_catch(reader *r, uint32_t function, uint32_t group, uint32_t flags, uint64_t type, bool has_object, int64_t object, uint64_t address, const uint64_t *resume, unsigned resume_count)
{
    xx_cpp_eh_handler h = blank(function);
    uint32_t index;
    h.kind = XX_CPP_EH_CATCH;
    h.group = group;
    h.address = address;
    h.type = type;
    h.flags = flags & 0xff;
    h.has_object = has_object;
    h.object = object;
    h.resume_count = resume_count;
    for (unsigned i = 0; i < resume_count; i++) h.resume[i] = resume[i];
    if (!in_code(r->image, address) || flags & ~UINT32_C(0x800000ff)) return false;
    if (type && !ms_type(r, type, &h.type_name)) return false;
    return add_handler(r, h, &index);
}
static bool try_fits(int32_t low, int32_t high, int32_t catch_high, uint32_t states) { return low >= 0 && low <= high && high < catch_high && (uint32_t)catch_high < states; }

/* The part of an entry's code that a place is in ends where? `pieces` are the
 * ranges of code the image has records for, ascending. */
typedef struct piece {
    uint64_t begin, end;
} piece;
static uint64_t piece_end(const piece *pieces, size_t count, uint64_t address)
{
    size_t low = 0, high = count;
    while (low < high) {
        const size_t middle = low + (high - low) / 2;
        if (pieces[middle].begin <= address) low = middle + 1;
        else high = middle;
    }
    return low && address < pieces[low - 1].end ? pieces[low - 1].end : 0;
}
/* A place of the map and the next one; the state holds up to it, but not into another record's code. */
static bool add_piecewise(reader *r, const piece *pieces, size_t count, uint64_t begin, uint64_t next, int32_t number, uint32_t first_state)
{
    uint64_t end = piece_end(pieces, count, begin);
    if (!end) return true; /* Behind the last record: nothing is there. */
    if (next > begin && next < end) end = next;
    return add_range(r, begin, end, number < 0 ? NONE : first_state + (uint32_t)number);
}

/* ---- FuncInfo, versions 1 to 3 ---- */
static bool read_funcinfo(reader *r, uint32_t function, uint64_t address, const piece *pieces, size_t piece_count)
{
    const xx_cpp_image *m = r->image;
    const bool x86 = m->pointer_size == 4;
    xx_cpp_eh_program *p = r->out;
    xx_cpp_eh_function *f = p->functions + function;
    const mark before = marked(p);
    uint32_t w[10] = {0};
    unwind_entry *unwind = NULL;
    if (!words(m, address, w, 7) || (w[0] & 0x1fffffff) - 0x19930520u > 2u) return false;
    const unsigned version = (w[0] & 0x1fffffff) - 0x19930520u + 1;
    const uint32_t states = w[1], tries = w[3], ips = w[5];
    const uint64_t unwind_map = absolute(r, w[2]), try_map = absolute(r, w[4]), ip_map = absolute(r, w[6]);
    const unsigned more = 7 + !x86;
    if (version >= 2 && !words(m, address + 4 * more, w + 7, version - 1)) return false;
    if (states > STATE_LIMIT || tries > TRY_LIMIT || tries > states || ips > SITE_LIMIT || (x86 && ips)) return false;
    if (version >= 3 && w[8] & ~UINT32_C(7)) return false;
    unwind = (unwind_entry *)malloc((states + 1) * sizeof(*unwind));
    if (!unwind) {
        r->failed = true;
        return false;
    }
    open_function(p, f);
    f->format = XX_CPP_EH_FUNCINFO;
    f->version = version;
    f->tables = address;
    f->synchronous = version >= 3 && (w[8] & 1);
    f->is_noexcept = version >= 3 && (w[8] & 4);
    bool ok = true;
    for (uint32_t s = 0; ok && s < states; s++) {
        uint32_t e[2];
        ok = step(r, 1) && words(m, unwind_map + 8 * (uint64_t)s, e, 2) && (int32_t)e[0] >= -1 && (int32_t)e[0] < (int32_t)s;
        if (!ok) break;
        unwind[s] = (unwind_entry){(int32_t)e[0], NONE};
        if (!e[1]) continue;
        xx_cpp_eh_handler h = blank(function);
        h.address = absolute(r, e[1]);
        ok = in_code(m, h.address) && add_handler(r, h, &unwind[s].handler);
    }
    const uint32_t first_try = (uint32_t)p->try_count;
    for (uint32_t t = 0; ok && t < tries; t++) {
        uint32_t e[5];
        ok = step(r, 1) && words(m, try_map + 20 * (uint64_t)t, e, 5) && try_fits((int32_t)e[0], (int32_t)e[1], (int32_t)e[2], states) && e[3] && e[3] <= TRY_LIMIT;
        if (!ok) break;
        const xx_cpp_eh_try block = {function, (int32_t)e[0], (int32_t)e[1], (int32_t)e[2], (uint32_t)p->handler_count, e[3]};
        for (uint32_t c = 0; ok && c < block.handler_count; c++) {
            uint32_t h[4];
            ok = step(r, 1) && words(m, absolute(r, e[4]) + (x86 ? 16 : 20) * (uint64_t)c, h, 4) && add_catch(r, function, t, h[0], absolute(r, h[1]), h[2] != 0, (int32_t)h[2], absolute(r, h[3]), NULL, 0);
        }
        ok = ok && PUSH(r, tries, block, try_count, try_room, TOTAL_LIMIT);
    }
    ok = ok && make_states(r, function, unwind, states, first_try);
    uint32_t e[4] = {0};
    if (ok && ips) ok = words(m, ip_map, e, 2);
    for (uint32_t i = 0; ok && i < ips; i++) {
        const bool last = i + 1 == ips;
        ok = step(r, 1) && (last || words(m, ip_map + 8 * ((uint64_t)i + 1), e + 2, 2)) && (int32_t)e[1] >= -1 && (int32_t)e[1] < (int32_t)states && in_code(m, m->base + e[0]) &&
             add_piecewise(r, pieces, piece_count, m->base + e[0], last ? 0 : m->base + e[2], (int32_t)e[1], f->first_state);
        e[0] = e[2];
        e[1] = e[3];
    }
    free(unwind);
    if (!ok) return withdraw(p, before, f);
    close_function(p, f);
    return true;
}

/* ---- FuncInfo4 ---- */
/* The compressed numbers: the low bits of the first byte tell the length. */
static bool packed(const xx_cpp_image *m, uint64_t *at, uint32_t *value)
{
    uint64_t v, b;
    if (!number(m, *at, 1, &b)) return false;
    const unsigned size = !(b & 1) ? 1 : !(b & 2) ? 2 : !(b & 4) ? 3 : !(b & 8) ? 4 : 5;
    if (!number(m, *at, size, &v)) return false;
    *value = (uint32_t)(v >> (size == 5 ? 8 : size));
    *at += size;
    return true;
}
static bool reference(const reader *r, uint64_t *at, uint64_t *address)
{
    uint64_t v;
    if (!number(r->image, *at, 4, &v) || !v) return false;
    *at += 4;
    *address = r->image->base + v;
    return true;
}
typedef struct funcinfo4 {
    uint8_t header;
    uint64_t unwind_map, try_map, ip_map;
    bool separated;
} funcinfo4;
enum { FH4_CATCH = 1, FH4_SEPARATED = 2, FH4_BBT = 4, FH4_UNWIND = 8, FH4_TRY = 16, FH4_SYNCHRONOUS = 32, FH4_NOEXCEPT = 64 };
static bool read_header4(const reader *r, uint64_t address, funcinfo4 *info)
{
    uint64_t b;
    uint32_t ignored;
    memset(info, 0, sizeof(*info));
    if (address < r->image->address || in_code(r->image, address) || !number(r->image, address++, 1, &b) || b & 0x80) return false;
    info->header = (uint8_t)b;
    info->separated = (b & FH4_SEPARATED) != 0;
    return (!(b & FH4_BBT) || packed(r->image, &address, &ignored)) && (!(b & FH4_UNWIND) || reference(r, &address, &info->unwind_map)) &&
           (!(b & FH4_TRY) || ((b & FH4_UNWIND) && reference(r, &address, &info->try_map))) && reference(r, &address, &info->ip_map) && (!(b & FH4_CATCH) || packed(r->image, &address, &ignored));
}
/* The states of [begin, end), as numbers of the function `owner`. */
static bool read_ips4(reader *r, const funcinfo4 *info, uint64_t begin, uint64_t end, const xx_cpp_eh_function *owner)
{
    const xx_cpp_image *m = r->image;
    uint64_t at = info->ip_map, place_now = begin;
    uint32_t count, delta, state;
    if (info->separated) {
        uint32_t segments;
        uint64_t segment, map = 0;
        if (!packed(m, &at, &segments) || !segments || segments > 256) return false;
        for (uint32_t i = 0; i < segments; i++) {
            uint64_t found;
            if (!reference(r, &at, &segment) || !reference(r, &at, &found)) return false;
            if (segment == begin) map = found;
        }
        if (!map) return false;
        at = map;
    }
    if (!packed(m, &at, &count) || count > SITE_LIMIT) return false;
    int32_t now = -1;
    for (uint32_t i = 0; i < count; i++) {
        if (!step(r, 1) || !packed(m, &at, &delta) || !packed(m, &at, &state) || state > owner->state_count) return false;
        if (delta > end - place_now || (i && !delta)) return false;
        if (!add_range(r, place_now, place_now + delta, now < 0 ? NONE : owner->first_state + (uint32_t)now)) return false;
        place_now += delta;
        now = (int32_t)state - 1;
    }
    return add_range(r, place_now, end, now < 0 ? NONE : owner->first_state + (uint32_t)now);
}
static bool read_maps4(reader *r, uint32_t function, const funcinfo4 *info)
{
    const xx_cpp_image *m = r->image;
    xx_cpp_eh_program *p = r->out;
    const xx_cpp_eh_function *f = p->functions + function;
    uint32_t states = 0, tries = 0;
    unwind_entry *unwind = NULL;
    uint64_t *starts = NULL, at = info->unwind_map;
    bool ok = !at || (packed(m, &at, &states) && states <= STATE_LIMIT);
    if (ok) {
        unwind = (unwind_entry *)malloc((states + 1) * sizeof(*unwind));
        starts = (uint64_t *)malloc((states + 1) * sizeof(*starts));
        if (!unwind || !starts) r->failed = true, ok = false;
    }
    for (uint32_t s = 0; ok && s < states; s++) {
        uint32_t next, object = 0;
        xx_cpp_eh_handler h = blank(function);
        starts[s] = at;
        ok = step(r, 1) && packed(m, &at, &next) && (next >> 2) <= at - starts[0] + 8;
        if (!ok) break;
        /* The entry to go on with, by the distance of the two; in front of the first: none. */
        const uint64_t target = starts[s] - (next >> 2);
        int32_t to = -1;
        if (!(next >> 2)) ok = false;
        else if (target >= starts[0] && target < starts[s]) {
            uint32_t low = 0, high = s;
            while (low < high) {
                const uint32_t middle = low + (high - low) / 2;
                if (starts[middle] < target) low = middle + 1;
                else high = middle;
            }
            to = (int32_t)low;
            ok = starts[low] == target;
        }
        unwind[s] = (unwind_entry){to, NONE};
        if (!ok || !(next & 3)) continue;
        ok = reference(r, &at, &h.address) && in_code(m, h.address) && ((next & 3) == 3 || packed(m, &at, &object));
        h.plain_destructor = (next & 3) != 3;
        h.by_pointer = (next & 3) == 2;
        h.object = object;
        ok = ok && add_handler(r, h, &unwind[s].handler);
    }
    const uint32_t first_try = (uint32_t)p->try_count;
    at = info->try_map;
    if (ok && at) ok = packed(m, &at, &tries) && tries && tries <= states;
    for (uint32_t t = 0; ok && t < tries; t++) {
        uint32_t low, high, catch_high, count = 0;
        uint64_t list;
        ok = step(r, 1) && packed(m, &at, &low) && packed(m, &at, &high) && packed(m, &at, &catch_high) && low < states && high < states && catch_high < states && try_fits((int32_t)low, (int32_t)high, (int32_t)catch_high, states) &&
             reference(r, &at, &list) && packed(m, &list, &count) && count && count <= TRY_LIMIT;
        if (!ok) break;
        const xx_cpp_eh_try block = {function, (int32_t)low, (int32_t)high, (int32_t)catch_high, (uint32_t)p->handler_count, count};
        for (uint32_t c = 0; ok && c < count; c++) {
            uint64_t b, type = 0, code = 0, resume[2] = {0};
            uint32_t flags = 0, object = 0, away;
            ok = step(r, 1) && number(m, list++, 1, &b) && !(b & 0xc0) && (b >> 4 & 3) != 3 && (!(b & 1) || packed(m, &list, &flags)) && (!(b & 2) || reference(r, &list, &type)) && (!(b & 4) || packed(m, &list, &object)) &&
                 reference(r, &list, &code);
            for (unsigned k = 0; ok && k < (b >> 4 & 3); k++) {
                if (b & 8) ok = reference(r, &list, resume + k);
                else {
                    ok = packed(m, &list, &away);
                    resume[k] = f->begin + away;
                }
                ok = ok && in_code(m, resume[k]);
            }
            ok = ok && add_catch(r, function, t, flags, type, (b & 4) != 0, object, code, resume, b >> 4 & 3);
        }
        ok = ok && PUSH(r, tries, block, try_count, try_room, TOTAL_LIMIT);
    }
    ok = ok && make_states(r, function, unwind, states, first_try);
    free(unwind);
    free(starts);
    return ok;
}
static bool read_funcinfo4(reader *r, uint32_t function, uint64_t address)
{
    xx_cpp_eh_program *p = r->out;
    xx_cpp_eh_function *f = p->functions + function;
    const mark before = marked(p);
    funcinfo4 info;
    if (!read_header4(r, address, &info)) return false;
    open_function(p, f);
    f->format = XX_CPP_EH_FUNCINFO4;
    f->tables = address;
    f->synchronous = (info.header & FH4_SYNCHRONOUS) != 0;
    f->is_noexcept = (info.header & FH4_NOEXCEPT) != 0;
    if (info.header & FH4_CATCH) { /* Its tables are its parent's; what it covers waits for them (join_catches4). */
        close_function(p, f);
        return true;
    }
    bool ok = read_maps4(r, function, &info);
    f->state_count = (uint32_t)p->state_count - f->first_state;
    if (!ok || !read_ips4(r, &info, f->begin, f->end, f)) return withdraw(p, before, f);
    close_function(p, f);
    return true;
}

/* ---- __C_specific_handler ---- */
static int by_value(const void *a, const void *b)
{
    const uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return x < y ? -1 : x > y;
}
static bool read_scopes(reader *r, uint32_t function, uint64_t address)
{
    enum { SCOPES = 4096 };
    const xx_cpp_image *m = r->image;
    xx_cpp_eh_program *p = r->out;
    xx_cpp_eh_function *f = p->functions + function;
    const mark before = marked(p);
    uint32_t count, w[4];
    if (!words(m, address, &count, 1) || !count || count > SCOPES) return false;
    piece *scopes = (piece *)malloc(count * sizeof(*scopes));
    uint64_t *edges = (uint64_t *)malloc(2 * (size_t)count * sizeof(*edges));
    bool ok = scopes && edges;
    if (!ok) r->failed = true;
    open_function(p, f);
    f->format = XX_CPP_EH_SCOPES;
    f->tables = address;
    for (uint32_t i = 0; ok && i < count; i++) {
        xx_cpp_eh_handler h = blank(function);
        uint32_t index;
        ok = words(m, address + 4 + 16 * (uint64_t)i, w, 4);
        if (!ok) break;
        scopes[i] = (piece){m->base + w[0], m->base + w[1]};
        edges[2 * i] = scopes[i].begin;
        edges[2 * i + 1] = scopes[i].end;
        /* The range may lie in a detached part or in another funclet, but it is code. */
        ok = w[0] < w[1] && in_code(m, scopes[i].begin) && in_code(m, scopes[i].end - 1) && (w[3] || w[2] > 1);
        h.kind = w[3] ? XX_CPP_EH_EXCEPT : XX_CPP_EH_FINALLY;
        h.group = i;
        h.address = m->base + (w[3] ? w[3] : w[2]);
        if (w[3] && w[2] <= 1) h.filter_value = (int32_t)w[2];
        else if (w[3]) h.filter = m->base + w[2];
        ok = ok && in_code(m, h.address) && (!h.filter || in_code(m, h.filter)) && add_handler(r, h, &index);
    }
    /* At least the first range is the function's own: else it is some other table. */
    ok = ok && scopes[0].begin >= f->begin && scopes[0].end <= f->end;
    if (ok) qsort(edges, 2 * (size_t)count, sizeof(*edges), by_value);
    for (uint32_t e = 0; ok && e + 1 < 2 * count; e++) {
        xx_cpp_eh_state s = {function, (int32_t)(p->state_count - f->first_state), -1, 0, (uint32_t)p->order_count, 0};
        if (edges[e] == edges[e + 1]) continue;
        ok = step(r, count);
        for (uint32_t i = 0; ok && i < count; i++)
            if (scopes[i].begin <= edges[e] && edges[e] < scopes[i].end) ok = add_order(r, f->first_handler + i);
        s.count = (uint32_t)p->order_count - s.first;
        if (ok && s.count) ok = add_state(r, s) && add_range(r, edges[e], edges[e + 1], (uint32_t)p->state_count - 1);
    }
    free(scopes);
    free(edges);
    if (!ok) return withdraw(p, before, f);
    close_function(p, f);
    return true;
}

/* ---- Itanium: the language-specific data area ---- */
enum { PE_OMIT = 0xff, PE_INDIRECT = 0x80 };
/* A pointer in one of the encodings of DWARF; *where is the place it was read
 * through, 0 when it stood there itself. 0 stays 0. */
static bool encoded(const reader *r, uint8_t encoding, uint64_t *at, uint64_t base, uint64_t *value, uint64_t *where)
{
    static const uint8_t sizes[16] = {0, 0, 2, 4, 8, 0, 0, 0, 0, 0, 2, 4, 8, 0, 0, 0};
    const xx_cpp_image *m = r->image;
    const uint64_t from = *at, mask = m->pointer_size == 4 ? UINT32_MAX : UINT64_MAX;
    const unsigned form = encoding & 15, size = form ? sizes[form] : m->pointer_size;
    if (where) *where = 0;
    if (form == 1) {
        if (!uleb(m, at, value)) return false;
    } else if (form == 9) {
        int64_t v;
        if (!sleb(m, at, &v)) return false;
        *value = (uint64_t)v;
    } else {
        if (!size || !number(m, from, size, value)) return false;
        *at += size;
        if (form >= 8 && size < 8 && *value >> (8 * size - 1)) *value |= ~UINT64_C(0) << (8 * size);
    }
    if (!*value) return true;
    switch (encoding & 0x70) {
        case 0x00: break;
        case 0x10: *value += from; break;
        case 0x30:
            if (!r->source || !r->source->data_base) return false;
            *value += r->source->data_base;
            break;
        case 0x40: *value += base; break;
        default: return false;
    }
    *value &= mask;
    if (encoding & PE_INDIRECT) {
        size_t unused;
        if (*value < m->address || *value - m->address >= m->size) return false;
        if (where) *where = *value;
        if (!place(m, *value, m->pointer_size, &unused) || !number(m, *value, m->pointer_size, value)) *value = 0; /* The loader fills it in. */
    }
    return true;
}
static const char *outside_name(const reader *r, uint64_t address)
{
    return address && r->source && r->source->name_at ? r->source->name_at(r->source->context, address) : NULL;
}
/* "_ZTI3Err" of a symbol: "3Err". */
static const char *type_of_symbol(const char *name)
{
    const char *at = name ? strstr(name, "_ZTI") : NULL;
    return at && at[4] ? at + 4 : NULL;
}
static bool itanium_type(const reader *r, uint64_t type, uint64_t slot, xx_cpp_eh_handler *h)
{
    const xx_cpp_image *m = r->image;
    uint64_t text;
    h->type = type ? type : slot;
    h->type_name = NULL;
    if (type && number(m, type + m->pointer_size, m->pointer_size, &text) && text && !in_code(m, text)) {
        h->type_name = name_at(m, text);
        /* A leading * says: compare by address only. */
        if (h->type_name && *h->type_name == '*') h->type_name = h->type_name[1] ? h->type_name + 1 : NULL;
    }
    if (!h->type_name) h->type_name = type_of_symbol(outside_name(r, slot));
    if (!h->type_name) h->type_name = type_of_symbol(outside_name(r, type));
    return true;
}
typedef struct lsda {
    uint64_t type_base, actions, actions_end;
    uint8_t type_encoding;
} lsda;
/* The entry of a type of another module, which GCC's start-up code fills in: the
 * file has the address of the import's slot there, and the loaded bytes are not
 * known. */
static bool imported_entry(const xx_cpp_image *m, uint64_t entry, uint64_t *slot)
{
    size_t unused;
    const unsigned size = m->pointer_size;
    if (entry < m->address || entry - m->address > m->size || size > m->size - (entry - m->address) || place(m, entry, size, &unused)) return false;
    *slot = 0;
    for (unsigned i = 0; i < size; i++) *slot |= (uint64_t)m->data[entry - m->address + (m->big_endian ? size - 1 - i : i)] << (8 * i);
    return *slot >= m->address && *slot - m->address < m->size;
}
static bool read_actions(reader *r, uint32_t function, const lsda *l, uint64_t pad, uint64_t action, uint32_t group)
{
    static const uint8_t sizes[16] = {0, 0, 2, 4, 8, 0, 0, 0, 0, 0, 2, 4, 8, 0, 0, 0};
    const xx_cpp_image *m = r->image;
    const xx_cpp_eh_function *f = r->out->functions + function;
    uint64_t at = l->actions + action - 1;
    for (unsigned n = 0; n < CHAIN_LIMIT; n++) {
        xx_cpp_eh_handler h = blank(function);
        int64_t filter = 0, next = 0;
        uint32_t index = NONE;
        if (action) {
            if (at < l->actions || at >= l->actions_end || !sleb(m, &at, &filter)) return false;
            const uint64_t from = at;
            if (!sleb(m, &at, &next)) return false;
            at = from + (uint64_t)next;
        }
        h.address = pad;
        h.selector = filter;
        if (filter > 0) {
            const unsigned size = l->type_encoding == PE_OMIT ? 0 : l->type_encoding & 15 ? sizes[l->type_encoding & 15] : m->pointer_size;
            uint64_t entry = l->type_base - (uint64_t)filter * size, type, slot;
            if (!size || filter > (1 << 24) || entry < l->actions || entry >= l->type_base) return false;
            if (!(l->type_encoding & 0x7f) && imported_entry(m, entry, &slot)) type = 0;
            else if (!encoded(r, l->type_encoding, &entry, 0, &type, &slot)) return false;
            h.kind = XX_CPP_EH_CATCH;
            h.group = group;
            if ((type || slot) && !itanium_type(r, type, slot, &h)) return false;
        } else if (filter < 0) {
            h.kind = XX_CPP_EH_SPECIFICATION;
            h.group = group;
            if (l->type_encoding == PE_OMIT || filter < -(1 << 24)) return false;
        }
        for (uint32_t i = f->first_handler; i < r->out->handler_count && index == NONE; i++) {
            if (!step(r, 1)) return false;
            if (r->out->handlers[i].address == pad && r->out->handlers[i].selector == filter) index = i;
        }
        if (index == NONE && !add_handler(r, h, &index)) return false;
        if (!add_order(r, index)) return false;
        if (!action || !next) return true;
    }
    return false;
}
static bool read_lsda(reader *r, uint32_t function, uint64_t address)
{
    const xx_cpp_image *m = r->image;
    xx_cpp_eh_program *p = r->out;
    xx_cpp_eh_function *f = p->functions + function;
    const mark before = marked(p);
    uint64_t at = address, b, pads = f->begin, length, sites_end, covered = f->begin;
    uint32_t terminate = NONE;
    lsda l = {0};
    if (f->end <= f->begin || !number(m, at++, 1, &b)) return false;
    if (b != PE_OMIT && !encoded(r, (uint8_t)b, &at, f->begin, &pads, NULL)) return false;
    if (!number(m, at++, 1, &b)) return false;
    l.type_encoding = (uint8_t)b;
    if (b != PE_OMIT) {
        if (!uleb(m, &at, &length) || length > m->size) return false;
        l.type_base = at + length;
    }
    if (!number(m, at++, 1, &b) || (b & 0xf0) || !uleb(m, &at, &length) || length > m->size) return false;
    const uint8_t site_encoding = (uint8_t)b;
    sites_end = l.actions = at + length;
    l.actions_end = b = m->address + m->size;
    if (l.type_encoding != PE_OMIT) {
        if (l.type_base < sites_end || l.type_base > l.actions_end) return false;
        l.actions_end = l.type_base;
    }
    open_function(p, f);
    f->format = XX_CPP_EH_LSDA;
    f->tables = address;
    bool ok = true;
    for (unsigned n = 0; ok && at < sites_end; n++) {
        uint64_t begin, size, pad, action;
        uint32_t state = NONE;
        ok = n < SITE_LIMIT && step(r, 1) && encoded(r, site_encoding, &at, 0, &begin, NULL) && encoded(r, site_encoding, &at, 0, &size, NULL) && encoded(r, site_encoding, &at, 0, &pad, NULL) && uleb(m, &at, &action) &&
             at <= sites_end && begin <= f->end - f->begin && size <= f->end - f->begin - begin && f->begin + begin >= covered && action <= m->size;
        if (!ok) break;
        begin += f->begin;
        if (begin > covered) {
            /* No entry: an exception from there ends the program. */
            if (terminate == NONE) {
                xx_cpp_eh_handler h = blank(function);
                uint32_t index;
                xx_cpp_eh_state s = {function, -1, -1, 0, (uint32_t)p->order_count, 1};
                h.kind = XX_CPP_EH_TERMINATE;
                ok = add_handler(r, h, &index) && add_order(r, index) && add_state(r, s);
                terminate = (uint32_t)p->state_count - 1;
            }
            ok = ok && add_range(r, covered, begin, terminate);
        }
        if (!ok) break;
        if (pad) {
            pad += pads;
            ok = in_code(m, pad);
            for (uint32_t i = f->first_state; ok && i < p->state_count && state == NONE; i++) {
                ok = step(r, 1);
                if (p->states[i].landing_pad == pad && p->states[i].number == (int32_t)action) state = i;
            }
            if (ok && state == NONE) {
                xx_cpp_eh_state s = {function, (int32_t)action, -1, pad, (uint32_t)p->order_count, 0};
                ok = read_actions(r, function, &l, pad, action, (uint32_t)(p->state_count - f->first_state));
                s.count = (uint32_t)p->order_count - s.first;
                state = (uint32_t)p->state_count;
                ok = ok && add_state(r, s);
            }
        }
        ok = ok && add_range(r, begin, begin + size, state);
        covered = begin + size;
    }
    ok = ok && at == sites_end;
    if (ok && covered < f->end) {
        if (terminate == NONE) {
            xx_cpp_eh_handler h = blank(function);
            uint32_t index;
            xx_cpp_eh_state s = {function, -1, -1, 0, (uint32_t)p->order_count, 1};
            h.kind = XX_CPP_EH_TERMINATE;
            ok = add_handler(r, h, &index) && add_order(r, index) && add_state(r, s);
            terminate = (uint32_t)p->state_count - 1;
        }
        ok = ok && add_range(r, covered, f->end, terminate);
    }
    if (!ok) return withdraw(p, before, f);
    close_function(p, f);
    return true;
}

/* ---- the exception directory of a PE image ---- */
typedef struct entry {
    uint64_t begin, end, personality, data;
    uint32_t function; /* In the result, or NONE. */
    bool chained;      /* x64: goes on with another record's function. */
} entry;
static bool add_function(reader *r, const entry *e, uint32_t *index)
{
    xx_cpp_eh_function f = {.begin = e->begin, .end = e->end, .personality = e->personality, .tables = e->data, .parent = NONE, .parent_handler = NONE};
    *index = (uint32_t)r->out->function_count;
    return PUSH(r, functions, f, function_count, function_room, FUNCTION_LIMIT);
}
static bool x64_entry(const xx_cpp_image *m, uint64_t at, entry *e)
{
    uint32_t w[3];
    if (!words(m, at, w, 3) || w[0] >= w[1]) return false;
    e->begin = m->base + w[0];
    e->end = m->base + w[1];
    uint64_t info = m->base + (w[2] & ~UINT32_C(1)), head;
    /* A continued record has its function's handler only at the end of the chain. */
    for (unsigned depth = 0; depth < 32; depth++) {
        if (w[2] & 1 || !number(m, info, 4, &head) || (head & 7) < 1 || (head & 7) > 3) return true;
        const unsigned flags = (unsigned)head >> 3 & 31;
        const uint64_t behind = info + 4 + 2 * (((head >> 16 & 0xff) + 1) & ~UINT64_C(1));
        if (flags & 4) {
            if (!words(m, behind, w, 3)) return true;
            info = m->base + w[2];
            e->chained = true;
            continue;
        }
        if (!(flags & 3) || !number(m, behind, 4, &head) || !head) return true;
        e->personality = m->base + head;
        e->data = behind + 4;
        return true;
    }
    return true;
}
static bool arm64_entry(const xx_cpp_image *m, uint64_t at, entry *e)
{
    uint32_t w[2];
    uint64_t head, more = 0;
    if (!words(m, at, w, 2) || !w[0]) return false;
    e->begin = m->base + w[0];
    if (w[1] & 3) {
        e->end = e->begin + 4 * (uint64_t)(w[1] >> 2 & 0x7ff);
        return e->end > e->begin;
    }
    uint64_t info = m->base + w[1];
    if (!number(m, info, 4, &head)) return false;
    e->end = e->begin + 4 * (head & 0x3ffff);
    uint64_t epilogs = head >> 22 & 31, codes = head >> 27 & 31;
    info += 4;
    if (!epilogs && !codes) {
        if (!number(m, info, 4, &more)) return false;
        epilogs = more & 0xffff;
        codes = more >> 16 & 0xff;
        info += 4;
    }
    if (!(head >> 21 & 1)) info += 4 * epilogs;
    info += 4 * codes;
    if (head >> 20 & 1 && number(m, info, 4, &head) && head) {
        e->personality = m->base + head;
        e->data = info + 4;
    }
    return e->end > e->begin;
}
static int by_begin(const void *a, const void *b)
{
    const entry *x = (const entry *)a, *y = (const entry *)b;
    return x->begin < y->begin ? -1 : x->begin > y->begin;
}
/* One routine that reads tables, and how many of its functions fit each form. */
typedef struct routine {
    uint64_t address;
    uint32_t fits[5], cookies;
} routine;
/* Reads one function in one of the forms. */
static bool read_as(reader *r, uint32_t function, xx_cpp_eh_format format, uint64_t data, const piece *pieces, size_t count)
{
    uint64_t word;
    switch (format) {
        case XX_CPP_EH_FUNCINFO: return number(r->image, data, 4, &word) && word && read_funcinfo(r, function, r->image->base + word, pieces, count);
        case XX_CPP_EH_FUNCINFO4: return number(r->image, data, 4, &word) && word && read_funcinfo4(r, function, r->image->base + word);
        case XX_CPP_EH_SCOPES: return read_scopes(r, function, data);
        case XX_CPP_EH_LSDA: return read_lsda(r, function, data);
        default: return false;
    }
}
/* The catch funclets of FuncInfo4 have an ip map of their own. */
static void join_catches4(reader *r)
{
    xx_cpp_eh_program *p = r->out;
    for (size_t i = 0; i < p->function_count; i++) {
        xx_cpp_eh_function *f = p->functions + i;
        const mark before = marked(p);
        funcinfo4 info;
        if (f->format != XX_CPP_EH_FUNCINFO4 || f->parent == NONE || f->state_count || !read_header4(r, f->tables, &info) || !(info.header & FH4_CATCH)) continue;
        const xx_cpp_eh_function *parent = p->functions + f->parent;
        if (parent->format != XX_CPP_EH_FUNCINFO4) continue;
        f->first_range = (uint32_t)p->range_count;
        if (read_ips4(r, &info, f->begin, f->end, parent)) f->range_count = (uint32_t)p->range_count - f->first_range;
        else (void)withdraw(p, before, f);
    }
}
typedef struct code_of {
    uint64_t address;
    uint32_t handler;
} code_of;
static int by_code(const void *a, const void *b)
{
    const code_of *x = (const code_of *)a, *y = (const code_of *)b;
    if (x->address != y->address) return x->address < y->address ? -1 : 1;
    return x->handler < y->handler ? -1 : x->handler > y->handler;
}
/* Funclets that have records of their own go to the function whose tables name them. */
static bool join_funclets(reader *r)
{
    xx_cpp_eh_program *p = r->out;
    code_of *codes = (code_of *)malloc((p->handler_count + 1) * sizeof(*codes));
    size_t count = 0;
    if (!codes) {
        r->failed = true;
        return false;
    }
    for (size_t i = 0; i < p->handler_count; i++) {
        const xx_cpp_eh_handler *h = p->handlers + i;
        const xx_cpp_eh_format format = p->functions[h->function].format;
        if ((format == XX_CPP_EH_FUNCINFO || format == XX_CPP_EH_FUNCINFO4 || h->kind == XX_CPP_EH_FINALLY) && !h->plain_destructor && h->address) codes[count++] = (code_of){h->address, (uint32_t)i};
    }
    qsort(codes, count, sizeof(*codes), by_code);
    for (size_t i = 0; i < p->function_count; i++) {
        size_t low = 0, high = count;
        while (low < high) {
            const size_t middle = low + (high - low) / 2;
            if (codes[middle].address < p->functions[i].begin) low = middle + 1;
            else high = middle;
        }
        /* Several where the linker made one of equal funclets. */
        for (; low < count && codes[low].address == p->functions[i].begin; low++)
            if (p->handlers[codes[low].handler].function != i) {
                p->functions[i].parent = p->handlers[codes[low].handler].function;
                p->functions[i].parent_handler = codes[low].handler;
                break;
            }
    }
    free(codes);
    /* To the outermost: a handler inside a handler has the same tables or its parent's. */
    for (size_t i = 0; i < p->function_count; i++)
        for (unsigned n = 0; n < 64 && p->functions[i].parent != NONE; n++) {
            const uint32_t next = p->functions[p->functions[i].parent].parent;
            if (next == NONE || next == i) break;
            p->functions[i].parent = next;
        }
    return true;
}
static bool read_pdata(reader *r)
{
    static const xx_cpp_eh_format forms[] = {XX_CPP_EH_FUNCINFO, XX_CPP_EH_SCOPES, XX_CPP_EH_LSDA, XX_CPP_EH_FUNCINFO4};
    enum { ROUTINES = 256 };
    const xx_cpp_image *m = r->image;
    const bool arm = r->source->table == XX_CPP_EH_PDATA_ARM64;
    size_t total = (size_t)((r->source->size < m->size ? r->source->size : m->size) / (arm ? 8 : 12)), count = 0;
    if (total > FUNCTION_LIMIT) total = FUNCTION_LIMIT;
    entry *entries = (entry *)calloc(total + 1, sizeof(*entries));
    piece *pieces = (piece *)malloc((total + 1) * sizeof(*pieces));
    routine *routines = (routine *)calloc(ROUTINES, sizeof(*routines));
    size_t routine_count = 0;
    bool ok = entries && pieces && routines;
    if (!ok) r->failed = true;
    for (size_t i = 0; ok && i < total; i++) {
        entry e = {0, 0, 0, 0, NONE, false};
        if ((arm ? arm64_entry : x64_entry)(m, r->source->address + i * (arm ? 8 : 12), &e) && in_code(m, e.begin)) entries[count++] = e;
    }
    if (ok) qsort(entries, count, sizeof(*entries), by_begin);
    /* A function whose prologue is in several steps has a record for each part. */
    size_t kept = 0;
    for (size_t i = 0; ok && i < count; i++) {
        if (kept && entries[i].chained && entries[i].begin == entries[kept - 1].end && entries[i].personality == entries[kept - 1].personality) entries[kept - 1].end = entries[i].end;
        else entries[kept++] = entries[i];
    }
    count = kept;
    for (size_t i = 0; ok && i < count; i++) pieces[i] = (piece){entries[i].begin, entries[i].end};
    /* First what each routine's tables look like, then every function in the
     * form of its routine: a single table can look like another by chance. */
    for (size_t i = 0; ok && i < count; i++) {
        size_t k = 0;
        uint32_t function;
        uint64_t word;
        if (!entries[i].personality) continue;
        while (k < routine_count && routines[k].address != entries[i].personality) k++;
        if (k == ROUTINES) continue;
        if (k == routine_count) routines[routine_count++].address = entries[i].personality;
        if (routines[k].fits[XX_CPP_EH_UNKNOWN] >= 64) continue;
        routines[k].fits[XX_CPP_EH_UNKNOWN]++;
        /* /GS's check has the cookie's place in the frame as its data, a small number. */
        if (number(m, entries[i].data, 4, &word) && (uint32_t)word + 0x1000u < 0x2000u) routines[k].cookies++;
        const mark before = marked(r->out);
        if (!(ok = add_function(r, entries + i, &function))) break;
        for (size_t f = 0; f < sizeof(forms) / sizeof(*forms) && !r->failed; f++)
            if (read_as(r, function, forms[f], entries[i].data, pieces, count)) {
                routines[k].fits[forms[f]]++;
                (void)withdraw(r->out, before, r->out->functions + function);
            }
        r->out->function_count--;
        ok = !r->failed;
    }
    for (size_t i = 0; ok && i < count; i++) {
        size_t k = 0;
        xx_cpp_eh_format best = XX_CPP_EH_UNKNOWN;
        if (!entries[i].personality) continue;
        while (k < routine_count && routines[k].address != entries[i].personality) k++;
        if (k == routine_count) continue;
        for (size_t f = 0; f < sizeof(forms) / sizeof(*forms); f++)
            if (routines[k].fits[forms[f]] > (best ? routines[k].fits[best] : 0)) best = forms[f];
        if (!best && routines[k].cookies) continue; /* It only looks at the stack. */
        if (!(ok = add_function(r, entries + i, &entries[i].function))) break;
        if (best == XX_CPP_EH_FUNCINFO) {
            /* A function and its funclets have the same FuncInfo: once is enough. */
            uint64_t word;
            uint32_t same = NONE;
            if (!number(m, entries[i].data, 4, &word)) continue;
            /* They stand near each other: the first 64 records before it are looked at. */
            for (size_t back = 0; back < 64 && back < entries[i].function && same == NONE; back++) {
                const uint32_t other = entries[i].function - 1 - (uint32_t)back;
                if (r->out->functions[other].format == XX_CPP_EH_FUNCINFO && r->out->functions[other].tables == m->base + word) same = other;
            }
            if (same != NONE) {
                xx_cpp_eh_function *f = r->out->functions + entries[i].function;
                f->parent = r->out->functions[same].parent != NONE ? r->out->functions[same].parent : same;
                f->format = XX_CPP_EH_FUNCINFO;
                f->version = r->out->functions[same].version;
                f->tables = m->base + word;
                continue;
            }
        }
        (void)read_as(r, entries[i].function, best, entries[i].data, pieces, count);
        ok = !r->failed;
    }
    free(entries);
    free(pieces);
    free(routines);
    if (!ok || !join_funclets(r)) return false;
    /* The first record that names a FuncInfo may be a funclet's, laid out in
     * front of its function: then the two change places. */
    for (size_t i = 0; i < r->out->function_count; i++) {
        xx_cpp_eh_function *f = r->out->functions + i;
        if (f->format != XX_CPP_EH_FUNCINFO || f->parent != NONE || !f->handler_count) continue;
        bool funclet = false;
        for (uint32_t h = 0; h < f->handler_count && !funclet; h++) funclet = r->out->handlers[f->first_handler + h].address == f->begin;
        for (size_t k = i + 1; funclet && k < r->out->function_count && k < i + 256; k++) {
            xx_cpp_eh_function *g = r->out->functions + k;
            bool other = false;
            if (g->tables != f->tables || g->format != XX_CPP_EH_FUNCINFO) continue;
            for (uint32_t h = 0; h < f->handler_count && !other; h++) other = r->out->handlers[f->first_handler + h].address == g->begin;
            if (other) continue;
            const xx_cpp_eh_function was = *f;
            *f = *g;
            f->parent = (uint32_t)k;
            f->begin = was.begin;
            f->end = was.end;
            *g = (xx_cpp_eh_function){.begin = g->begin, .end = g->end, .personality = was.personality, .tables = was.tables, .format = was.format, .version = was.version, .parent = NONE, .parent_handler = NONE,
                                      .is_noexcept = was.is_noexcept, .synchronous = was.synchronous, .first_handler = was.first_handler, .handler_count = was.handler_count, .first_state = was.first_state,
                                      .state_count = was.state_count, .first_try = was.first_try, .try_count = was.try_count, .first_range = was.first_range, .range_count = was.range_count};
            for (uint32_t h = 0; h < was.handler_count; h++) r->out->handlers[was.first_handler + h].function = (uint32_t)k;
            for (uint32_t h = 0; h < was.state_count; h++) r->out->states[was.first_state + h].function = (uint32_t)k;
            for (uint32_t h = 0; h < was.try_count; h++) r->out->tries[was.first_try + h].function = (uint32_t)k;
            for (size_t other_one = 0; other_one < r->out->function_count; other_one++)
                if (r->out->functions[other_one].parent == i) r->out->functions[other_one].parent = (uint32_t)k;
            r->out->functions[k].parent = NONE;
            funclet = false;
        }
    }
    if (!join_funclets(r)) return false;
    join_catches4(r);
    return !r->failed;
}

/* ---- .eh_frame and __unwind_info ---- */
static bool read_frames(reader *r)
{
    const xx_cpp_image *m = r->image;
    const uint64_t mask = m->pointer_size == 4 ? UINT32_MAX : UINT64_MAX;
    size_t at, size = (size_t)r->source->size;
    if (r->source->size > m->size || !place(m, r->source->address, 1, &at) || size > m->size - at) return r->out->damaged = true;
    const xx_qcfi_section section = {m->data + at, size, r->source->address, 0, r->source->data_base, (uint8_t)m->pointer_size, m->big_endian, true};
    xx_qcfi_index index;
    const xx_qcfi_status status = xx_qcfi_open(&section, FUNCTION_LIMIT, &index);
    if (status != XX_QCFI_OK) {
        r->failed = status == XX_QCFI_OOM;
        r->out->damaged = true;
        return !r->failed;
    }
    for (size_t i = 0; i < index.fde_count && !r->failed; i++) {
        const xx_qcfi_fde *d = index.fdes + i;
        entry e = {d->begin & mask, d->end & mask, 0, d->lsda & mask, NONE, false};
        uint32_t function;
        if (!d->has_lsda || !in_code(m, e.begin) || e.end <= e.begin) continue;
        if (d->lsda_indirect && !number(m, e.data, m->pointer_size, &e.data)) continue;
        if (d->cie_index < index.cie_count) e.personality = index.cies[d->cie_index].personality & mask;
        if (!add_function(r, &e, &function)) break;
        (void)read_lsda(r, function, e.data);
    }
    xx_qcfi_close(&index);
    return !r->failed;
}
static bool read_compact(reader *r)
{
    const xx_cpp_image *m = r->image;
    const uint64_t at = r->source->address;
    uint32_t head[7], w[3], last[3];
    uint64_t *starts = NULL;
    size_t start_count = 0, room = 0;
    if (!words(m, at, head, 7) || head[0] != 1 || !head[6] || head[6] > FUNCTION_LIMIT || !words(m, at + head[5] + 12 * ((uint64_t)head[6] - 1), last, 3)) return r->out->damaged = true;
    /* Where functions begin, for their ends. */
    for (uint32_t i = 0; i + 1 < head[6]; i++) {
        uint32_t kind[1], page[2];
        if (!words(m, at + head[5] + 12 * (uint64_t)i, w, 3)) break;
        if (!w[1] || !words(m, at + w[1], kind, 1) || !words(m, at + w[1] + 4, page, 1)) continue;
        const uint32_t first = page[0] & 0xffff, count = page[0] >> 16;
        for (uint32_t k = 0; k < count; k++) {
            uint32_t v;
            if (!step(r, 1) || !words(m, at + w[1] + first + (kind[0] == 2 ? 8 : 4) * (uint64_t)k, &v, 1)) break;
            if (start_count == room) {
                uint64_t *grown = (uint64_t *)realloc(starts, (room ? room * 2 : 256) * sizeof(*grown));
                if (!grown) {
                    free(starts);
                    r->failed = true;
                    return false;
                }
                starts = grown;
                room = room ? room * 2 : 256;
            }
            starts[start_count++] = m->base + (kind[0] == 2 ? v : w[0] + (v & 0xffffff));
        }
    }
    if (start_count) qsort(starts, start_count, sizeof(*starts), by_value);
    if (words(m, at + head[5], w, 3) && w[2] <= last[2])
        for (uint32_t k = w[2]; k + 8 <= last[2] && !r->failed; k += 8) {
            uint32_t v[2], function;
            if (!words(m, at + k, v, 2)) break;
            entry e = {m->base + v[0], m->base + last[0], 0, m->base + v[1], NONE, false};
            size_t low = 0, high = start_count;
            while (low < high) {
                const size_t middle = low + (high - low) / 2;
                if (starts[middle] <= e.begin) low = middle + 1;
                else high = middle;
            }
            if (low < start_count) e.end = starts[low];
            if (!in_code(m, e.begin) || e.end <= e.begin) continue;
            if (!add_function(r, &e, &function)) break;
            (void)read_lsda(r, function, e.data);
        }
    free(starts);
    return !r->failed;
}

/* ---- all ---- */
static int by_function(const void *a, const void *b)
{
    const xx_cpp_eh_function *x = (const xx_cpp_eh_function *)a, *y = (const xx_cpp_eh_function *)b;
    return x->begin < y->begin ? -1 : x->begin > y->begin;
}
static bool sound(const xx_cpp_image *m) { return m && m->data && m->size && (m->pointer_size == 4 || m->pointer_size == 8); }
bool xx_cpp_eh_read(const xx_cpp_image *image, const xx_cpp_eh_source *source, xx_cpp_eh_program *program)
{
    reader r = {.image = image, .source = source, .out = program, .work = WORK_LIMIT};
    bool ok = true;
    memset(program, 0, sizeof(*program));
    if (!sound(image) || !source) return false;
    switch (source->table) {
        case XX_CPP_EH_PDATA_X64:
        case XX_CPP_EH_PDATA_ARM64: ok = image->pointer_size != 8 || read_pdata(&r); break;
        case XX_CPP_EH_FRAMES: ok = read_frames(&r); break;
        case XX_CPP_EH_COMPACT: ok = read_compact(&r); break;
        default: break;
    }
    if (r.failed || !ok) {
        xx_cpp_eh_free(program);
        return false;
    }
    bool sorted = true;
    for (size_t i = 1; i < program->function_count && sorted; i++) sorted = program->functions[i - 1].begin <= program->functions[i].begin;
    if (!sorted) {
        /* Only frame tables are out of order, and they have no parents. */
        for (size_t i = 0; i < program->function_count; i++) program->functions[i].parent_handler = (uint32_t)i;
        qsort(program->functions, program->function_count, sizeof(*program->functions), by_function);
        for (size_t i = 0; i < program->function_count; i++) {
            const xx_cpp_eh_function *f = program->functions + i;
            for (uint32_t k = 0; k < f->handler_count; k++) program->handlers[f->first_handler + k].function = (uint32_t)i;
            for (uint32_t k = 0; k < f->state_count; k++) program->states[f->first_state + k].function = (uint32_t)i;
            program->functions[i].parent_handler = NONE;
        }
    }
    return true;
}
bool xx_cpp_eh_add_funcinfo(const xx_cpp_image *image, uint64_t address, uint64_t begin, uint64_t end, xx_cpp_eh_program *program, bool *added)
{
    reader r = {.image = image, .out = program, .work = WORK_LIMIT};
    uint32_t function;
    const entry e = {begin, end, 0, address, NONE, false};
    *added = false;
    if (!sound(image)) return false;
    /* The arrays' rooms are not kept between calls: at least what they hold. */
    r.function_room = program->function_count;
    r.handler_room = program->handler_count;
    r.state_room = program->state_count;
    r.order_room = program->order_count;
    r.try_room = program->try_count;
    r.range_room = program->range_count;
    const piece all = {begin, end};
    if (!add_function(&r, &e, &function)) return !r.failed;
    *added = read_funcinfo(&r, function, address, &all, 1);
    if (!*added) program->function_count--;
    return !r.failed;
}
uint64_t xx_cpp_eh_x86_stub(const xx_cpp_image *image, uint64_t address)
{
    size_t at;
    if (!sound(image) || image->pointer_size != 4 || !in_code(image, address)) return 0;
    for (unsigned i = 0; i < 80 && place(image, address + i, 10, &at); i++) {
        uint64_t info, magic;
        if (image->data[at] != 0xb8 || (image->data[at + 5] != 0xe9 && (image->data[at + 5] != 0xff || image->data[at + 6] != 0x25))) continue;
        if (number(image, address + i + 1, 4, &info) && number(image, info, 4, &magic) && (magic & 0x1fffffff) - 0x19930520u <= 2u) return info;
    }
    return 0;
}
void xx_cpp_eh_free(xx_cpp_eh_program *p)
{
    if (!p) return;
    free(p->functions);
    free(p->handlers);
    free(p->states);
    free(p->order);
    free(p->tries);
    free(p->ranges);
    memset(p, 0, sizeof(*p));
}
const xx_cpp_eh_function *xx_cpp_eh_at(const xx_cpp_eh_program *p, uint64_t address)
{
    size_t low = 0, high = p ? p->function_count : 0;
    while (low < high) {
        const size_t middle = low + (high - low) / 2;
        if (p->functions[middle].begin <= address) low = middle + 1;
        else high = middle;
    }
    return low && (address < p->functions[low - 1].end || address == p->functions[low - 1].begin) ? p->functions + low - 1 : NULL;
}

/* ---- throw ---- */
bool xx_cpp_throw_read(const xx_cpp_image *image, uint64_t address, xx_cpp_throw *t)
{
    reader r = {.image = image};
    uint32_t w[4], count;
    memset(t, 0, sizeof(*t));
    if (!sound(image) || address % 4 || in_code(image, address) || !words(image, address, w, 4) || w[0] & ~UINT32_C(0x1f) || !w[3]) return false;
    t->address = address;
    t->attributes = w[0];
    t->destructor = absolute(&r, w[1]);
    const uint64_t list = absolute(&r, w[3]);
    if ((t->destructor && !in_code(image, t->destructor)) || (w[2] && !in_code(image, absolute(&r, w[2]))) || in_code(image, list) || !words(image, list, &count, 1) || !count || count > 1024) return false;
    for (uint32_t i = 0; i < count; i++) {
        uint32_t c[7], where;
        xx_cpp_thrown_type y = {0};
        if (!words(image, list + 4 + 4 * (uint64_t)i, &where, 1) || !where || !words(image, absolute(&r, where), c, 7) || c[0] & ~UINT32_C(0x1f)) return false;
        y.properties = c[0];
        y.type = absolute(&r, c[1]);
        y.member = (int32_t)c[2];
        y.table = (int32_t)c[3];
        y.inside = (int32_t)c[4];
        y.size = c[5];
        y.copy = absolute(&r, c[6]);
        if (!ms_type(&r, y.type, &y.type_name) || (y.copy && !in_code(image, y.copy))) return false;
        if (i < sizeof(t->types) / sizeof(*t->types)) t->types[t->type_count++] = y;
    }
    return true;
}
