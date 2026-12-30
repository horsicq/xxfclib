/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT */
#include "xxfclib/formats/executable/cpp/xx_cpp_old_classes.h"
#include <stdlib.h>
#include <string.h>

enum {
    NAME_LIMIT = 1024,
    HOLE_LIMIT = 16,
    PART_LIMIT = 4096,     /* Words from a class's first table to its last. */
    BASE_LIMIT = 256,      /* Bases of one class. */
    SLOT_LIMIT = 4096,     /* Functions of one table. */
    TYPE_LIMIT = 1 << 18,  /* Of one program; so many tables, too. */
    TOTAL_LIMIT = 1 << 21  /* Bases, and slots, of all of them together. */
};
#define NO_TYPE UINT32_MAX
#define PLACE_LIMIT UINT32_C(0x40000000)

typedef struct reader {
    const xx_cpp_image *image;
    xx_cpp_classes *out;
    size_t type_room, base_room, vtable_room, slot_room;
    bool failed; /* Out of memory. */
} reader;

static bool grow(reader *r, void **items, size_t count, size_t *room, size_t element)
{
    if (count < *room) return true;
    const size_t wanted = *room ? *room * 2 : 64;
    void *grown = wanted <= SIZE_MAX / element ? realloc(*items, wanted * element) : NULL;
    if (!grown) {
        r->failed = true;
        return false;
    }
    *items = grown;
    *room = wanted;
    return true;
}
static bool in_code(const xx_cpp_image *m, uint64_t address)
{
    for (size_t i = 0; i < m->code_count; i++)
        if (address >= m->code[i].address && address - m->code[i].address < m->code[i].size) return true;
    return false;
}
static bool place(const xx_cpp_image *m, uint64_t address, size_t size, size_t *at)
{
    if (address < m->address || address - m->address >= m->size || m->size - (size_t)(address - m->address) < size) return false;
    *at = (size_t)(address - m->address);
    for (size_t i = 0; m->valid && i < size; i++)
        if (!m->valid[*at + i]) return false;
    return true;
}
static bool number(const xx_cpp_image *m, uint64_t address, unsigned size, uint32_t *value)
{
    size_t at;
    if (!place(m, address, size, &at)) return false;
    *value = 0;
    for (unsigned i = 0; i < size; i++) *value |= (uint32_t)m->data[at + i] << (8 * i);
    return true;
}
/* A NUL-terminated name of a class in the source's spelling; its length, or 0. */
static size_t name_at(const xx_cpp_image *m, uint64_t address, const char **text)
{
    size_t at, n = 0;
    if (!place(m, address, 1, &at)) return 0;
    const uint8_t *const p = m->data + at;
    const size_t left = m->size - at;
    if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || *p == '_' || *p == '$' || *p == '@')) return 0;
    for (; n < left && n < NAME_LIMIT && (!m->valid || m->valid[at + n]) && p[n]; n++)
        if (p[n] < ' ' || p[n] > '~') return 0;
    if (n >= left || n >= NAME_LIMIT || (m->valid && !m->valid[at + n])) return 0;
    *text = (const char *)p;
    return n;
}
static uint32_t type_at(const xx_cpp_classes *c, uint64_t address)
{
    size_t low = 0, high = c->type_count;
    while (low < high) {
        const size_t middle = low + (high - low) / 2;
        if (c->types[middle].address == address) return (uint32_t)middle;
        if (c->types[middle].address < address) low = middle + 1;
        else high = middle;
    }
    return NO_TYPE;
}
static bool add_type(reader *r, uint64_t address, const char *name)
{
    xx_cpp_classes *c = r->out;
    if (c->type_count >= TYPE_LIMIT || !grow(r, (void **)&c->types, c->type_count, &r->type_room, sizeof(*c->types))) return false;
    c->types[c->type_count++] = (xx_cpp_type){address, name, 0, 0};
    return true;
}
static bool add_base(reader *r, uint32_t type, bool is_virtual, bool direct, int64_t offset)
{
    xx_cpp_classes *c = r->out;
    if (c->base_count >= TOTAL_LIMIT || !grow(r, (void **)&c->bases, c->base_count, &r->base_room, sizeof(*c->bases))) return false;
    c->bases[c->base_count++] = (xx_cpp_base){type, is_virtual, direct, offset, 0, 0};
    return true;
}
/* A pure function's slot may be 0 (`holes`), but never the last one. */
static bool add_vtable(reader *r, uint64_t address, uint32_t type, int64_t offset, bool holes)
{
    xx_cpp_classes *c = r->out;
    const size_t first = c->slot_count;
    size_t kept = 0;
    uint32_t value;
    for (size_t i = 0; i < SLOT_LIMIT && c->slot_count < TOTAL_LIMIT; i++) {
        if (!number(r->image, address + 4 * i, 4, &value) || (value && type_at(c, value) != NO_TYPE) || !(in_code(r->image, value) || (holes && !value && i - kept < HOLE_LIMIT))) break;
        if (!grow(r, (void **)&c->slots, c->slot_count, &r->slot_room, sizeof(*c->slots))) return false;
        c->slots[c->slot_count++] = value;
        if (value) kept = i + 1;
    }
    c->slot_count = first + kept;
    if (!kept) return true;
    if (c->vtable_count >= TYPE_LIMIT || !grow(r, (void **)&c->vtables, c->vtable_count, &r->vtable_room, sizeof(*c->vtables))) return false;
    c->vtables[c->vtable_count++] = (xx_cpp_vtable){address, type, 0, offset, (uint32_t)first, (uint32_t)(c->slot_count - first)};
    return true;
}
/* The bases a type got since `first`. */
static void bases_of(xx_cpp_classes *c, uint32_t type, size_t first)
{
    c->types[type].first_base = (uint32_t)first;
    c->types[type].base_count = (uint32_t)(c->base_count - first);
}

