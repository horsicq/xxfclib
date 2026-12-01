/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */
#include "xxfclib/formats/executable/dwarf/xx_dwarf_ctype.h"
#include "xxfclib/memory/xx_memory.h"
#include <limits.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

typedef struct dc_node {
    uint32_t id;
    uint8_t state; /* 0 unvisited, 1 active (pointer cycles), 2 complete */
    bool selected;
} dc_node;

typedef struct dc_context {
    const xx_dwarf *dwarf;
    xx_dwarf_ctype *out;
    dc_node *nodes;
    uint8_t *forward_attrs; /* indexed by original type id: 1 = byte size, 2 = underlying type */
    size_t count;
    uint32_t max_depth;
    bool failed;
    bool native_classes;
    size_t compare_budget;
} dc_context;

static bool dc_fail(dc_context *c, const char *message)
{
    c->failed = true;
    c->out->error = message;
    return false;
}

static const xx_dwarf_attribute *dc_attr(dc_context *c, const xx_dwarf_die *d, uint64_t name)
{
    return xx_dwarf_find_die_attribute(c->dwarf, d, name);
}

static const xx_dwarf_die *dc_ref(dc_context *c, const xx_dwarf_attribute *a)
{
    uint8_t section;
    if (!a) return NULL;
    if (a->kind == XX_DWARF_VALUE_TYPE_SIGNATURE)
        return xx_dwarf_resolve_type_signature(c->dwarf, a->unsigned_value);
    if (a->kind != XX_DWARF_VALUE_REFERENCE || a->form == XX_DW_FORM_REF_SUP4 ||
        a->form == XX_DW_FORM_REF_SUP8 || a->form == XX_DW_FORM_GNU_REF_ALT) return NULL;
    section = a->form == XX_DW_FORM_REF_ADDR ? XX_DWARF_SECTION_INFO : a->section;
    return xx_dwarf_find_die_at_offset(c->dwarf, section, a->unsigned_value);
}

/* Inherited attributes on concrete/abstract functions, variables and typedefs.
 * Bound both branches: malformed specification/origin cycles cannot recurse. */
static const xx_dwarf_attribute *dc_inherit_walk(dc_context *c, const xx_dwarf_die *d, uint64_t name, unsigned depth, unsigned *budget)
{
    const xx_dwarf_attribute *a;
    const xx_dwarf_die *other;
    if (!d || depth >= 24 || !*budget) return NULL;
    --*budget;
    a = dc_attr(c, d, name);
    if (a) return a;
    other = dc_ref(c, dc_attr(c, d, XX_DW_AT_SPECIFICATION));
    a = dc_inherit_walk(c, other, name, depth + 1, budget);
    if (a) return a;
    other = dc_ref(c, dc_attr(c, d, XX_DW_AT_ABSTRACT_ORIGIN));
    return dc_inherit_walk(c, other, name, depth + 1, budget);
}

static const xx_dwarf_attribute *dc_inherit(dc_context *c, const xx_dwarf_die *d, uint64_t name, unsigned depth)
{
    unsigned budget = 64;
    return dc_inherit_walk(c, d, name, depth, &budget);
}

static uint64_t dc_uint(const xx_dwarf_attribute *a, uint64_t fallback)
{
    if (!a) return fallback;
    if (a->kind == XX_DWARF_VALUE_UNSIGNED) return a->unsigned_value;
    if (a->kind == XX_DWARF_VALUE_SIGNED && a->signed_value >= 0) return (uint64_t)a->signed_value;
    return fallback;
}

static uint64_t dc_u(dc_context *c, const xx_dwarf_die *d, uint64_t name, uint64_t fallback)
{
    return dc_uint(dc_inherit(c, d, name, 0), fallback);
}

static const char *dc_name(dc_context *c, const xx_dwarf_die *d)
{
    const xx_dwarf_attribute *a = dc_inherit(c, d, XX_DW_AT_NAME, 0);
    if (!a) {
        /* Type-unit scope stubs commonly have only DW_AT_signature. */
        const xx_dwarf_die *definition = dc_ref(c, dc_attr(c, d, XX_DW_AT_SIGNATURE));
        a = dc_inherit(c, definition, XX_DW_AT_NAME, 0);
    }
    return a && a->string_value ? a->string_value : "";
}

static bool dc_udt(uint64_t tag)
{
    return tag == XX_DW_TAG_STRUCTURE_TYPE || tag == XX_DW_TAG_CLASS_TYPE ||
           tag == XX_DW_TAG_UNION_TYPE || tag == XX_DW_TAG_INTERFACE_TYPE;
}

static bool dc_type_tag(uint64_t tag)
{
    switch (tag) {
        case XX_DW_TAG_BASE_TYPE: case XX_DW_TAG_ARRAY_TYPE: case XX_DW_TAG_POINTER_TYPE:
        case XX_DW_TAG_REFERENCE_TYPE: case XX_DW_TAG_RVALUE_REFERENCE_TYPE:
        case XX_DW_TAG_PTR_TO_MEMBER_TYPE: case XX_DW_TAG_CONST_TYPE: case XX_DW_TAG_VOLATILE_TYPE:
        case XX_DW_TAG_RESTRICT_TYPE: case XX_DW_TAG_ATOMIC_TYPE: case XX_DW_TAG_TYPEDEF:
        case XX_DW_TAG_ENUMERATION_TYPE: case XX_DW_TAG_SUBROUTINE_TYPE:
        case XX_DW_TAG_UNSPECIFIED_TYPE: case XX_DW_TAG_STRING_TYPE: case XX_DW_TAG_SET_TYPE:
        case XX_DW_TAG_SUBRANGE_TYPE: case XX_DW_TAG_FILE_TYPE: case XX_DW_TAG_PACKED_TYPE:
        case XX_DW_TAG_MUTABLE_TYPE: case XX_DW_TAG_SHARED_TYPE: case XX_DW_TAG_TEMPLATE_ALIAS:
        case XX_DW_TAG_COARRAY_TYPE: case XX_DW_TAG_GENERIC_SUBRANGE:
        case XX_DW_TAG_DYNAMIC_TYPE: case XX_DW_TAG_IMMUTABLE_TYPE: return true;
        default: return dc_udt(tag);
    }
}

static size_t dc_index(dc_context *c, const xx_dwarf_die *d)
{
    const xx_dwarf_unit *u;
    size_t lo, hi;
    if (!d) return c->count;
    u = xx_dwarf_get_unit(c->dwarf, d->unit_index);
    if (!u) return c->count;
    lo = u->die_index;
    hi = lo + u->die_count;
    if (hi < lo || hi > c->count) return c->count;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        const xx_dwarf_die *p = xx_dwarf_get_die(c->dwarf, mid);
        if (p->offset < d->offset) lo = mid + 1;
        else hi = mid;
    }
    return lo < c->count && xx_dwarf_get_die(c->dwarf, lo) == d ? lo : c->count;
}

static char *dc_qualified(dc_context *c, const xx_dwarf_die *d)
{
    const char *parts[256];
    size_t n = 0, bytes = 1, i;
    char *result, *at;
    const xx_dwarf_die *p = d;
    unsigned steps = 0;
    while (p && steps++ < c->max_depth) {
        if (p == d || dc_udt(p->tag) || p->tag == XX_DW_TAG_NAMESPACE || p->tag == XX_DW_TAG_MODULE) {
            const char *name = dc_name(c, p);
            size_t len = strlen(name);
            if (len) {
                if (len > SIZE_MAX - bytes - 2) { dc_fail(c, "qualified name overflow"); return NULL; }
                parts[n++] = name;
                bytes += len + 2;
            } else if (p != d && dc_udt(p->tag)) {
                /* Anonymous scopes must not accidentally merge across units. */
                char unique[48];
                int written = snprintf(unique, sizeof(unique), "_scope_%u_%llu", (unsigned)p->section, (unsigned long long)p->offset);
                if (written < 0 || (size_t)written >= sizeof(unique)) return NULL;
                parts[n] = xx_ctype_strdup(&c->out->db, unique);
                if (!parts[n]) return NULL;
                bytes += strlen(parts[n++]) + 2;
            }
        }
        p = xx_dwarf_get_die_parent(c->dwarf, p);
    }
    if (p) { dc_fail(c, "DIE parent depth limit"); return NULL; }
    if (!dc_name(c, d)[0]) return xx_ctype_strdup(&c->out->db, "");
    result = (char *)xx_arena_alloc(&c->out->db.arena, bytes);
    if (!result) return NULL;
    at = result;
    for (i = n; i > 0; --i) {
        size_t len = strlen(parts[i - 1]);
        memcpy(at, parts[i - 1], len); at += len;
        if (i > 1) { *at++ = ':'; *at++ = ':'; }
    }
    *at = 0;
    return result;
}

