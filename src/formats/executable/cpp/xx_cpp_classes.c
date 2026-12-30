/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT */
#include "xxfclib/formats/executable/cpp/xx_cpp_classes.h"
#include <stdlib.h>
#include <string.h>

enum {
    NAME_LIMIT = 4096,     /* Longest type name taken. */
    BASE_LIMIT = 1024,     /* Bases of one class. */
    SLOT_LIMIT = 4096,     /* Functions of one table. */
    TYPE_LIMIT = 1 << 20,  /* Of one program; so many tables, too. */
    TOTAL_LIMIT = 1 << 22  /* Bases, and slots, of all of them together. */
};
#define NO_TYPE UINT32_MAX

typedef struct reader {
    const xx_cpp_image *image;
    xx_cpp_classes *out;
    size_t type_room, base_room, vtable_room, slot_room;
    unsigned width; /* A pointer. */
    bool failed;    /* Out of memory. */
} reader;

/* Room for one more element. */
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
/* The offset of `size` bytes that all have a value. */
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
static bool pointer(const reader *r, uint64_t address, uint64_t *value) { return number(r->image, address, r->width, value); }
/* The same; 0 for one inside the image that only the loader fills in (an import). */
static bool pointer_or_import(const reader *r, uint64_t address, uint64_t *value)
{
    const xx_cpp_image *m = r->image;
    if (pointer(r, address, value)) return true;
    *value = 0;
    return m->valid && address >= m->address && address - m->address < m->size && m->size - (size_t)(address - m->address) >= r->width;
}
/* In the image, or in the zeroed memory that may follow it. */
static bool near_image(const xx_cpp_image *m, uint64_t address) { return address >= m->address && address - m->address < (uint64_t)m->size + 0x1000000; }
/* A signed word of a pointer's size. */
static int64_t signed_word(const reader *r, uint64_t value) { return r->width == 4 ? (int64_t)(int32_t)(uint32_t)value : (int64_t)value; }
static bool plausible(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || strchr("_$.?@<>-*:", c) != NULL; }
/* A NUL-terminated name of printable characters; its length, or 0. */
static size_t name_at(const xx_cpp_image *m, uint64_t address, const char **text)
{
    size_t at, n = 0;
    if (!place(m, address, 1, &at)) return 0;
    while (at + n < m->size && n < NAME_LIMIT && (!m->valid || m->valid[at + n]) && m->data[at + n]) {
        if (!plausible((char)m->data[at + n])) return 0;
        n++;
    }
    if (at + n >= m->size || n >= NAME_LIMIT || (m->valid && !m->valid[at + n])) return 0;
    *text = (const char *)m->data + at;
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
/* The table that starts at `address`: functions, up to the first word that is
 * the address of none. An empty slot (an import the file does not fill) is one
 * only where a function follows it. */
static bool add_vtable(reader *r, uint64_t address, uint32_t type, int64_t offset)
{
    xx_cpp_classes *c = r->out;
    const size_t first = c->slot_count;
    size_t kept = 0;
    uint64_t value;
    for (size_t i = 0; i < SLOT_LIMIT && c->slot_count < TOTAL_LIMIT && pointer_or_import(r, address + i * r->width, &value); i++) {
        const bool function = value && in_code(r->image, value);
        if (!function && (value || r->image->abi != XX_CPP_ABI_ITANIUM)) break;
        if (!function) {
            /* The word in front of the next table's type is 0 as well. */
            uint64_t next;
            const bool import = !pointer(r, address + i * r->width, &next);
            if (i - kept >= 4 || !(import ? pointer_or_import : pointer)(r, address + (i + 1) * r->width, &next) || type_at(c, next) != NO_TYPE) break;
        }
        if (!grow(r, (void **)&c->slots, c->slot_count, &r->slot_room, sizeof(*c->slots))) return false;
        c->slots[c->slot_count++] = function ? value : 0;
        if (function) kept = i + 1;
    }
    c->slot_count = first + kept;
    if (!kept) return true;
    if (c->vtable_count >= TYPE_LIMIT || !grow(r, (void **)&c->vtables, c->vtable_count, &r->vtable_room, sizeof(*c->vtables))) return false;
    c->vtables[c->vtable_count++] = (xx_cpp_vtable){address, type, 0, offset, (uint32_t)first, (uint32_t)kept};
    return true;
}
/* The next place a word can be at that is no code, or false at the end. */
static bool next_word(const reader *r, unsigned step, uint64_t *address)
{
    const xx_cpp_image *m = r->image;
    for (bool moved = true; moved;) {
        moved = false;
        for (size_t i = 0; i < m->code_count; i++)
            if (*address >= m->code[i].address && *address - m->code[i].address < m->code[i].size) {
                const uint64_t end = m->code[i].address + m->code[i].size;
                if (end <= *address) return false; /* It wraps round. */
                *address = (end + step - 1) / step * step;
                moved = true;
            }
    }
    return *address >= m->address && *address - m->address < m->size && m->size - (size_t)(*address - m->address) >= step;
}

/* ---- Microsoft ----
 * type descriptor: the vtable of type_info, 0, the name ".?AV...".
 * object locator: signature (1 on 64 bits), offset, constructor displacement,
 *   type descriptor, class hierarchy, on 64 bits itself. It is what the word
 *   in front of a table points to.
 * hierarchy: 0, attributes, number of bases, their array. The first base is
 *   the class itself; the others follow in preorder, each with the number of
 *   those that are its own.
 * base: type descriptor, that number, the place (three words), attributes.
 * On 64 bits these refer to each other by offsets from the image's base. */
static bool ms_reference(const reader *r, uint64_t address, uint64_t *target)
{
    if (!number(r->image, address, 4, target) || !*target) return false;
    if (r->width == 8) *target += r->image->base;
    return true;
}
static bool ms_types(reader *r)
{
    const xx_cpp_image *m = r->image;
    static const char mark[3] = {'.', '?', 'A'};
    for (size_t at = 0; at + 4 < m->size; at++) {
        const uint8_t *found = memchr(m->data + at, '.', m->size - 4 - at);
        if (!found) break;
        at = (size_t)(found - m->data);
        if (memcmp(found, mark, 3) || !strchr("VUTW", (char)found[3]) || !found[3]) continue;
        const uint64_t name = m->address + at, start = name - 2 * r->width;
        const char *text;
        uint64_t table, spare;
        if (at < 2 * r->width || start % r->width || !pointer(r, start, &table) || !pointer(r, start + r->width, &spare) || spare) continue;
        const size_t length = name_at(m, name, &text);
        if (length < 6 || memcmp(text + length - 2, "@@", 2)) continue;
        if (!add_type(r, start, text)) return !r->failed;
    }
    return true;
}
static bool ms_hierarchy(reader *r, uint32_t type, uint64_t hierarchy, bool check)
{
    uint64_t zero, attributes, count, array;
    const xx_cpp_image *m = r->image;
    xx_cpp_classes *c = r->out;
    if (!number(m, hierarchy, 4, &zero) || zero || !number(m, hierarchy + 4, 4, &attributes) || attributes > 7 || !number(m, hierarchy + 8, 4, &count) || !count || count > BASE_LIMIT ||
        !ms_reference(r, hierarchy + 12, &array))
        return false;
    const size_t first = c->base_count;
    uint64_t direct = 1; /* The next one not contained in another. */
    for (uint64_t i = 0; i < count; i++) {
        uint64_t base, descriptor, contained, member, displacement, inside;
        if (!ms_reference(r, array + 4 * i, &base) || !ms_reference(r, base, &descriptor) || !number(m, base + 4, 4, &contained) || !number(m, base + 8, 4, &member) ||
            !number(m, base + 12, 4, &displacement) || !number(m, base + 16, 4, &inside) || contained >= count - i) {
            c->base_count = first;
            return false;
        }
        const uint32_t of = type_at(c, descriptor);
        if (of == NO_TYPE || (!i && of != type)) {
            c->base_count = first;
            return false;
        }
        if (!i || check) continue;
        const bool own = i == direct;
        if (own) direct = i + contained + 1;
        if (!add_base(r, of, (uint32_t)displacement != UINT32_MAX, own, (int32_t)(uint32_t)member)) return false;
        if ((uint32_t)displacement != UINT32_MAX) {
            c->bases[c->base_count - 1].vbptr = (int32_t)(uint32_t)displacement;
            c->bases[c->base_count - 1].vbentry = (int32_t)(uint32_t)inside;
        }
    }
    if (check) return true;
    c->types[type].first_base = (uint32_t)first;
    c->types[type].base_count = (uint32_t)(c->base_count - first);
    return true;
}
/* The bases say as much of themselves; one without a table is met only here. */
static void ms_inherited(reader *r, uint64_t hierarchy)
{
    uint64_t count, array;
    if (!number(r->image, hierarchy + 8, 4, &count) || count > BASE_LIMIT || !ms_reference(r, hierarchy + 12, &array)) return;
    for (uint64_t i = 1; i < count && !r->failed; i++) {
        uint64_t base, descriptor, attributes, own;
        if (!ms_reference(r, array + 4 * i, &base) || !ms_reference(r, base, &descriptor) || !number(r->image, base + 20, 4, &attributes) || !(attributes & 0x40) ||
            !ms_reference(r, base + 24, &own))
            continue;
        const uint32_t type = type_at(r->out, descriptor);
        if (type != NO_TYPE && !r->out->types[type].base_count) ms_hierarchy(r, type, own, false);
    }
}
static bool ms_locator(reader *r, uint64_t address, uint32_t *type, int64_t *offset)
{
    uint64_t signature, place_in, descriptor, hierarchy, self;
    if (!number(r->image, address, 4, &signature) || signature != (r->width == 8) || !number(r->image, address + 4, 4, &place_in) || place_in >= UINT32_C(0x40000000) ||
        !ms_reference(r, address + 12, &descriptor) || !ms_reference(r, address + 16, &hierarchy) || (r->width == 8 && (!ms_reference(r, address + 20, &self) || self != address)))
        return false;
    *type = type_at(r->out, descriptor);
    if (*type == NO_TYPE || !ms_hierarchy(r, *type, hierarchy, true)) return false;
    if (!r->out->types[*type].base_count) {
        if (!ms_hierarchy(r, *type, hierarchy, false)) return false;
        ms_inherited(r, hierarchy);
    }
    *offset = (int64_t)place_in;
    return true;
}
static void ms_vtables(reader *r)
{
    uint64_t at = (r->image->address + r->width - 1) / r->width * r->width;
    for (; !r->failed && next_word(r, r->width, &at); at += r->width) {
        uint64_t locator, function;
        uint32_t type;
        int64_t offset;
        if (!pointer(r, at, &locator) || !locator || locator % 4 || locator < r->image->address || locator - r->image->address >= r->image->size) continue;
        if (!pointer(r, at + r->width, &function) || !in_code(r->image, function) || !ms_locator(r, locator, &type, &offset)) continue;
        if (!add_vtable(r, at + r->width, type, offset)) return;
    }
}

/* ---- Itanium ----
 * type_info: its own vtable, the name; then nothing, or one type_info (the one
 * base, at offset 0), or flags, the number of bases and for each its type_info
 * and offset * 256 + flags (1 virtual, 2 public).
 * vtable: the offset to the top of the object, the type_info, the functions. */
static bool itanium_name(const char *text, size_t length)
{
    size_t digits = 0, count = 0;
    if (*text == '*') text++, length--; /* A name that compares by address. */
    if (length < 2) return false;
    if (*text == 'N') return text[length - 1] == 'E' && strchr("0123456789SK", text[1]) != NULL;
    if (*text == 'S') return strchr("t0123456789absiod_", text[1]) != NULL && length > 2;
    if (*text == 'Z') return text[1] == 'N' || (text[1] >= '0' && text[1] <= '9'); /* Of a function's own class. */
    while (digits < length && digits < 5 && text[digits] >= '0' && text[digits] <= '9') count = count * 10 + (size_t)(text[digits++] - '0');
    if (!digits || !count || count > length - digits) return false;
    return count == length - digits || text[digits + count] == 'I' || text[digits + count] == 'B';
}
static bool itanium_types(reader *r)
{
    uint64_t at = (r->image->address + r->width - 1) / r->width * r->width;
    for (; next_word(r, 2 * r->width, &at); at += r->width) {
        uint64_t table, name;
        const char *text;
        if (!pointer(r, at + r->width, &name) || !name || in_code(r->image, name) || !pointer_or_import(r, at, &table) || (table && (table % 4 || !near_image(r->image, table) || in_code(r->image, table)))) continue; /* 4: MinGW leaves the address of an import's slot there, and its import table is aligned no better on 64 bits. */
        const size_t length = name_at(r->image, name, &text);
        if (!length || !itanium_name(text, length)) continue;
        if (!add_type(r, at, text)) return !r->failed;
    }
    return true;
}
static void itanium_bases(reader *r)
{
    xx_cpp_classes *c = r->out;
    for (uint32_t i = 0; i < c->type_count && !r->failed; i++) {
        const uint64_t at = c->types[i].address + 2 * r->width;
        const size_t first = c->base_count;
        uint64_t word, flags, count;
        uint32_t of = pointer(r, at, &word) ? type_at(c, word) : NO_TYPE;
        if (of != NO_TYPE && of != i) add_base(r, of, false, true, 0);
        else if (number(r->image, at, 4, &flags) && flags <= 3 && number(r->image, at + 4, 4, &count) && count && count <= BASE_LIMIT) {
            for (uint64_t k = 0; k < count; k++) {
                const uint64_t base = at + 8 + k * 2 * r->width;
                uint64_t place_in;
                of = pointer(r, base, &word) ? type_at(c, word) : NO_TYPE;
                if (of == NO_TYPE || of == i || !pointer(r, base + r->width, &place_in) || place_in & 0xfc) {
                    c->base_count = first;
                    break;
                }
                const int64_t offset = signed_word(r, place_in);
                if (!add_base(r, of, (offset & 1) != 0, true, (offset - (offset & 0xff)) / 256)) break;
            }
        }
        c->types[i].first_base = (uint32_t)first;
        c->types[i].base_count = (uint32_t)(c->base_count - first);
    }
}
static void itanium_vtables(reader *r)
{
    uint64_t at = (r->image->address + r->width - 1) / r->width * r->width;
    for (; !r->failed && next_word(r, 2 * r->width, &at); at += r->width) {
        uint64_t top, info;
        if (!pointer(r, at + r->width, &info) || !info) continue;
        const uint32_t type = type_at(r->out, info);
        if (type == NO_TYPE || !pointer(r, at, &top)) continue;
        const int64_t offset = signed_word(r, top);
        if (offset > 0 || offset < -0x40000000 || offset % (int64_t)r->width) continue;
        if (!add_vtable(r, at + 2 * r->width, type, -offset)) return;
    }
}

/* ---- Families ---- */
static uint32_t root_of(uint32_t *parent, uint32_t i)
{
    while (parent[i] != i) parent[i] = parent[parent[i]], i = parent[i];
    return i;
}
/* The direct base of `type` whose part holds `offset`, which is made relative to it. */
static uint32_t part_at(const xx_cpp_classes *c, uint32_t type, int64_t *offset)
{
    const xx_cpp_type *t = c->types + type;
    uint32_t best = NO_TYPE;
    int64_t from = -1;
    for (uint32_t i = 0; i < t->base_count; i++) {
        const xx_cpp_base *b = c->bases + t->first_base + i;
        if (b->direct && !b->is_virtual && b->offset <= *offset && b->offset > from) best = b->type, from = b->offset;
    }
    if (best != NO_TYPE) *offset -= from;
    return best;
}
static bool families(reader *r)
{
    xx_cpp_classes *c = r->out;
    const size_t count = c->type_count;
    uint32_t *parent = malloc((count ? count : 1) * sizeof(*parent));
    if (!parent) return false;
    for (uint32_t i = 0; i < count; i++) parent[i] = i;
    /* A class and its first base share one table's beginning. */
    for (uint32_t i = 0; i < count; i++)
        for (uint32_t k = 0; k < c->types[i].base_count; k++) {
            const xx_cpp_base *b = c->bases + c->types[i].first_base + k;
            if (b->direct && !b->is_virtual && !b->offset) parent[root_of(parent, i)] = root_of(parent, b->type);
        }
    c->family_count = (uint32_t)count;
    for (size_t v = 0; v < c->vtable_count; v++) {
        xx_cpp_vtable *t = c->vtables + v;
        uint32_t type = t->type;
        int64_t offset = t->offset;
        for (unsigned depth = 0; offset && type != NO_TYPE && depth < 64; depth++) type = part_at(c, type, &offset);
        /* The part of a virtual base: which one is not said. */
        t->family = type == NO_TYPE || offset ? c->family_count++ : root_of(parent, type);
    }
    free(parent);
    return true;
}

bool xx_cpp_classes_read(const xx_cpp_image *image, xx_cpp_classes *classes)
{
    reader r = {0};
    if (!classes) return false;
    memset(classes, 0, sizeof(*classes));
    if (!image || (image->pointer_size != 4 && image->pointer_size != 8) || (image->size && !image->data) || (image->code_count && !image->code) || image->address > UINT64_MAX - image->size) return false;
    r.image = image;
    r.out = classes;
    r.width = image->pointer_size;
    if (image->abi == XX_CPP_ABI_MICROSOFT) {
        r.failed = !ms_types(&r);
        if (!r.failed && classes->type_count) ms_vtables(&r);
    } else {
        r.failed = !itanium_types(&r);
        if (!r.failed && classes->type_count) {
            itanium_bases(&r);
            if (!r.failed) itanium_vtables(&r);
        }
    }
    if (!r.failed) r.failed = !families(&r);
    if (r.failed) xx_cpp_classes_free(classes);
    return !r.failed;
}
void xx_cpp_classes_free(xx_cpp_classes *classes)
{
    if (!classes) return;
    free(classes->types);
    free(classes->bases);
    free(classes->vtables);
    free(classes->slots);
    memset(classes, 0, sizeof(*classes));
}