/* ---- Borland ----
 * Descriptor, at any address, among the code as a rule: the size of an object;
 * 16 bits of kind (3: a class); 16 bits, the name's place in the descriptor;
 * the table pointer's place in an object or -1; flags (1: a class); 16 bits
 * each, the places of two lists, of the ordinary and of the virtual bases;
 * three words. A list has type, offset, flags (4 virtual, 8 a base's), and ends
 * with a 0.
 * Table: the descriptor, 0, 0, the functions. Those of the object's other
 * parts follow it: the place of the part, the distance from the first table,
 * the functions. */
static bool borland_head(const xx_cpp_image *m, uint64_t at, const char **name, uint32_t lists[2])
{
    uint32_t size, kind, name_at_offset, pointer, flags;
    size_t length;
    if (!number(m, at + 4, 2, &kind) || kind != 3 || !number(m, at + 6, 2, &name_at_offset) || name_at_offset < 0x20 || name_at_offset > 0x40 || name_at_offset % 4) return false;
    if (!number(m, at, 4, &size) || !size || size >= PLACE_LIMIT || !number(m, at + 8, 4, &pointer) || (pointer != UINT32_MAX && pointer >= size)) return false;
    if (!number(m, at + 12, 4, &flags) || !(flags & 1) || flags > 0xffff || !number(m, at + 16, 2, lists) || !number(m, at + 18, 2, lists + 1)) return false;
    length = name_at(m, at + name_at_offset, name);
    return length && lists[0] > name_at_offset + length && lists[0] <= name_at_offset + length + 4 && lists[1] >= lists[0] + 4 && !((lists[1] - lists[0] - 4) % 12);
}
static bool borland_types(reader *r)
{
    const xx_cpp_image *m = r->image;
    for (size_t i = 0; i + 0x20 < m->size; i++) {
        const uint8_t *found = memchr(m->data + i + 4, 3, m->size - i - 0x20);
        const char *name;
        uint32_t lists[2];
        if (!found) break;
        i = (size_t)(found - m->data) - 4;
        if (found[1] || !borland_head(m, m->address + i, &name, lists)) continue;
        if (!add_type(r, m->address + i, name)) return !r->failed;
    }
    return true;
}
static void borland_bases(reader *r)
{
    xx_cpp_classes *c = r->out;
    for (uint32_t i = 0; i < c->type_count && !r->failed; i++) {
        const uint64_t at = c->types[i].address;
        const size_t first = c->base_count;
        const char *name;
        uint32_t lists[2];
        bool good = borland_head(r->image, at, &name, lists);
        for (unsigned k = 0; k < 2 && good; k++) {
            uint64_t p = at + lists[k];
            for (unsigned n = 0;; n++, p += 12) {
                uint32_t type, offset, flags;
                if (!(good = number(r->image, p, 4, &type)) || !type) break;
                const uint32_t of = type_at(c, type);
                if (!(good = n < BASE_LIMIT && of != NO_TYPE && of != i && number(r->image, p + 4, 4, &offset) && offset < PLACE_LIMIT && number(r->image, p + 8, 4, &flags) && flags < 0x100 && !(flags & 4) == !k)) break;
                if (!(good = add_base(r, of, k != 0, !(flags & 8), offset))) break;
            }
        }
        if (!good) c->base_count = first;
        bases_of(c, i, first);
    }
}
/* The word is the address of a descriptor, which may lie among the code: the next table's. */
static bool borland_type(const reader *r, uint32_t word) { return type_at(r->out, word) != NO_TYPE; }
static void borland_vtables(reader *r)
{
    const xx_cpp_image *m = r->image;
    for (size_t i = 0; i + 16 <= m->size && !r->failed; i++) {
        uint32_t type, zero, function, pointer;
        const uint64_t table = m->address + i + 12;
        type = (uint32_t)m->data[i] | (uint32_t)m->data[i + 1] << 8 | (uint32_t)m->data[i + 2] << 16 | (uint32_t)m->data[i + 3] << 24;
        if (type < m->address || type - m->address >= m->size) continue; /* Most words are no address: a quick no. */
        const uint32_t of = type_at(r->out, type);
        if (of == NO_TYPE || !number(m, table - 12, 4, &type) || !number(m, table - 8, 4, &zero) || zero || !number(m, table - 4, 4, &zero) || zero) continue;
        /* A base with no table pointer at the start of the object: the descriptor says where it is. */
        if (!number(m, type + UINT64_C(8), 4, &pointer) || pointer == UINT32_MAX) pointer = 0;
        if (number(m, table, 4, &function) && in_code(m, function) && !borland_type(r, function) && !add_vtable(r, table, of, pointer, false)) return;
        for (unsigned k = 1; k < PART_LIMIT; k++) {
            uint32_t offset, back;
            const uint64_t at = table + 4 * (uint64_t)k;
            if (!number(m, at, 4, &function) || borland_type(r, function)) break;
            if (k < 2 || !in_code(m, function) || !number(m, at - 4, 4, &back) || back != 4 * k || !number(m, at - 8, 4, &offset) || !offset || offset >= PLACE_LIMIT) continue;
            if (!add_vtable(r, at, of, offset, false)) return;
        }
    }
}