static uint32_t dc_add(dc_context *c, const xx_ctype_type *source)
{
    xx_ctype_db *db = &c->out->db;
    xx_ctype_type *t;
    uint32_t id;
    if (db->count >= UINT32_MAX) { dc_fail(c, "type id limit"); return 0; }
    id = (uint32_t)db->count;
    t = xx_ctype_add_type(db, id);
    if (!t) { dc_fail(c, "allocation failure"); return 0; }
    *t = *source; t->id = id; t->is_valid = true;
    return id;
}

static void dc_integer(xx_ctype_type *t, uint64_t size, bool sign)
{
    t->kind = XX_CTYPE_PRIMITIVE;
    t->size = size;
    t->category = XX_CTYPE_CATEGORY_INTEGER;
    t->is_signed = sign;
    switch (size) {
        case 1: t->primitive = sign ? XX_CTYPE_PRIM_SCHAR : XX_CTYPE_PRIM_UCHAR; break;
        case 2: t->primitive = sign ? XX_CTYPE_PRIM_SHORT : XX_CTYPE_PRIM_USHORT; break;
        case 4: t->primitive = sign ? XX_CTYPE_PRIM_INT : XX_CTYPE_PRIM_UINT; break;
        case 8: t->primitive = sign ? XX_CTYPE_PRIM_LONGLONG : XX_CTYPE_PRIM_ULONGLONG; break;
        default: t->primitive = XX_CTYPE_PRIM_NONE; break;
    }
}

static uint64_t dc_size(dc_context *c, uint32_t id, unsigned depth)
{
    xx_ctype_type t;
    if (depth >= c->max_depth) return 0;
    t = xx_ctype_get(&c->out->db, id);
    if (t.kind == XX_CTYPE_MODIFIER || t.kind == XX_CTYPE_ENUM || t.kind == XX_CTYPE_BITFIELD)
        return dc_size(c, t.element, depth + 1);
    return t.size;
}

static bool dc_leb(const uint8_t *p, size_t n, size_t *at, bool sign, uint64_t *value)
{
    uint64_t v = 0;
    unsigned shift = 0;
    uint8_t b;
    do {
        if (*at >= n || shift >= 64) return false;
        b = p[(*at)++];
        if (shift == 63 && (b & 0x7f) != 0 && (b & 0x7f) != (sign ? 0x7f : 1)) return false;
        v |= (uint64_t)(b & 0x7f) << shift;
        shift += 7;
    } while (b & 0x80);
    if (sign && (b & 0x40) && shift < 64) v |= UINT64_MAX << shift;
    *value = v;
    return true;
}

/* Constant subset, initialized with the object address 0. No memory reads or
 * runtime interpretation. Arithmetic is checked before returning an offset. */
static bool dc_expression(dc_context *c, const xx_dwarf_attribute *a, int64_t *value)
{
    const uint8_t *p = xx_dwarf_get_attribute_block(c->dwarf, a);
    uint64_t stack[32] = {0};
    size_t at = 0, n, top = 1;
    if (!p || a->data_size > SIZE_MAX) return false;
    n = (size_t)a->data_size;
    while (at < n) {
        uint8_t op = p[at++];
        uint64_t v = 0;
        if (op >= 0x30 && op <= 0x4f) v = (uint64_t)(op - 0x30);
        else if (op == 0x10 || op == 0x11 || op == 0x23) {
            if (!dc_leb(p, n, &at, op == 0x11, &v)) return false;
            if (op == 0x23) {
                if (!top || v > UINT64_MAX - stack[top - 1]) return false;
                stack[top - 1] += v; continue;
            }
        } else if (op >= 0x08 && op <= 0x0f) {
            size_t bytes = (size_t)1 << ((op - 0x08) / 2), k;
            if (bytes > n - at) return false;
            for (k = 0; k < bytes; ++k) {
                size_t pos = c->out->big_endian ? k : bytes - 1 - k;
                v = (v << 8) | p[at + pos];
            }
            at += bytes;
            if ((op & 1) && bytes < 8 && (v & (UINT64_C(1) << (bytes * 8 - 1)))) v |= UINT64_MAX << (bytes * 8);
        } else if (op == 0x22 || op == 0x1c) {
            uint64_t rhs;
            if (top < 2) return false;
            rhs = stack[--top]; v = stack[top - 1];
            if (op == 0x22) { if (rhs > UINT64_MAX - v) return false; v += rhs; }
            else { if (rhs > v) return false; v -= rhs; }
            stack[top - 1] = v; continue;
        } else if (op == 0x12) {
            if (!top || top == 32) return false;
            stack[top] = stack[top - 1]; ++top; continue;
        } else if (op == 0x13) {
            if (!top) return false;
            --top; continue;
        } else if (op == 0x96 || op == 0x9f) continue; /* nop / stack_value */
        else return false;
        if (top == 32) return false;
        stack[top++] = v;
    }
    if (!top || stack[top - 1] > INT64_MAX) return false;
    *value = (int64_t)stack[top - 1];
    return true;
}

static bool dc_constant(dc_context *c, const xx_dwarf_attribute *a, int64_t *value)
{
    if (!a) return false;
    if (a->kind == XX_DWARF_VALUE_SIGNED) { *value = a->signed_value; return true; }
    if (a->kind == XX_DWARF_VALUE_UNSIGNED && a->unsigned_value <= INT64_MAX) {
        *value = (int64_t)a->unsigned_value; return true;
    }
    return a->kind == XX_DWARF_VALUE_BLOCK && dc_expression(c, a, value);
}

static uint32_t dc_build(dc_context *c, size_t index, unsigned depth);

static uint32_t dc_target(dc_context *c, const xx_dwarf_die *d, uint64_t name, unsigned depth)
{
    const xx_dwarf_attribute *a = dc_inherit(c, d, name, 0);
    const xx_dwarf_die *target;
    size_t index;
    if (!a) return 0; /* An absent optional type reference denotes void / none. */
    target = dc_ref(c, a);
    index = dc_index(c, target);
    if (index >= c->count || !c->nodes[index].id) {
        ++c->out->unresolved_references;
        return 0;
    }
    /* Unit selection limits roots only; dependencies in other units must build. */
    return dc_build(c, index, depth + 1);
}

static uint8_t dc_access(dc_context *c, const xx_dwarf_die *d, uint64_t parent_tag)
{
    uint64_t access = dc_u(c, d, XX_DW_AT_ACCESSIBILITY, 0);
    if (access == XX_DW_ACCESS_PRIVATE) return XX_CTYPE_ACCESS_PRIVATE;
    if (access == XX_DW_ACCESS_PROTECTED) return XX_CTYPE_ACCESS_PROTECTED;
    if (access == XX_DW_ACCESS_PUBLIC) return XX_CTYPE_ACCESS_PUBLIC;
    return parent_tag == XX_DW_TAG_CLASS_TYPE ? XX_CTYPE_ACCESS_PRIVATE : XX_CTYPE_ACCESS_PUBLIC;
}

static bool dc_children(dc_context *c, const xx_dwarf_die *d, const xx_dwarf_die **child, size_t *budget)
{
    if (!*budget) { dc_fail(c, "DIE sibling cycle"); *child = NULL; return false; }
    --*budget;
    *child = *child ? xx_dwarf_get_die_next_sibling(c->dwarf, *child) : xx_dwarf_get_die_first_child(c->dwarf, d);
    return *child != NULL;
}

static void dc_base(dc_context *c, const xx_dwarf_die *d, xx_ctype_type *t)
{
    uint64_t enc = dc_u(c, d, XX_DW_AT_ENCODING, 0);
    const char *name = dc_name(c, d);
    t->kind = XX_CTYPE_PRIMITIVE;
    if (!t->size && !strcmp(name, "void")) {
        t->primitive = XX_CTYPE_PRIM_VOID; t->category = XX_CTYPE_CATEGORY_VOID; return;
    }
    if (enc == XX_DW_ATE_SIGNED || enc == XX_DW_ATE_SIGNED_CHAR || enc == XX_DW_ATE_UNSIGNED ||
        enc == XX_DW_ATE_UNSIGNED_CHAR || enc == XX_DW_ATE_ADDRESS || enc == XX_DW_ATE_UTF ||
        enc == XX_DW_ATE_UCS || enc == XX_DW_ATE_ASCII) {
        dc_integer(t, t->size, enc == XX_DW_ATE_SIGNED || enc == XX_DW_ATE_SIGNED_CHAR);
        if (t->size == 1 && !strcmp(name, "char")) t->primitive = XX_CTYPE_PRIM_CHAR;
        if (!strcmp(name, "wchar_t") && (t->size == 2 || t->size == 4)) {
            t->cpp_spelling = "wchar_t"; /* C uses the size-correct integer */
        } else if (!strcmp(name, "char16_t") && t->size == 2) t->cpp_spelling = "char16_t";
        else if (!strcmp(name, "char32_t") && t->size == 4) t->cpp_spelling = "char32_t";
    } else if (enc == XX_DW_ATE_BOOLEAN) {
        t->category = XX_CTYPE_CATEGORY_BOOLEAN;
        if (t->size == 1) t->primitive = XX_CTYPE_PRIM_BOOL1;
    } else if (enc == XX_DW_ATE_FLOAT) {
        t->category = XX_CTYPE_CATEGORY_FLOAT;
        if (t->size == 4) t->primitive = XX_CTYPE_PRIM_FLOAT;
        if (t->size == 8) t->primitive = XX_CTYPE_PRIM_DOUBLE;
    } else if (enc == XX_DW_ATE_COMPLEX_FLOAT || enc == XX_DW_ATE_IMAGINARY_FLOAT) t->category = XX_CTYPE_CATEGORY_COMPLEX;
    else if (enc == XX_DW_ATE_SIGNED_FIXED || enc == XX_DW_ATE_UNSIGNED_FIXED) {
        t->category = XX_CTYPE_CATEGORY_INTEGER; t->is_signed = enc == XX_DW_ATE_SIGNED_FIXED;
    } else if (enc == XX_DW_ATE_DECIMAL_FLOAT) t->category = XX_CTYPE_CATEGORY_FLOAT;
    if (c->native_classes) {
        if (t->category == XX_CTYPE_CATEGORY_INTEGER && t->size == 16)
            t->cpp_spelling = t->is_signed ? "__int128" : "unsigned __int128";
        else if (t->category == XX_CTYPE_CATEGORY_FLOAT && !strcmp(name, "long double"))
            t->cpp_spelling = "long double";
        else if (enc == XX_DW_ATE_COMPLEX_FLOAT) {
            if (t->size == 8) t->cpp_spelling = "_Complex float";
            else if (t->size == 16) t->cpp_spelling = "_Complex double";
            else if (t->size == 24 || t->size == 32) t->cpp_spelling = "_Complex long double";
        }
    }
    if (t->primitive == XX_CTYPE_PRIM_NONE) ++c->out->opaque_types;
}

static bool dc_function(dc_context *c, const xx_dwarf_die *d, xx_ctype_type *t, unsigned depth)
{
    const xx_dwarf_die *child = NULL;
    const xx_dwarf_die *params = d;
    const xx_dwarf_die *parent = xx_dwarf_get_die_parent(c->dwarf, d);
    uint32_t *args;
    size_t budget = c->count + 1, count = 0;
    const xx_dwarf_die *object_die = dc_ref(c, dc_inherit(c, d, XX_DW_AT_OBJECT_POINTER, 0));
    t->kind = XX_CTYPE_FUNCTION;
    t->element = dc_target(c, d, XX_DW_AT_TYPE, depth);
    if (!d->has_children) {
        const xx_dwarf_die *spec = dc_ref(c, dc_attr(c, d, XX_DW_AT_SPECIFICATION));
        if (!spec) spec = dc_ref(c, dc_attr(c, d, XX_DW_AT_ABSTRACT_ORIGIN));
        if (spec) params = spec;
    }
    while (dc_children(c, params, &child, &budget)) if (child->tag == XX_DW_TAG_FORMAL_PARAMETER) ++count;
    args = count ? (uint32_t *)xx_arena_alloc_array(&c->out->db.arena, count, sizeof(*args)) : NULL;
    if (count && !args) return false;
    count = 0; child = NULL; budget = c->count + 1;
    while (dc_children(c, params, &child, &budget)) {
        if (child->tag == XX_DW_TAG_UNSPECIFIED_PARAMETERS) t->variadic = true;
        if (child->tag == XX_DW_TAG_FORMAL_PARAMETER) {
            uint32_t id = dc_target(c, child, XX_DW_AT_TYPE, depth);
            bool artificial = dc_u(c, child, XX_DW_AT_ARTIFICIAL, 0) != 0;
            if ((object_die && child->section == object_die->section && child->offset == object_die->offset) || (count == 0 && artificial &&
                (!strcmp(dc_name(c, child), "this") || (parent && dc_udt(parent->tag)) || dc_attr(c, d, XX_DW_AT_CONTAINING_TYPE)))) {
                t->this_type = id; t->kind = XX_CTYPE_MEMBER_FUNCTION;
            } else args[count++] = id;
        }
    }
    t->args = args; t->arg_count = count;
    t->args_unspecified = !count && !dc_u(c, d, XX_DW_AT_PROTOTYPED, 0);
    if (parent && dc_udt(parent->tag)) t->containing_type = dc_build(c, dc_index(c, parent), depth + 1);
    /* DW_CC_normal is the target's default ABI, not necessarily cdecl. */
    if (dc_u(c, d, XX_DW_AT_CALLING_CONVENTION, 1) != 1) t->calling_convention = XX_CTYPE_CALL_OTHER;
    return !c->failed;
}

/* DWARF 5 table 7.17. Count only an omitted bound that actually needs a
 * language default, rather than every array in a unit with no language. */
static int64_t dc_lower_bound(dc_context *c, const xx_dwarf_die *d)
{
    const xx_dwarf_unit *unit = xx_dwarf_get_unit(c->dwarf, d->unit_index);
    const xx_dwarf_die *root = xx_dwarf_get_die(c->dwarf, unit->die_index);
    switch (dc_u(c, root, XX_DW_AT_LANGUAGE, 0)) {
        case XX_DW_LANG_ADA83: case XX_DW_LANG_ADA95: case XX_DW_LANG_ADA2005: case XX_DW_LANG_ADA2012:
        case XX_DW_LANG_COBOL74: case XX_DW_LANG_COBOL85:
        case XX_DW_LANG_FORTRAN77: case XX_DW_LANG_FORTRAN90: case XX_DW_LANG_FORTRAN95:
        case XX_DW_LANG_FORTRAN03: case XX_DW_LANG_FORTRAN08: case XX_DW_LANG_FORTRAN18:
        case XX_DW_LANG_PASCAL83: case XX_DW_LANG_MODULA2: case XX_DW_LANG_MODULA3:
        case XX_DW_LANG_PLI: case XX_DW_LANG_JULIA: return 1;
        case XX_DW_LANG_C89: case XX_DW_LANG_C: case XX_DW_LANG_C99: case XX_DW_LANG_C11:
        case XX_DW_LANG_C17: case XX_DW_LANG_C23:
        case XX_DW_LANG_C_PLUS_PLUS: case XX_DW_LANG_C_PLUS_PLUS_03: case XX_DW_LANG_C_PLUS_PLUS_11:
        case XX_DW_LANG_C_PLUS_PLUS_14: case XX_DW_LANG_C_PLUS_PLUS_17:
        case XX_DW_LANG_C_PLUS_PLUS_20: case XX_DW_LANG_C_PLUS_PLUS_23:
        case XX_DW_LANG_JAVA: case XX_DW_LANG_OBJC: case XX_DW_LANG_OBJC_PLUS_PLUS:
        case XX_DW_LANG_UPC: case XX_DW_LANG_D: case XX_DW_LANG_PYTHON: case XX_DW_LANG_OPENCL:
        case XX_DW_LANG_GO: case XX_DW_LANG_HASKELL: case XX_DW_LANG_OCAML: case XX_DW_LANG_RUST:
        case XX_DW_LANG_SWIFT: case XX_DW_LANG_DYLAN: case XX_DW_LANG_RENDERSCRIPT: case XX_DW_LANG_BLISS: return 0;
        default: ++c->out->unknown_lower_bounds; return 0;
    }
}