/* ---- Digital Mars ----
 * Descriptor: a byte 2, a byte with the number of direct bases, a byte 0; for
 * each the place and the descriptor; the name.
 * type_info: its table with the word in front, the descriptor. The word in
 * front of a table is its address. */
static bool mars_head(const xx_cpp_image *m, uint64_t at, const char **name, uint32_t *count)
{
    uint32_t head;
    if (at % 4 || !number(m, at, 3, &head) || (head & 0xff00ff) != 2) return false;
    *count = head >> 8;
    for (uint32_t i = 0; i < *count; i++) {
        uint32_t offset, base;
        if (!number(m, at + 3 + 8 * (uint64_t)i, 4, &offset) || offset >= PLACE_LIMIT || !number(m, at + 7 + 8 * (uint64_t)i, 4, &base) || base % 4 || base < m->address || base - m->address >= m->size) return false;
    }
    return name_at(m, at + 3 + 8 * (uint64_t)*count, name) != 0;
}
static bool mars_types(reader *r)
{
    const xx_cpp_image *m = r->image;
    for (uint64_t at = (m->address + 3) / 4 * 4; at - m->address < m->size; at += 4) {
        const char *name;
        uint32_t count;
        if (m->data[at - m->address] != 2 || in_code(m, at) || !mars_head(m, at, &name, &count)) continue;
        if (!add_type(r, at, name)) return !r->failed;
    }
    return true;
}
/* What stands in front of a table: a type_info. The type. */
static uint32_t mars_info(const reader *r, uint64_t address)
{
    uint32_t table, own, type, function;
    if (address % 4 || !number(r->image, address, 4, &table) || !number(r->image, address + 4, 4, &type) || table % 4) return NO_TYPE;
    /* type_info has a table as well, which starts in the same way. */
    if (!number(r->image, table, 4, &own) || !number(r->image, table + 4, 4, &function) || !in_code(r->image, function) || !number(r->image, own, 4, &function) || function != table) return NO_TYPE;
    return type_at(r->out, type);
}
static void mars_bases(reader *r)
{
    xx_cpp_classes *c = r->out;
    for (uint32_t i = 0; i < c->type_count && !r->failed; i++) {
        const uint64_t at = c->types[i].address;
        const size_t first = c->base_count;
        const char *name;
        uint32_t count;
        if (!mars_head(r->image, at, &name, &count)) count = 0;
        for (uint32_t k = 0; k < count; k++) {
            uint32_t offset, base, of;
            if (!number(r->image, at + 3 + 8 * (uint64_t)k, 4, &offset) || !number(r->image, at + 7 + 8 * (uint64_t)k, 4, &base) || (of = type_at(c, base)) == NO_TYPE || of == i || !add_base(r, of, false, true, offset)) {
                c->base_count = first;
                break;
            }
        }
        bases_of(c, i, first);
    }
}
/* A class whose every part with a table is at the start has one table, and it is that one's. */
static bool mars_simple(const xx_cpp_classes *c, uint32_t type)
{
    for (unsigned depth = 0; depth < 64; depth++) {
        const xx_cpp_type *t = c->types + type;
        if (!t->base_count) return true;
        if (t->base_count != 1 || c->bases[t->first_base].offset) return false;
        type = c->bases[t->first_base].type;
    }
    return false;
}
static void mars_vtables(reader *r)
{
    const xx_cpp_image *m = r->image;
    for (uint64_t at = (m->address + 3) / 4 * 4; at - m->address < m->size && !r->failed; at += 4) {
        uint32_t info, function;
        if (!number(m, at, 4, &info) || info < m->address || info - m->address >= m->size || in_code(m, at) || !number(m, at + 4, 4, &function) || (function && !in_code(m, function))) continue;
        const uint32_t type = mars_info(r, info);
        if (type != NO_TYPE && !add_vtable(r, at + 4, type, mars_simple(r->out, type) ? 0 : XX_CPP_OLD_OFFSET_UNKNOWN, true)) return;
    }
}