static bool dc_array(dc_context *c, const xx_dwarf_die *d, xx_ctype_type *t, unsigned depth)
{
    const xx_dwarf_die *child = NULL;
    const xx_dwarf_die *dims[256];
    size_t n = 0, i, budget = c->count + 1;
    uint32_t element = dc_target(c, d, XX_DW_AT_TYPE, depth);
    while (dc_children(c, d, &child, &budget)) {
        if (child->tag != XX_DW_TAG_SUBRANGE_TYPE && child->tag != XX_DW_TAG_GENERIC_SUBRANGE) continue;
        if (n >= c->max_depth) return dc_fail(c, "array rank limit");
        dims[n++] = child;
    }
    if (!n) { t->kind = XX_CTYPE_ARRAY; t->element = element; return true; }
    for (i = n; i > 0; --i) {
        xx_ctype_type a = {0};
        const xx_dwarf_attribute *count_attr = dc_attr(c, dims[i - 1], XX_DW_AT_COUNT);
        int64_t lower = 0, upper;
        uint64_t stride, element_size;
        a.kind = XX_CTYPE_ARRAY; a.element = element;
        if (count_attr) a.element_count = dc_uint(count_attr, 0);
        else if (dc_constant(c, dc_attr(c, dims[i - 1], XX_DW_AT_UPPER_BOUND), &upper)) {
            const xx_dwarf_attribute *lb = dc_attr(c, dims[i - 1], XX_DW_AT_LOWER_BOUND);
            if (lb && !dc_constant(c, lb, &lower)) lower = upper;
            if (!lb) lower = dc_lower_bound(c, d);
            if (upper >= lower) {
                uint64_t distance = (uint64_t)upper - (uint64_t)lower;
                if (distance == UINT64_MAX) return dc_fail(c, "array bound overflow");
                a.element_count = distance + 1;
            }
        }
        stride = dc_u(c, dims[i - 1], XX_DW_AT_BYTE_STRIDE, 0);
        if (!stride && i == n) stride = dc_u(c, d, XX_DW_AT_BYTE_STRIDE, 0);
        if (!stride) {
            uint64_t bits = dc_u(c, dims[i - 1], XX_DW_AT_BIT_STRIDE, 0);
            if (bits && bits % 8 == 0) stride = bits / 8;
        }
        a.stride = stride; element_size = dc_size(c, element, 0);
        if (!stride) stride = element_size;
        if (stride && a.element_count > UINT64_MAX / stride) return dc_fail(c, "array size overflow");
        a.size = stride * a.element_count;
        if (i == 1) {
            uint64_t explicit_size = t->size;
            t->kind = a.kind; t->element = a.element; t->size = a.size;
            t->element_count = a.element_count; t->stride = a.stride;
            if (explicit_size) t->size = explicit_size;
        } else {
            element = dc_add(c, &a);
            if (!element) return false;
        }
    }
    return true;
}

static bool dc_location(dc_context *c, const xx_dwarf_attribute *a, xx_ctype_field *f)
{
    int64_t offset;
    const xx_dwarf_unit *unit;
    f->offset = -1; f->vbptr_offset = -1;
    if (!a) return false;
    unit = xx_dwarf_get_unit(c->dwarf, a->unit_index);
    /* Location-list offsets are not object-relative constants. In DWARF 2/3
     * data4/data8 also encode this class; DWARF 4+ constants keep their meaning. */
    if (a->form == XX_DW_FORM_SEC_OFFSET || (unit && unit->version <= 3 &&
        (a->form == XX_DW_FORM_DATA4 || a->form == XX_DW_FORM_DATA8))) {
        f->location_is_dynamic = true; ++c->out->dynamic_locations;
        return false;
    }
    if (a->kind == XX_DWARF_VALUE_BLOCK) {
        const uint8_t *bytes = xx_dwarf_get_attribute_block(c->dwarf, a);
        uint8_t *copy;
        if (!bytes || a->data_size > SIZE_MAX) return false;
        copy = (uint8_t *)xx_arena_alloc_array(&c->out->db.arena, (size_t)a->data_size, 1);
        if (!copy) { dc_fail(c, "allocation failure"); return false; }
        memcpy(copy, bytes, (size_t)a->data_size);
        f->location_expression = copy; f->location_expression_size = (size_t)a->data_size;
    }
    if (dc_constant(c, a, &offset) && offset >= 0) { f->offset = offset; return true; }
    f->location_is_dynamic = true; ++c->out->dynamic_locations;
    return false;
}

static uint32_t dc_bitfield(dc_context *c, const xx_dwarf_die *d, const xx_ctype_type *parent, xx_ctype_field *f)
{
    xx_ctype_type b = {0}, storage = {0};
    uint64_t width = dc_u(c, d, XX_DW_AT_BIT_SIZE, 0);
    uint64_t unit = dc_u(c, d, XX_DW_AT_BYTE_SIZE, dc_size(c, f->type, 0));
    uint64_t position = 0, data = dc_u(c, d, XX_DW_AT_DATA_BIT_OFFSET, UINT64_MAX);
    b.kind = XX_CTYPE_BITFIELD; b.element = f->type; b.declared_type = f->type;
    if (!unit || unit > UINT32_MAX / 8 || width > UINT32_MAX) { dc_fail(c, "invalid bit field size"); return 0; }
    if (c->native_classes) {
        /* Preserve allocation-order positions, even across a packed unit. */
        if (data != UINT64_MAX) {
            if (data / 8 > INT64_MAX) { dc_fail(c, "bit field offset overflow"); return 0; }
            f->offset = (int64_t)(data / 8); position = data % 8;
        } else {
            int64_t old = 0, relative;
            const xx_dwarf_attribute *a = dc_inherit(c, d, XX_DW_AT_BIT_OFFSET, 0);
            if ((a && !dc_constant(c, a, &old)) || old < -(int64_t)UINT32_MAX || old > UINT32_MAX) {
                dc_fail(c, "invalid legacy bit offset"); return 0;
            }
            /* A packed field may cross the nominal unit. Clang describes
             * this with a negative DW_AT_bit_offset on little endian; on
             * big endian, old + width may exceed the declared unit's bits. */
            relative = c->out->big_endian ? old : (int64_t)(unit * 8) - (int64_t)width - old;
            if (relative < 0) {
                int64_t bytes = (-relative + 7) / 8;
                if (f->offset < bytes) { dc_fail(c, "bit field before object"); return 0; }
                f->offset -= bytes; relative += bytes * 8;
            }
            if (f->offset >= 0) {
                if ((uint64_t)relative / 8 > (uint64_t)INT64_MAX - (uint64_t)f->offset) {
                    dc_fail(c, "bit field offset overflow"); return 0;
                }
                f->offset += relative / 8; relative %= 8;
            }
            if ((uint64_t)relative > UINT32_MAX) { dc_fail(c, "bit field position overflow"); return 0; }
            position = (uint64_t)relative;
        }
        b.bit_position = (uint32_t)position; b.bit_size = (uint32_t)width;
        return dc_add(c, &b);
    }
    if (data != UINT64_MAX) {
        uint64_t byte = (data / (unit * 8)) * unit;
        if (byte > INT64_MAX) { dc_fail(c, "bit field offset overflow"); return 0; }
        f->offset = (int64_t)byte; position = data - byte * 8;
    } else {
        uint64_t old = dc_u(c, d, XX_DW_AT_BIT_OFFSET, 0);
        if (old > unit * 8 || width > unit * 8 - old) { dc_fail(c, "invalid legacy bit offset"); return 0; }
        position = c->out->big_endian ? old : unit * 8 - old - width;
    }
    /* DWARF reports the declared integer type, whose bytes may exceed the
     * actual allocation unit in a packed/short record. Preserve declared_type
     * and choose an integer of the real storage width for the layout writer.
     * This remaining-size heuristic handles omitted allocation-unit sizes;
     * the 1/2/4/8 restriction selects representable integer storage widths. */
    if (f->offset >= 0 && (uint64_t)f->offset < parent->size && unit > parent->size - (uint64_t)f->offset) {
        uint64_t remaining = parent->size - (uint64_t)f->offset;
        if (remaining <= 8 && (remaining == 1 || remaining == 2 || remaining == 4 || remaining == 8)) unit = remaining;
    }
    if (position + width > unit * 8) {
        /* Heuristic: rebase by whole bytes when truncation leaves the field
         * outside the unit, retaining its intra-byte bit position. */
        uint64_t delta = position / 8;
        if (delta && f->offset >= 0 && delta <= (uint64_t)INT64_MAX - (uint64_t)f->offset) {
            f->offset += (int64_t)delta; position %= 8;
        }
    }
    if (position + width > unit * 8) { dc_fail(c, "bit field exceeds storage"); return 0; }
    if (unit != dc_size(c, f->type, 0)) {
        xx_ctype_type original = xx_ctype_get(&c->out->db, f->type);
        unsigned steps = 0;
        while ((original.kind == XX_CTYPE_MODIFIER || original.kind == XX_CTYPE_ENUM) && steps++ < c->max_depth)
            original = xx_ctype_get(&c->out->db, original.element);
        dc_integer(&storage, unit, original.is_signed);
        b.element = dc_add(c, &storage);
    }
    b.bit_position = (uint32_t)position; b.bit_size = (uint32_t)width;
    return dc_add(c, &b);
}