/* ---- Watcom ----
 * Open Watcom rt_rtti.h and wcpp.h: the word before the table points to
 * rtti_adjust. An adjacent table can end just before that word. from_here
 * spans one or more eight-byte records, with RA_CDISP in the low bit. */
static bool watcom_name(const xx_cpp_image *m, uint32_t name, const char **text)
{
    const size_t length = name_at(m, name + UINT64_C(4), text);
    return length > 3 && **text == '$' && !memcmp(*text + length - 2, "$$", 2);
}
static bool watcom_table(const xx_cpp_image *m, uint64_t at, uint32_t *name, uint32_t *offset, const char **text, uint64_t *descriptor)
{
    uint32_t record, list, function;
    if (!number(m, at, 4, &function) || !in_code(m, function) || !number(m, at - 4, 4, &record) || record % 4 || record < m->address || record - m->address >= m->size) return false;
    if (!number(m, record, 4, &list) || list < 8 || list >= 0x100000 || (list & 6) ||
        !number(m, record + UINT64_C(4), 4, offset) || *offset >= PLACE_LIMIT || *offset % 4) return false;
    *descriptor = record + (uint64_t)(list & ~UINT32_C(7));
    return number(m, *descriptor, 4, name) && watcom_name(m, *name, text);
}
/* rtti_class.vbptr is all ones for a class without bases. Otherwise each
 * rtti_leap is a virtual-base index, control word, offset and type_info.
 * The first pass collects even types without their own tables. The second
 * resolves the sorted indices. Publish only a complete, terminated list. */
static bool watcom_bases(reader *r, uint64_t descriptor, uint32_t name, uint32_t type)
{
    enum { RL_VIRTUAL = 1, RL_LAST = 4, RL_HAS_VBASE = 8, RL_RUNTIME = 15 };
    const xx_cpp_image *m = r->image;
    xx_cpp_classes *c = r->out;
    const size_t types = c->type_count, bases = c->base_count;
    uint32_t vbptr;
    if (!number(m, descriptor + 4, 4, &vbptr) || vbptr >= PLACE_LIMIT) return true;
    for (unsigned i = 0; i < BASE_LIMIT; ++i) {
        const uint64_t at = descriptor + 8 + 12 * i;
        const char *text;
        uint32_t flags, offset, base;
        if (!number(m, at, 4, &flags) || !number(m, at + 4, 4, &offset) || !number(m, at + 8, 4, &base)) break;
        flags >>= 16;
        if ((flags & ~RL_RUNTIME) || (i && (flags & RL_HAS_VBASE)) || offset >= PLACE_LIMIT || base == name || !watcom_name(m, base, &text)) break;
        if (type == NO_TYPE) {
            if (!add_type(r, base, text)) break;
        } else {
            const uint32_t of = type_at(c, base);
            if (of == NO_TYPE) break;
            /* The flat list does not distinguish direct inheritance. */
            if (!add_base(r, of, (flags & RL_VIRTUAL) != 0, false, offset)) break;
        }
        if (flags & RL_LAST) {
            if (type != NO_TYPE) bases_of(c, type, bases);
            return true;
        }
    }
    c->type_count = types;
    c->base_count = bases;
    return !r->failed;
}
static int by_address(const void *a, const void *b)
{
    const xx_cpp_type *const x = a, *const y = b;
    return x->address < y->address ? -1 : x->address > y->address;
}
static void watcom_read(reader *r)
{
    const xx_cpp_image *m = r->image;
    xx_cpp_classes *c = r->out;
    const char *text;
    uint32_t name, offset;
    uint64_t descriptor;
    const uint64_t start = (m->address + 3) / 4 * 4 + 4;
    for (uint64_t at = start; at - m->address < m->size; at += 4) {
        if (in_code(m, at) || !watcom_table(m, at, &name, &offset, &text, &descriptor)) continue;
        if (!add_type(r, name, text) || !watcom_bases(r, descriptor, name, NO_TYPE)) break;
    }
    if (r->failed || !c->type_count) return;
    qsort(c->types, c->type_count, sizeof(*c->types), by_address);
    size_t n = 1;
    for (size_t i = 1; i < c->type_count; i++)
        if (c->types[i].address != c->types[n - 1].address) c->types[n++] = c->types[i];
    c->type_count = n;
    for (uint64_t at = start; at - m->address < m->size; at += 4) {
        if (in_code(m, at) || !watcom_table(m, at, &name, &offset, &text, &descriptor)) continue;
        const uint32_t type = type_at(c, name);
        if (type == NO_TYPE) continue;
        if (!c->types[type].base_count && !watcom_bases(r, descriptor, name, type)) return;
        if (!add_vtable(r, at, type, offset, false)) return;
    }
}

/* ---- Families ---- */
static uint32_t root_of(uint32_t *parent, uint32_t i)
{
    while (parent[i] != i) parent[i] = parent[parent[i]], i = parent[i];
    return i;
}
static bool families(reader *r)
{
    xx_cpp_classes *c = r->out;
    uint32_t *parent = malloc((c->type_count ? c->type_count : 1) * sizeof(*parent));
    if (!parent) return false;
    for (uint32_t i = 0; i < c->type_count; i++) parent[i] = i;
    for (uint32_t i = 0; i < c->type_count; i++)
        for (uint32_t k = 0; k < c->types[i].base_count; k++) {
            const xx_cpp_base *b = c->bases + c->types[i].first_base + k;
            if (b->direct && !b->is_virtual && !b->offset) parent[root_of(parent, i)] = root_of(parent, b->type);
        }
    c->family_count = (uint32_t)c->type_count;
    /* The table of another part than the first stays by itself: nothing is claimed of it. */
    for (size_t v = 0; v < c->vtable_count; v++) c->vtables[v].family = c->vtables[v].offset ? c->family_count++ : root_of(parent, c->vtables[v].type);
    free(parent);
    return true;
}

bool xx_cpp_old_classes_read(const xx_cpp_image *image, xx_cpp_old_abi abi, xx_cpp_classes *classes)
{
    reader r = {0};
    if (!classes) return false;
    memset(classes, 0, sizeof(*classes));
    if (!image || image->pointer_size != 4 || (image->size && !image->data) || (image->code_count && !image->code) || image->address > UINT32_MAX || image->size > UINT32_MAX - image->address) return false;
    r.image = image;
    r.out = classes;
    if (abi == XX_CPP_OLD_ABI_BORLAND) {
        r.failed = !borland_types(&r);
        if (!r.failed && classes->type_count) borland_bases(&r);
        if (!r.failed && classes->type_count) borland_vtables(&r);
    } else if (abi == XX_CPP_OLD_ABI_DIGITAL_MARS) {
        r.failed = !mars_types(&r);
        if (!r.failed && classes->type_count) mars_bases(&r);
        if (!r.failed && classes->type_count) mars_vtables(&r);
        /* Descriptors are short; without one table that leads to them they are something else. */
        if (!r.failed && !classes->vtable_count) xx_cpp_classes_free(classes);
    } else if (abi == XX_CPP_OLD_ABI_WATCOM) watcom_read(&r);
    if (!r.failed) r.failed = !families(&r);
    if (r.failed) xx_cpp_classes_free(classes);
    return !r.failed;
}