static bool dc_fields(dc_context *c, const xx_dwarf_die *d, xx_ctype_type *t, unsigned depth)
{
    const xx_dwarf_die *child = NULL;
    xx_ctype_field *fields;
    size_t count = 0, budget = c->count + 1;
    bool negative = false;
    while (dc_children(c, d, &child, &budget)) ++count;
    fields = count ? (xx_ctype_field *)xx_arena_alloc_array(&c->out->db.arena, count, sizeof(*fields)) : NULL;
    if (count && !fields) return false;
    child = NULL; budget = c->count + 1; count = 0;
    while (dc_children(c, d, &child, &budget)) {
        xx_ctype_field f = {0};
        const xx_dwarf_attribute *value;
        f.offset = -1; f.vbptr_offset = -1;
        f.access = dc_access(c, child, d->tag);
        f.is_compiler_generated = dc_u(c, child, XX_DW_AT_ARTIFICIAL, 0) != 0;
        f.alignment = dc_u(c, child, XX_DW_AT_ALIGNMENT, 0);
        f.name = xx_ctype_strdup(&c->out->db, dc_name(c, child));
        if (!f.name) return false;
        if (child->tag == XX_DW_TAG_ENUMERATOR) {
            f.kind = XX_CTYPE_FIELD_ENUMERATE;
            f.value_leaf = XX_CTYPE_NUM_OTHER; /* Unsupported constants remain unset. */
            value = dc_attr(c, child, XX_DW_AT_CONST_VALUE);
            if (value && value->kind == XX_DWARF_VALUE_UNSIGNED) {
                memcpy(&f.value, &value->unsigned_value, sizeof(f.value));
                f.value_leaf = XX_CTYPE_NUM_U64; f.has_value = true;
            } else if (dc_constant(c, value, &f.value)) {
                f.value_leaf = XX_CTYPE_NUM_S64; f.has_value = true; f.value_is_signed = true;
                if (f.value < 0) negative = true;
            }
        } else if (child->tag == XX_DW_TAG_MEMBER || child->tag == XX_DW_TAG_VARIABLE) {
            const xx_dwarf_attribute *location = dc_inherit(c, child, XX_DW_AT_DATA_MEMBER_LOCATION, 0);
            bool data_bits = dc_attr(c, child, XX_DW_AT_DATA_BIT_OFFSET) != NULL;
            f.type = dc_target(c, child, XX_DW_AT_TYPE, depth);
            value = dc_inherit(c, child, XX_DW_AT_CONST_VALUE, 0);
            f.kind = (child->tag == XX_DW_TAG_VARIABLE || (!location && !data_bits &&
                (value || dc_u(c, child, XX_DW_AT_EXTERNAL, 0) || dc_u(c, child, XX_DW_AT_DECLARATION, 0)))) ? XX_CTYPE_FIELD_STATIC : XX_CTYPE_FIELD_MEMBER;
            if (f.kind == XX_CTYPE_FIELD_STATIC) {
                if (value && (value->kind == XX_DWARF_VALUE_SIGNED || value->kind == XX_DWARF_VALUE_UNSIGNED)) {
                    f.has_value = true; f.value_is_signed = value->kind == XX_DWARF_VALUE_SIGNED;
                    if (f.value_is_signed) f.value = value->signed_value;
                    else memcpy(&f.value, &value->unsigned_value, sizeof(f.value));
                    f.value_leaf = f.value_is_signed ? XX_CTYPE_NUM_S64 : XX_CTYPE_NUM_U64;
                }
            } else {
                if (location) (void)dc_location(c, location, &f);
                else if (d->tag == XX_DW_TAG_UNION_TYPE || data_bits) f.offset = 0;
                if (dc_attr(c, child, XX_DW_AT_BIT_SIZE)) f.type = dc_bitfield(c, child, t, &f);
                if (!strncmp(f.name, "_vptr$", 6) || !strncmp(f.name, "_vptr.", 6)) f.kind = XX_CTYPE_FIELD_VFUNCTAB;
            }
        } else if (child->tag == XX_DW_TAG_INHERITANCE) {
            uint64_t virt = dc_u(c, child, XX_DW_AT_VIRTUALITY, 0);
            f.kind = virt ? XX_CTYPE_FIELD_VBASE : XX_CTYPE_FIELD_BASE;
            f.type = dc_target(c, child, XX_DW_AT_TYPE, depth);
            (void)dc_location(c, dc_attr(c, child, XX_DW_AT_DATA_MEMBER_LOCATION), &f);
            /* Itanium has no separate vbptr. vbptr_offset stays -1; a dynamic
             * base has its expression, and the explicit writer leaves padding. */
        } else if (child->tag == XX_DW_TAG_SUBPROGRAM || child->tag == XX_DW_TAG_SUBROUTINE) {
            xx_ctype_type fn;
            int64_t slot;
            uint64_t virt = dc_u(c, child, XX_DW_AT_VIRTUALITY, 0);
            f.kind = XX_CTYPE_FIELD_METHOD;
            f.type = dc_build(c, dc_index(c, child), depth + 1);
            fn = xx_ctype_get(&c->out->db, f.type);
            f.is_compiler_generated = dc_u(c, child, XX_DW_AT_ARTIFICIAL, 0) != 0;
            f.property = virt == XX_DW_VIRTUALITY_PURE_VIRTUAL ? XX_CTYPE_MPROP_PUREVIRT :
                         virt ? XX_CTYPE_MPROP_VIRTUAL : fn.this_type ? XX_CTYPE_MPROP_VANILLA : XX_CTYPE_MPROP_STATIC;
            if (dc_location(c, dc_inherit(c, child, XX_DW_AT_VTABLE_ELEM_LOCATION, 0), &f) && (slot = f.offset) >= 0 &&
                (uint64_t)slot <= (uint64_t)INT64_MAX / c->out->pointer_size) {
                f.has_vtable_offset = true; f.vtable_offset = slot * (int64_t)c->out->pointer_size;
                /* A DWARF vtable slot does not distinguish an introduction
                 * from an override. The native writer matches base signatures. */
                if (!c->native_classes) {
                    if (f.property == XX_CTYPE_MPROP_VIRTUAL) f.property = XX_CTYPE_MPROP_INTRO;
                    if (f.property == XX_CTYPE_MPROP_PUREVIRT) f.property = XX_CTYPE_MPROP_PUREINTRO;
                }
            }
            f.offset = -1; /* A method's location is a vtable slot, not a data-member offset. */
            /* Parameter names, excluding the artificial object parameter. */
            if (fn.arg_count) {
                const char **names = (const char **)xx_arena_alloc_array(&c->out->db.arena, fn.arg_count, sizeof(*names));
                const xx_dwarf_die *param = NULL;
                size_t pn = 0, pb = c->count + 1;
                if (!names) return false;
                while (dc_children(c, child, &param, &pb)) {
                    if (param->tag != XX_DW_TAG_FORMAL_PARAMETER || dc_u(c, param, XX_DW_AT_ARTIFICIAL, 0)) continue;
                    if (pn >= fn.arg_count) break;
                    names[pn++] = xx_ctype_strdup(&c->out->db, dc_name(c, param));
                }
                if (pn == fn.arg_count) { f.param_names = names; f.param_name_count = pn; }
            }
        } else if (dc_type_tag(child->tag) && child->tag != XX_DW_TAG_SUBRANGE_TYPE) {
            f.kind = XX_CTYPE_FIELD_NESTED;
            f.type = dc_build(c, dc_index(c, child), depth + 1);
        } else continue;
        fields[count++] = f;
    }
    t->fields.items = fields; t->fields.count = count;
    if (t->kind == XX_CTYPE_ENUM && !t->element) {
        xx_ctype_type underlying = {0};
        dc_integer(&underlying, t->size ? t->size : 4, negative);
        t->element = dc_add(c, &underlying);
    }
    return !c->failed && !c->out->db.arena.failed;
}

static uint32_t dc_build(dc_context *c, size_t index, unsigned depth)
{
    const xx_dwarf_die *d;
    const xx_dwarf_unit *unit;
    xx_ctype_type t = {0};
    uint32_t id;
    bool ok = true;
    if (index >= c->count || !c->nodes[index].id || c->failed) return 0;
    id = c->nodes[index].id;
    if (c->nodes[index].state) return id;
    if (depth >= c->max_depth) { dc_fail(c, "type recursion depth limit"); return 0; }
    c->nodes[index].state = 1;
    d = xx_dwarf_get_die(c->dwarf, index);
    unit = xx_dwarf_get_unit(c->dwarf, d->unit_index);
    t.id = id; t.is_valid = true;
    t.name = dc_qualified(c, d); t.tag = t.name;
    if (!t.name) { dc_fail(c, "allocation failure or name depth"); return 0; }
    t.size = dc_u(c, d, XX_DW_AT_BYTE_SIZE, 0);
    t.alignment = dc_u(c, d, XX_DW_AT_ALIGNMENT, 0);
    if (c->native_classes) {
        const xx_dwarf_die *cu = xx_dwarf_get_die(c->dwarf, unit->die_index);
        uint64_t language = dc_u(c, cu, XX_DW_AT_LANGUAGE, 0);
        bool modern = language == XX_DW_LANG_C_PLUS_PLUS_11 || language == XX_DW_LANG_C_PLUS_PLUS_14 ||
            language == XX_DW_LANG_C_PLUS_PLUS_17 || language == XX_DW_LANG_C_PLUS_PLUS_20 || language == XX_DW_LANG_C_PLUS_PLUS_23;
        if (unit->producer && strstr(unit->producer, "clang")) t.pod_rule = modern ? 1 : 3;
        else if (unit->producer && strstr(unit->producer, "GNU")) t.pod_rule = 2;
        t.defaulted = (uint8_t)dc_u(c, d, XX_DW_AT_DEFAULTED, 0);
        t.record_pass_by_value = dc_u(c, d, XX_DW_AT_CALLING_CONVENTION, 0) == 5;
    }
    /* DW_AT_declaration describes this DIE. Inheriting it from a named
     * specification would turn a complete definition back into a forward. */
    t.is_forward_ref = dc_uint(dc_attr(c, d, XX_DW_AT_DECLARATION), 0) != 0;
    if (t.is_forward_ref) c->forward_attrs[id] = (uint8_t)((dc_inherit(c, d, XX_DW_AT_BYTE_SIZE, 0) ? 1 : 0) |
        (dc_inherit(c, d, XX_DW_AT_TYPE, 0) ? 2 : 0));
    /* Publish the kind/size before following cycles (e.g. methods -> owner). */
    if (dc_udt(d->tag)) {
        t.kind = d->tag == XX_DW_TAG_CLASS_TYPE ? XX_CTYPE_CLASS : d->tag == XX_DW_TAG_UNION_TYPE ? XX_CTYPE_UNION :
                 d->tag == XX_DW_TAG_INTERFACE_TYPE ? XX_CTYPE_INTERFACE : XX_CTYPE_STRUCT;
        c->out->db.items[id] = t;
        t.definition = dc_target(c, d, XX_DW_AT_SIGNATURE, depth);
        ok = dc_fields(c, d, &t, depth);
    } else switch (d->tag) {
        case XX_DW_TAG_BASE_TYPE: dc_base(c, d, &t); break;
        case XX_DW_TAG_POINTER_TYPE: case XX_DW_TAG_REFERENCE_TYPE: case XX_DW_TAG_RVALUE_REFERENCE_TYPE:
        case XX_DW_TAG_PTR_TO_MEMBER_TYPE:
            t.kind = d->tag == XX_DW_TAG_REFERENCE_TYPE ? XX_CTYPE_LVALUE_REFERENCE :
                     d->tag == XX_DW_TAG_RVALUE_REFERENCE_TYPE ? XX_CTYPE_RVALUE_REFERENCE : XX_CTYPE_POINTER;
            t.element = dc_target(c, d, XX_DW_AT_TYPE, depth);
            if (d->tag == XX_DW_TAG_PTR_TO_MEMBER_TYPE) {
                xx_ctype_type target = xx_ctype_get(&c->out->db, t.element);
                t.containing_type = dc_target(c, d, XX_DW_AT_CONTAINING_TYPE, depth);
                t.kind = target.kind == XX_CTYPE_FUNCTION || target.kind == XX_CTYPE_MEMBER_FUNCTION ?
                         XX_CTYPE_MEMBER_POINTER_FUNCTION : XX_CTYPE_MEMBER_POINTER_DATA;
                if (!t.size) t.size = (uint64_t)unit->address_size * (t.kind == XX_CTYPE_MEMBER_POINTER_FUNCTION ? 2 : 1);
            } else if (!t.size) t.size = unit->address_size;
            break;
        case XX_DW_TAG_CONST_TYPE: case XX_DW_TAG_VOLATILE_TYPE: case XX_DW_TAG_RESTRICT_TYPE:
        case XX_DW_TAG_ATOMIC_TYPE: case XX_DW_TAG_TYPEDEF: case XX_DW_TAG_PACKED_TYPE:
        case XX_DW_TAG_IMMUTABLE_TYPE: case XX_DW_TAG_MUTABLE_TYPE: case XX_DW_TAG_SHARED_TYPE:
        case XX_DW_TAG_TEMPLATE_ALIAS:
            t.kind = XX_CTYPE_MODIFIER; t.element = dc_target(c, d, XX_DW_AT_TYPE, depth);
            t.is_const = d->tag == XX_DW_TAG_CONST_TYPE || d->tag == XX_DW_TAG_IMMUTABLE_TYPE;
            t.is_volatile = d->tag == XX_DW_TAG_VOLATILE_TYPE;
            t.is_restrict = d->tag == XX_DW_TAG_RESTRICT_TYPE; t.is_atomic = d->tag == XX_DW_TAG_ATOMIC_TYPE;
            break;
        case XX_DW_TAG_ARRAY_TYPE: ok = dc_array(c, d, &t, depth); break;
        case XX_DW_TAG_ENUMERATION_TYPE:
            t.kind = XX_CTYPE_ENUM; t.element = dc_target(c, d, XX_DW_AT_TYPE, depth);
            t.is_scoped = dc_u(c, d, XX_DW_AT_ENUM_CLASS, 0) != 0;
            t.definition = dc_target(c, d, XX_DW_AT_SIGNATURE, depth);
            ok = dc_fields(c, d, &t, depth); break;
        case XX_DW_TAG_SUBROUTINE_TYPE: case XX_DW_TAG_SUBPROGRAM: case XX_DW_TAG_SUBROUTINE:
            ok = dc_function(c, d, &t, depth); break;
        case XX_DW_TAG_UNSPECIFIED_TYPE:
            t.kind = XX_CTYPE_PRIMITIVE;
            if (strstr(dc_name(c, d), "nullptr")) {
                dc_integer(&t, unit->address_size, false);
                t.cpp_spelling = "decltype(nullptr)";
                t.category = XX_CTYPE_CATEGORY_UNKNOWN;
            } else if (!t.size) { t.primitive = XX_CTYPE_PRIM_VOID; t.category = XX_CTYPE_CATEGORY_VOID; }
            break;
        default: t.kind = XX_CTYPE_PRIMITIVE; ++c->out->opaque_types; break;
    }
    if (!ok || c->out->db.arena.failed) { dc_fail(c, "allocation failure or invalid type"); return 0; }
    c->out->db.items[id] = t;
    c->nodes[index].state = 2;
    return id;
}

typedef struct dc_named { const char *name; uint32_t id; } dc_named;
static int dc_named_compare(const void *a, const void *b)
{
    const dc_named *x = (const dc_named *)a, *y = (const dc_named *)b;
    int cmp = strcmp(x->name, y->name);
    return cmp ? cmp : x->id < y->id ? -1 : x->id != y->id;
}

/* Structural comparison follows type references with a bounded pair stack.
 * An already active pair is a recursive equality assumption (coinduction).
 * No merging by name/size alone: every data/base/vptr/enum entry is compared. */
typedef struct dc_pair { uint32_t a, b; } dc_pair;
static bool dc_layout_field(xx_ctype_field_kind kind)
{
    return kind == XX_CTYPE_FIELD_MEMBER || kind == XX_CTYPE_FIELD_BASE || kind == XX_CTYPE_FIELD_VBASE ||
           kind == XX_CTYPE_FIELD_IVBASE || kind == XX_CTYPE_FIELD_VFUNCTAB || kind == XX_CTYPE_FIELD_ENUMERATE;
}

static bool dc_equal(dc_context *c, uint32_t a, uint32_t b, dc_pair *pairs, unsigned depth)
{
    xx_ctype_type x, y;
    size_t i, xi = 0, yi = 0;
    if (a == b) return true;
    if (!c->compare_budget) return false;
    --c->compare_budget;
    for (i = 0; i < depth; ++i) if (pairs[i].a == a && pairs[i].b == b) return true;
    if (depth >= c->max_depth) return false;
    pairs[depth].a = a; pairs[depth].b = b;
    x = xx_ctype_get(&c->out->db, a); y = xx_ctype_get(&c->out->db, b);
    if (strcmp(x.name ? x.name : "", y.name ? y.name : "")) return false;
    if (x.kind != y.kind && !(x.kind >= XX_CTYPE_STRUCT && x.kind <= XX_CTYPE_CLASS &&
        y.kind >= XX_CTYPE_STRUCT && y.kind <= XX_CTYPE_CLASS)) return false;
    /* Named declarations may omit layout, but explicit constraints must agree.
     * In particular, a synthesized enum underlying type is not a constraint. */
    if ((x.is_forward_ref || y.is_forward_ref) && x.name && x.name[0]) {
        uint8_t xf = x.is_forward_ref ? c->forward_attrs[a] : 0;
        uint8_t yf = y.is_forward_ref ? c->forward_attrs[b] : 0;
        if (((xf | yf) & 1) && x.size != y.size) return false;
        if (((xf | yf) & 2) && !dc_equal(c, x.element, y.element, pairs, depth + 1)) return false;
        return true;
    }
    if (c->native_classes && (x.alignment != y.alignment || x.pod_rule != y.pod_rule ||
        x.defaulted != y.defaulted || x.record_pass_by_value != y.record_pass_by_value)) return false;
    if (x.size != y.size || x.primitive != y.primitive || x.category != y.category || x.is_const != y.is_const ||
        x.is_volatile != y.is_volatile || x.is_atomic != y.is_atomic || x.is_restrict != y.is_restrict ||
        x.element_count != y.element_count || x.stride != y.stride || x.bit_size != y.bit_size ||
        x.bit_position != y.bit_position || x.is_scoped != y.is_scoped || x.is_signed != y.is_signed ||
        x.arg_count != y.arg_count || x.variadic != y.variadic || x.args_unspecified != y.args_unspecified) return false;
    if (!dc_equal(c, x.element, y.element, pairs, depth + 1)) return false;
    for (i = 0; i < x.arg_count; ++i) if (!dc_equal(c, x.args[i], y.args[i], pairs, depth + 1)) return false;
    for (;;) {
        const xx_ctype_field *f, *g;
        while (xi < x.fields.count && !dc_layout_field(x.fields.items[xi].kind)) ++xi;
        while (yi < y.fields.count && !dc_layout_field(y.fields.items[yi].kind)) ++yi;
        if (xi == x.fields.count || yi == y.fields.count) return xi == x.fields.count && yi == y.fields.count;
        f = &x.fields.items[xi++]; g = &y.fields.items[yi++];
        if (c->native_classes && f->alignment != g->alignment) return false;
        if (f->kind != g->kind || f->offset != g->offset || f->bit_offset != g->bit_offset || f->value != g->value ||
            f->value_leaf != g->value_leaf ||
            f->location_expression_size != g->location_expression_size ||
            strcmp(f->name ? f->name : "", g->name ? g->name : "")) return false;
        if (f->location_expression_size && memcmp(f->location_expression, g->location_expression, f->location_expression_size)) return false;
        if (!dc_equal(c, f->type, g->type, pairs, depth + 1)) return false;
    }
}

static uint32_t dc_canonical(uint32_t *map, uint32_t id)
{
    uint32_t root = id;
    while (map[root] != root) root = map[root];
    while (map[id] != id) { uint32_t next = map[id]; map[id] = root; id = next; }
    return root;
}

static bool dc_merge(dc_context *c)
{
    xx_ctype_db *db = &c->out->db;
    uint32_t *map, *roots;
    dc_named *names;
    dc_pair pairs[256];
    size_t i, n = 0, start;
    bool *seen;
    map = (uint32_t *)xx_arena_alloc_array(&db->arena, db->count, sizeof(*map));
    names = (dc_named *)xx_arena_alloc_array(&db->arena, db->count, sizeof(*names));
    roots = (uint32_t *)xx_arena_alloc_array(&db->arena, db->count, sizeof(*roots));
    seen = (bool *)xx_arena_alloc_array(&db->arena, db->count, sizeof(*seen));
    if (!map || !names || !roots || !seen) return false;
    for (i = 0; i < db->count; ++i) {
        xx_ctype_type *t = &db->items[i];
        map[i] = (uint32_t)i;
        if (t->is_valid && t->kind >= XX_CTYPE_ENUM && t->kind <= XX_CTYPE_INTERFACE && t->name && t->name[0]) {
            names[n].name = t->name; names[n++].id = (uint32_t)i;
        }
    }
    qsort(names, n, sizeof(*names), dc_named_compare);
    for (start = 0; start < n;) {
        size_t end = start + 1, j, k;
        while (end < n && !strcmp(names[start].name, names[end].name)) ++end;
        for (j = start; j < end; ++j) {
            uint32_t id = names[j].id;
            xx_ctype_type *t = &db->items[id];
            c->compare_budget = 100000;
            if (t->is_forward_ref && t->definition && t->definition != id &&
                !db->items[t->definition].is_forward_ref && db->items[t->definition].kind == t->kind) {
                if (dc_equal(c, id, t->definition, pairs, 0)) map[id] = t->definition;
                else t->definition = 0; /* A conflicting signature is not a usable definition. */
            }
            for (k = start; k < j && map[id] == id; ++k) {
                uint32_t other = dc_canonical(map, names[k].id);
                xx_ctype_type *u = &db->items[other];
                if (other == id || u->is_forward_ref) continue;
                if (t->kind != u->kind && !(t->kind >= XX_CTYPE_STRUCT && u->kind >= XX_CTYPE_STRUCT &&
                    t->kind <= XX_CTYPE_CLASS && u->kind <= XX_CTYPE_CLASS)) continue;
                c->compare_budget = 100000;
                if (dc_equal(c, id, other, pairs, 0)) {
                    /* Prefer the representative with more method/nested/static
                     * metadata when otherwise identical CUs elide some of it. */
                    if (!t->is_forward_ref && t->fields.count > u->fields.count) map[other] = id;
                    else map[id] = other;
                }
            }
            if (t->is_forward_ref && map[id] == id) {
                for (k = j + 1; k < end; ++k) {
                    xx_ctype_type *u = &db->items[names[k].id];
                    c->compare_budget = 100000;
                    if (!u->is_forward_ref && (u->kind == t->kind ||
                        (u->kind >= XX_CTYPE_STRUCT && u->kind <= XX_CTYPE_CLASS && t->kind >= XX_CTYPE_STRUCT && t->kind <= XX_CTYPE_CLASS))) {
                        if (dc_equal(c, id, names[k].id, pairs, 0)) { map[id] = names[k].id; break; }
                    }
                }
            }
        }
        start = end;
    }
    for (i = 0; i < db->count; ++i) (void)dc_canonical(map, (uint32_t)i);
    for (i = 0; i < db->count; ++i) {
        xx_ctype_type *t = &db->items[i];
        size_t j;
        if (map[i] != i) { t->is_forward_ref = true; t->definition = map[i]; ++c->out->merged_types; }
        else if (t->definition) t->definition = map[t->definition];
        t->element = map[t->element]; t->this_type = map[t->this_type];
        t->containing_type = map[t->containing_type]; t->declared_type = map[t->declared_type];
        for (j = 0; j < t->arg_count; ++j) ((uint32_t *)t->args)[j] = map[t->args[j]];
        for (j = 0; j < t->fields.count; ++j) {
            xx_ctype_field *f = &((xx_ctype_field *)t->fields.items)[j];
            f->type = map[f->type]; f->vbptr_type = map[f->vbptr_type];
        }
    }
    for (i = 0; i < c->count; ++i) if (c->nodes[i].selected && c->nodes[i].id) {
        uint32_t id = map[c->nodes[i].id];
        xx_ctype_kind kind = db->items[id].kind;
        if (kind >= XX_CTYPE_ENUM && kind <= XX_CTYPE_INTERFACE && !seen[id]) { roots[c->out->root_count++] = id; seen[id] = true; }
    }
    c->out->roots = roots;
    return true;
}

/* The explicit writer accounts for a bit group's entire integer unit, but
 * Clang/GCC pack(1) would allocate only the bits actually declared. Make the
 * unused trailing storage explicit in this adapter's model. This changes no
 * PDB writer code or output. Padding uses an unsigned integer, so a _Bool
 * group's unused bits do not become an invalid wide _Bool bit field. */
static bool dc_bit_padding(dc_context *c)
{
    xx_ctype_db *db = &c->out->db;
    size_t i, original_count = db->count;
    for (i = 1; i < original_count; ++i) {
        xx_ctype_type owner = db->items[i];
        xx_ctype_field *copy;
        size_t j, used = 0;
        if (owner.kind < XX_CTYPE_STRUCT || owner.kind > XX_CTYPE_INTERFACE || !owner.fields.count) continue;
        if (owner.fields.count > SIZE_MAX / 2) return dc_fail(c, "field count overflow");
        copy = (xx_ctype_field *)xx_arena_alloc_array(&db->arena, owner.fields.count * 2, sizeof(*copy));
        if (!copy) return false;
        for (j = 0; j < owner.fields.count; ++j) {
            xx_ctype_field f = owner.fields.items[j];
            xx_ctype_type bit = xx_ctype_get(db, f.type);
            uint64_t unit, end;
            bool continues = false;
            copy[used++] = f;
            if (f.kind != XX_CTYPE_FIELD_MEMBER || f.offset < 0 || bit.kind != XX_CTYPE_BITFIELD || !bit.bit_size) continue;
            unit = dc_size(c, bit.element, 0);
            end = (uint64_t)bit.bit_position + bit.bit_size + f.bit_offset;
            if (!unit || unit > UINT32_MAX / 8 || end >= unit * 8) continue;
            if (j + 1 < owner.fields.count) {
                const xx_ctype_field *next = &owner.fields.items[j + 1];
                xx_ctype_type nb = xx_ctype_get(db, next->type);
                continues = next->kind == XX_CTYPE_FIELD_MEMBER && next->offset == f.offset && nb.kind == XX_CTYPE_BITFIELD &&
                            dc_size(c, nb.element, 0) == unit && (uint64_t)nb.bit_position + next->bit_offset >= end;
            }
            if (!continues) {
                xx_ctype_type padding = {0}, storage = {0};
                xx_ctype_field pf = {0};
                dc_integer(&storage, unit, false);
                padding.kind = XX_CTYPE_BITFIELD; padding.element = dc_add(c, &storage);
                if (!padding.element) return false;
                padding.bit_position = (uint32_t)end; padding.bit_size = (uint32_t)(unit * 8 - end);
                pf.kind = XX_CTYPE_FIELD_MEMBER; pf.type = dc_add(c, &padding); pf.offset = f.offset;
                pf.name = "_xxdw_bit_padding"; pf.access = f.access; pf.is_compiler_generated = true;
                if (!pf.type) return false;
                copy[used++] = pf;
            }
        }
        db->items[i].fields.items = copy; db->items[i].fields.count = used;
    }
    return true;
}

static xx_dwarf_ctype_language dc_language(uint64_t language)
{
    switch (language) {
        case XX_DW_LANG_C89: case XX_DW_LANG_C: case XX_DW_LANG_C99: case XX_DW_LANG_C11:
        case XX_DW_LANG_C17: case XX_DW_LANG_C23: return XX_DWARF_CTYPE_C;
        case XX_DW_LANG_C_PLUS_PLUS: case XX_DW_LANG_C_PLUS_PLUS_03: case XX_DW_LANG_C_PLUS_PLUS_11:
        case XX_DW_LANG_C_PLUS_PLUS_14: case XX_DW_LANG_C_PLUS_PLUS_17:
        case XX_DW_LANG_C_PLUS_PLUS_20: case XX_DW_LANG_C_PLUS_PLUS_23: return XX_DWARF_CTYPE_CPP;
        default: return XX_DWARF_CTYPE_ALL;
    }
}

void xx_dwarf_ctype_init(xx_dwarf_ctype *result)
{
    if (!result) return;
    memset(result, 0, sizeof(*result)); xx_ctype_db_init(&result->db);
}

void xx_dwarf_ctype_free(xx_dwarf_ctype *result)
{
    if (!result) return;
    xx_ctype_db_free(&result->db); memset(result, 0, sizeof(*result));
}

bool xx_dwarf_ctype_build(const xx_dwarf *dwarf, const xx_dwarf_ctype_options *options, xx_dwarf_ctype *result)
{
    dc_context c = {0};
    xx_dwarf_ctype_language filter = options ? options->language : XX_DWARF_CTYPE_ALL;
    uint64_t total = xx_dwarf_get_number_of_dies(dwarf), units = xx_dwarf_get_number_of_units(dwarf);
    uint32_t next = 1;
    size_t i;
    bool have_language = false, mixed_language = false;
    xx_ctype_type *v;
    if (!result) return false;
    xx_dwarf_ctype_free(result); xx_dwarf_ctype_init(result);
    c.dwarf = dwarf; c.out = result;
    c.native_classes = options && options->native_classes;
    c.max_depth = options && options->max_depth ? options->max_depth : 128;
    if (!dwarf || filter > XX_DWARF_CTYPE_CPP || c.max_depth > 256 || total >= UINT32_MAX || total > SIZE_MAX / sizeof(dc_node))
        return dc_fail(&c, "invalid input or limits");
    c.count = (size_t)total;
    result->big_endian = xx_dwarf_is_big_endian(dwarf);
    c.nodes = total ? (dc_node *)xx_mem_calloc((size_t)total, sizeof(*c.nodes)) : NULL;
    if (total && !c.nodes) return dc_fail(&c, "allocation failure");
    if (!xx_ctype_db_reserve(&result->db, (size_t)total + 1)) { xx_mem_free(c.nodes); return dc_fail(&c, "allocation failure"); }
    v = xx_ctype_add_type(&result->db, 0);
    if (!v) { xx_mem_free(c.nodes); return dc_fail(&c, "allocation failure"); }
    v->kind = XX_CTYPE_PRIMITIVE; v->primitive = XX_CTYPE_PRIM_VOID; v->category = XX_CTYPE_CATEGORY_VOID;
    c.forward_attrs = (uint8_t *)xx_arena_alloc_array(&result->db.arena, (size_t)total + 1, 1);
    if (!c.forward_attrs) { xx_mem_free(c.nodes); return dc_fail(&c, "allocation failure"); }
    for (i = 0; i < (size_t)units && !c.failed; ++i) {
        const xx_dwarf_unit *u = xx_dwarf_get_unit(dwarf, i);
        const xx_dwarf_die *root = xx_dwarf_get_die(dwarf, u->die_index);
        uint64_t language = dc_u(&c, root, XX_DW_AT_LANGUAGE, 0);
        size_t j, end = (size_t)u->die_index + u->die_count;
        bool selected = filter == XX_DWARF_CTYPE_ALL || dc_language(language) == filter;
        if (end > c.count || end < u->die_index) { dc_fail(&c, "invalid unit DIE range"); break; }
        if (selected) {
            if (result->pointer_size && result->pointer_size != u->address_size) { dc_fail(&c, "mixed target pointer sizes"); break; }
            result->pointer_size = u->address_size;
            if (have_language && result->source_language != language) mixed_language = true;
            else if (!have_language) result->source_language = language;
            have_language = true;
        }
        for (j = u->die_index; j < end; ++j) c.nodes[j].selected = selected;
    }
    if (mixed_language) result->source_language = 0;
    /* Assign every unit's type ids so references can cross the root filter. */
    for (i = 0; i < c.count && !c.failed; ++i) {
        const xx_dwarf_die *d = xx_dwarf_get_die(dwarf, i);
        const xx_dwarf_die *p = xx_dwarf_get_die_parent(dwarf, d);
        if (dc_type_tag(d->tag) || ((d->tag == XX_DW_TAG_SUBPROGRAM || d->tag == XX_DW_TAG_SUBROUTINE) && p && dc_udt(p->tag))) {
            xx_ctype_type *t = xx_ctype_add_type(&result->db, next);
            if (!t) { dc_fail(&c, "allocation failure"); break; }
            t->is_valid = false; c.nodes[i].id = next++;
        }
    }
    for (i = 0; i < c.count && !c.failed; ++i) if (c.nodes[i].selected) (void)dc_build(&c, i, 0);
    if (!c.failed && !c.native_classes && !dc_bit_padding(&c)) dc_fail(&c, "allocation failure padding bit fields");
    if (!c.failed && !dc_merge(&c)) dc_fail(&c, "allocation failure merging types");
    if (result->db.arena.failed) dc_fail(&c, "allocation failure");
    xx_mem_free(c.nodes);
    return !c.failed;
}
