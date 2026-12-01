/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Itanium C++ ABI 2.1, 2.2, 2.4: initialization, nonvirtual allocation,
 * virtual allocation, finalization. Private to xx_ctype_header.c.
 * Dynamic DWARF locations remain dynamic; a prediction is not a decoded
 * vtable. XXIT comments expose predictions to the compiler layout gate.
 * No MSVC layout helpers or synthetic gap bases participate in simulation.
 */
#define IT_MAX_SUBOBJECTS 4096

typedef struct it_address { cc_udt *type; uint64_t offset; } it_address;
typedef struct it_virtual {
    cc_udt *type;
    uint64_t offset;
    bool allocated, embedded, indirect_primary;
} it_virtual;

typedef struct it_layout {
    uint64_t size, align, dsize, nvsize, nvalign;
    bool empty, nearly_empty, dynamic, pod, primary_virtual;
    cc_udt *primary;
    it_address *addresses;
    size_t address_count, nv_address_count;
    it_virtual *virtuals;
    size_t virtual_count;
    uint64_t *base_offsets;
} it_layout;

typedef struct it_plan {
    it_layout layout;
    uint64_t pack, declared_align;
    uint64_t *padding; /* allocation-order bits before each model field */
    uint64_t *member_align; /* inferred field alignment when DWARF omits it */
    it_address *addresses;
    size_t address_count;
    it_virtual *virtuals;
    size_t virtual_count;
    uint64_t *base_offsets;
    const char *reason;
    bool synthetic_ctor;
    bool virtual_phase;
} it_plan;

static bool it_power2(uint64_t a) { return a && !(a & (a - 1)); }

static bool it_padding_field(cc_gen *gen, const xx_ctype_field *f)
{
    xx_ctype_type b;
    if (!f->is_compiler_generated) return false;
    b = xx_ctype_get(gen->db, f->type);
    return b.kind == XX_CTYPE_BITFIELD && !b.declared_type;
}

static bool it_target_has(cc_gen *gen, const char *part)
{
    return gen->options->target_triple && strstr(gen->options->target_triple, part) != NULL;
}

static uint64_t it_type_align(cc_gen *gen, uint32_t id, unsigned depth)
{
    xx_ctype_type t = xx_ctype_get(gen->db, id);
    cc_udt *u;
    uint64_t a;
    uint32_t bytes = 0;
    if (depth >= CC_MAX_DEPTH || !t.is_valid) return 1;
    if (t.kind == XX_CTYPE_MODIFIER || t.kind == XX_CTYPE_ARRAY || t.kind == XX_CTYPE_ENUM) {
        a = it_type_align(gen, t.element, depth + 1);
        if (t.is_atomic) {
            uint64_t size = type_size(gen, t.element, 0);
            uint64_t maximum = gen->pointer_size == 8 ? 16 : 8;
            if (size && size <= maximum) a = max_u64(a, pow2_ceil(size));
        }
        return max_u64(t.alignment, a);
    }
    if (t.kind == XX_CTYPE_BITFIELD)
        return it_type_align(gen, t.declared_type ? t.declared_type : t.element, depth + 1);
    if (udt_kind(t.kind)) {
        u = udt_of(gen, id);
        return u && u->itanium ? u->itanium->align : 1;
    }
    if (t.kind == XX_CTYPE_MEMBER_POINTER_DATA || t.kind == XX_CTYPE_MEMBER_POINTER_FUNCTION)
        return max_u64(t.alignment, gen->pointer_size);
    a = t.pointer_size ? t.pointer_size : pow2_ceil(t.size ? t.size : 1);
    if (t.kind == XX_CTYPE_PRIMITIVE) {
        primitive_name(gen, &t, &bytes);
        if (t.category == XX_CTYPE_CATEGORY_COMPLEX) a = pow2_ceil(t.size / 2);
        else if (bytes && t.category == XX_CTYPE_CATEGORY_UNKNOWN) a = 1;
    }
    /* SysV i386 aligns 64-bit scalars to four bytes; ARM AAPCS does not. */
    if (gen->pointer_size == 4 && (it_target_has(gen, "i386") || it_target_has(gen, "i486") || it_target_has(gen, "i586") || it_target_has(gen, "i686")) &&
        !it_target_has(gen, "mingw") && !it_target_has(gen, "windows") && a > 4) a = 4;
    return max_u64(a, t.alignment);
}

static bool it_add_address(cc_gen *gen, it_plan *p, cc_udt *type, uint64_t offset)
{
    it_address *a;
    size_t i;
    /* Union variants may contain the same empty type at the same address. */
    for (i = 0; i < p->address_count; ++i)
        if (p->addresses[i].type == type && p->addresses[i].offset == offset) return true;
    if (p->address_count >= IT_MAX_SUBOBJECTS) { p->reason = "empty-subobject traversal limit"; return false; }
    a = (it_address *)xx_mem_realloc_array(p->addresses, p->address_count + 1, sizeof(*a));
    if (!a) { gen->failed = true; return false; }
    p->addresses = a;
    a[p->address_count].type = type; a[p->address_count++].offset = offset;
    return true;
}

static bool it_conflicts(const it_plan *p, const it_layout *b, uint64_t offset, bool complete)
{
    size_t i, j, count = complete ? b->address_count : b->nv_address_count;
    for (i = 0; i < count; ++i) for (j = 0; j < p->address_count; ++j)
        if (b->addresses[i].type == p->addresses[j].type &&
            add_u64_sat(offset, b->addresses[i].offset) == p->addresses[j].offset) return true;
    return false;
}

static bool it_copy_addresses(cc_gen *gen, it_plan *p, const it_layout *b, uint64_t offset, bool complete)
{
    size_t i, count = complete ? b->address_count : b->nv_address_count;
    for (i = 0; i < count; ++i)
        if (!it_add_address(gen, p, b->addresses[i].type, add_u64_sat(offset, b->addresses[i].offset))) return false;
    return true;
}

static bool it_value_addresses(cc_gen *gen, it_plan *p, uint32_t id, uint64_t offset, bool copy, unsigned depth)
{
    xx_ctype_type t = xx_ctype_get(gen->db, id);
    cc_udt *u;
    uint64_t i, size, count;
    if (depth >= CC_MAX_DEPTH) return false;
    if (t.kind == XX_CTYPE_MODIFIER) return it_value_addresses(gen, p, t.element, offset, copy, depth + 1);
    if (t.kind == XX_CTYPE_ARRAY) {
        u = value_udt(gen, id);
        if (!u || !u->itanium || !u->itanium->address_count) return true;
        size = type_size(gen, t.element, 0);
        if (!size || (t.stride && t.stride != size)) return false;
        count = t.element_count ? t.element_count : t.size / size;
        if (count > IT_MAX_SUBOBJECTS) return false;
        for (i = 0; i < count; ++i)
            if (!it_value_addresses(gen, p, t.element, add_u64_sat(offset, i * size), copy, depth + 1)) return false;
        return true;
    }
    u = udt_kind(t.kind) ? udt_of(gen, id) : NULL;
    if (!u || !u->itanium) return true;
    return copy ? it_copy_addresses(gen, p, u->itanium, offset, true) : !it_conflicts(p, u->itanium, offset, true);
}

static size_t it_virtual_index(const it_plan *p, const cc_udt *u)
{
    size_t i;
    for (i = 0; i < p->virtual_count; ++i) if (p->virtuals[i].type == u) return i;
    return SIZE_MAX;
}

static bool it_collect_virtuals(cc_gen *gen, it_plan *p, cc_udt *u, unsigned depth, size_t *budget)
{
    xx_ctype_type t = xx_ctype_get(gen->db, u->index);
    size_t i;
    if (depth >= CC_MAX_DEPTH || !*budget) { p->reason = "inheritance traversal limit"; return false; }
    --*budget;
    for (i = 0; i < t.fields.count; ++i) {
        const xx_ctype_field *f = &t.fields.items[i];
        cc_udt *b;
        if (f->kind != XX_CTYPE_FIELD_BASE && f->kind != XX_CTYPE_FIELD_VBASE) continue;
        b = udt_of(gen, f->type);
        if (!b || !b->native || !b->itanium) { p->reason = "base has no verified native layout"; return false; }
        if (f->kind == XX_CTYPE_FIELD_VBASE && it_virtual_index(p, b) == SIZE_MAX) {
            it_virtual *v;
            if (p->virtual_count >= IT_MAX_SUBOBJECTS) return false;
            v = (it_virtual *)xx_mem_realloc_array(p->virtuals, p->virtual_count + 1, sizeof(*v));
            if (!v) { gen->failed = true; return false; }
            p->virtuals = v;
            memset(&v[p->virtual_count], 0, sizeof(*v));
            v[p->virtual_count++].type = b;
        }
        if (!it_collect_virtuals(gen, p, b, depth + 1, budget)) return false;
    }
    return true;
}

static void it_embed_primary(it_plan *p, const it_layout *b, uint64_t offset)
{
    size_t i;
    for (i = 0; i < b->virtual_count; ++i) if (b->virtuals[i].embedded) {
        size_t k = it_virtual_index(p, b->virtuals[i].type);
        if (k != SIZE_MAX && !p->virtuals[k].allocated) {
            p->virtuals[k].allocated = true; p->virtuals[k].embedded = !p->virtual_phase;
            p->virtuals[k].offset = add_u64_sat(offset, b->virtuals[i].offset);
        }
    }
}

static bool it_place_base(cc_gen *gen, it_plan *p, cc_udt *u, uint64_t *cursor, uint64_t *extent,
                          uint64_t *align, uint64_t *where, bool primary)
{
    const it_layout *b = u->itanium;
    uint64_t a = p->pack ? min_u64(p->pack, b->nvalign) : b->nvalign;
    uint64_t offset = primary || b->empty ? 0 : align_up_u64(*cursor, a);
    size_t attempts = 0;
    if (!primary && it_conflicts(p, b, offset, false)) {
        offset = align_up_u64(*cursor, a);
        while (it_conflicts(p, b, offset, false)) {
            if (++attempts > IT_MAX_SUBOBJECTS || offset > UINT64_MAX - a) return false;
            offset += a;
        }
    }
    if (primary && it_conflicts(p, b, offset, false)) return false;
    if (!it_copy_addresses(gen, p, b, offset, false)) return false;
    *align = max_u64(*align, a);
    *extent = max_u64(*extent, add_u64_sat(offset, b->empty ? b->size : b->nvsize));
    if (!b->empty) *cursor = max_u64(*cursor, add_u64_sat(offset, b->nvsize));
    *where = offset;
    it_embed_primary(p, b, offset);
    return true;
}

/* Clang 22 omits DW_AT_defaulted even in DWARF 5. A single-base
 * derived record with an unaligned byte immediately after the complete base
 * supplies independent tail-reuse evidence when special-member flags are absent.
 * Return -1 without such evidence; never infer from the simulator's own output. */
static int it_tail_reuse(cc_gen *gen, const cc_udt *udt)
{
    size_t i, j;
    for (i = 0; i < gen->udt_count; ++i) {
        xx_ctype_type d = xx_ctype_get(gen->db, gen->udts[i].index);
        const xx_ctype_field *base = NULL, *first = NULL;
        size_t bases = 0;
        bool dynamic = false;
        for (j = 0; j < d.fields.count; ++j) {
            const xx_ctype_field *f = &d.fields.items[j];
            if (f->kind == XX_CTYPE_FIELD_BASE || f->kind == XX_CTYPE_FIELD_VBASE) { ++bases; base = f; }
            if (f->kind == XX_CTYPE_FIELD_VFUNCTAB || f->kind == XX_CTYPE_FIELD_VBASE) dynamic = true;
            if (f->kind == XX_CTYPE_FIELD_MEMBER && !first && !it_padding_field(gen, f)) first = f;
        }
        if (!dynamic && bases == 1 && base->offset == 0 && udt_of(gen, base->type) == udt && first &&
            first->offset >= 0 && first->alignment <= 1 && type_size(gen, first->type, 0) == 1 &&
            xx_ctype_get(gen->db, first->type).kind == XX_CTYPE_PRIMITIVE) {
            if ((uint64_t)first->offset < udt->size) return 1;
            if ((uint64_t)first->offset == udt->size) return 0;
        }
    }
    return -1;
}

static bool it_defaultable_signature(cc_gen *gen, const cc_udt *udt, const cc_fn *fn, cc_fn_kind kind)
{
    xx_ctype_type method = xx_ctype_get(gen->db, fn->type_index), arg;
    unsigned depth = 0;
    if ((kind == CC_FN_CTOR || kind == CC_FN_DTOR) && !method.arg_count) return true;
    if ((kind != CC_FN_CTOR && strcmp(fn->name, "operator=")) || method.arg_count != 1) return false;
    arg = xx_ctype_get(gen->db, method.args[0]);
    if (arg.kind != XX_CTYPE_LVALUE_REFERENCE && arg.kind != XX_CTYPE_RVALUE_REFERENCE) return false;
    arg = xx_ctype_get(gen->db, arg.element);
    while (arg.kind == XX_CTYPE_MODIFIER && depth++ < CC_MAX_DEPTH) arg = xx_ctype_get(gen->db, arg.element);
    return udt_of(gen, arg.id) == udt;
}

static bool it_method_defaulted(cc_gen *gen, const cc_udt *udt, const cc_fn *fn, cc_fn_kind kind)
{
    xx_ctype_type method = xx_ctype_get(gen->db, fn->type_index);
    xx_ctype_type owner = xx_ctype_get(gen->db, udt->index);
    if (method.defaulted) return method.defaulted == 1;
    if (owner.pod_rule != 1 || !owner.record_pass_by_value) return false;
    if (kind == CC_FN_DTOR) return true;
    return it_defaultable_signature(gen, udt, fn, kind) && it_tail_reuse(gen, udt) == 0;
}

/* Without DW_AT_defaulted clang's user-provided and defaulted constructor
 * declarations can be byte-for-byte identical DWARF. Do not silently select
 * a POD rule when tail padding makes that missing fact observable. */
static bool it_unknown_defaulting(cc_gen *gen, const cc_udt *udt, const cc_class *cls)
{
    xx_ctype_type owner = xx_ctype_get(gen->db, udt->index);
    xx_buf_t name;
    size_t i;
    bool candidate = false;
    if (owner.pod_rule != 1 || !owner.record_pass_by_value || cls->base_count || cls->own_vfptr ||
        it_target_has(gen, "apple") || it_tail_reuse(gen, udt) >= 0) return false;
    for (i = 0; i < owner.fields.count; ++i) {
        const xx_ctype_field *f = &owner.fields.items[i];
        xx_ctype_type m;
        cc_udt *u;
        if (f->kind != XX_CTYPE_FIELD_MEMBER) continue;
        if (f->access == XX_CTYPE_ACCESS_PRIVATE || f->access == XX_CTYPE_ACCESS_PROTECTED) return false;
        m = xx_ctype_get(gen->db, f->type);
        if (m.kind == XX_CTYPE_LVALUE_REFERENCE || m.kind == XX_CTYPE_RVALUE_REFERENCE) return false;
        u = value_udt(gen, f->type);
        if (u && u->itanium && !u->itanium->pod) return false;
    }
    xx_buf_init(&name); short_class_name(cls->input_name, &name);
    for (i = 0; i < cls->fn_count; ++i) {
        const cc_fn *fn = &cls->fns[i];
        cc_fn_kind kind = fn_kind(xx_buf_cstr(&name), fn->name);
        xx_ctype_type method = xx_ctype_get(gen->db, fn->type_index);
        if (fn_skipped(fn)) continue;
        bool special = kind == CC_FN_CTOR || kind == CC_FN_DTOR || !strcmp(fn->name, "operator=");
        if (fn_is_virtual(fn->property) || (special && !it_defaultable_signature(gen, udt, fn, kind))) {
            candidate = false; break;
        }
        if (special && !method.defaulted && !it_method_defaulted(gen, udt, fn, kind)) candidate = true;
    }
    gen_buf_free(gen, &name);
    return candidate;
}

static bool it_nonpod(cc_gen *gen, cc_udt *udt, const cc_class *cls, const xx_ctype_type *t, bool *synthetic)
{
    xx_buf_t short_name;
    bool nonpod = cls->base_count != 0, emitted_nonpod = nonpod, access = false, implicit_ctor = false;
    bool defaulted_pod = t->pod_rule != 3 && !it_target_has(gen, "apple");
    size_t i;
    xx_buf_init(&short_name);
    short_class_name(cls->input_name, &short_name);
    for (i = 0; i < cls->fn_count; ++i) {
        const cc_fn *fn = &cls->fns[i];
        cc_fn_kind kind = fn_kind(xx_buf_cstr(&short_name), fn->name);
        bool special = kind == CC_FN_CTOR || kind == CC_FN_DTOR || !strcmp(fn->name, "operator=");
        if (fn->is_compiler_generated && kind == CC_FN_CTOR &&
            !it_method_defaulted(gen, udt, fn, kind)) implicit_ctor = true;
        if (fn_skipped(fn)) continue;
        if (fn_is_virtual(fn->property) || (special &&
            !(defaulted_pod && it_method_defaulted(gen, udt, fn, kind)))) emitted_nonpod = nonpod = true;
    }
    for (i = 0; i < t->fields.count; ++i) {
        const xx_ctype_field *f = &t->fields.items[i];
        xx_ctype_type m;
        cc_udt *u;
        unsigned depth = 0;
        if (f->kind != XX_CTYPE_FIELD_MEMBER || it_padding_field(gen, f)) continue;
        if (f->access == XX_CTYPE_ACCESS_PRIVATE || f->access == XX_CTYPE_ACCESS_PROTECTED) access = true;
        m = xx_ctype_get(gen->db, f->type);
        while ((m.kind == XX_CTYPE_MODIFIER || m.kind == XX_CTYPE_ARRAY) && depth++ < CC_MAX_DEPTH)
            m = xx_ctype_get(gen->db, m.element);
        if (m.kind == XX_CTYPE_LVALUE_REFERENCE || m.kind == XX_CTYPE_RVALUE_REFERENCE) emitted_nonpod = nonpod = true;
        u = value_udt(gen, f->type);
        if (u && u->itanium && !u->itanium->pod) emitted_nonpod = nonpod = true;
    }
    /* Access macros erase C++03 non-POD evidence; omitted nontrivial implicit
     * constructors (e.g. NSDMIs) also need a declaration. Other causes survive. */
    *synthetic = !emitted_nonpod && !cls->own_vfptr && (access || implicit_ctor);
    gen_buf_free(gen, &short_name);
    return nonpod || access || implicit_ctor;
}

static void it_plan_free(it_plan *p)
{
    xx_mem_free(p->padding); xx_mem_free(p->member_align); xx_mem_free(p->addresses);
    xx_mem_free(p->virtuals); xx_mem_free(p->base_offsets);
    memset(p, 0, sizeof(*p));
}

static bool it_simulate(cc_gen *gen, cc_udt *udt, const cc_class *cls, it_plan *p, uint64_t pack, bool gaps)
{
    xx_ctype_type t = xx_ctype_get(gen->db, udt->index);
    it_layout *l = &p->layout;
    uint64_t cursor = 0, extent = 0, align = 1, bits, nv_extent;
    size_t i, primary = SIZE_MAX, budget = IT_MAX_SUBOBJECTS, members = 0;
    bool is_union = udt->kind == XX_CTYPE_UNION;
    p->pack = pack;
    p->reason = "offsets or size disagree with Itanium layout";
    if (t.alignment && (!it_power2(t.alignment) || t.alignment > 65536)) {
        p->reason = "unsupported explicit alignment"; return false;
    }
    p->declared_align = t.alignment;
    if (cls->blocked) { p->reason = "incomplete covariant return"; return false; }
    if (cls->base_count) {
        p->base_offsets = (uint64_t *)xx_mem_calloc(cls->base_count, sizeof(uint64_t));
        if (!p->base_offsets) { gen->failed = true; return false; }
    }
    if (t.fields.count) {
        p->padding = (uint64_t *)xx_mem_calloc(t.fields.count, sizeof(uint64_t));
        p->member_align = (uint64_t *)xx_mem_calloc(t.fields.count, sizeof(uint64_t));
        if (!p->padding || !p->member_align) { gen->failed = true; return false; }
    }
    l->pod = !it_nonpod(gen, udt, cls, &t, &p->synthetic_ctor);
    l->dynamic = cls->own_vfptr;
    for (i = 0; i < cls->fn_count; ++i)
        if (fn_is_virtual(cls->fns[i].property)) l->dynamic = true;
    for (i = 0; i < cls->base_count; ++i) {
        const cc_base *b = &cls->bases[i];
        if (!b->udt || !b->udt->native || !b->udt->itanium) {
            p->reason = "base has no verified native layout"; return false;
        }
        if (b->kind || b->udt->itanium->dynamic) l->dynamic = true;
        if (!b->kind && b->udt->itanium->dynamic && primary == SIZE_MAX) primary = i;
    }
    if (l->dynamic) l->pod = false;
    if (is_union && (l->dynamic || cls->base_count)) { p->reason = "union with inheritance or vptr"; return false; }
    if (cls->own_vfptr && cls->vfptr_offset != 0) { p->reason = "owned vptr is not at offset zero"; return false; }
    if (!it_collect_virtuals(gen, p, udt, 0, &budget)) return false;
    /* ABI 2.4 I.2: an indirect primary is not the first-choice primary. */
    for (i = 0; i < p->virtual_count; ++i) {
        size_t j;
        for (j = 0; j < cls->base_count; ++j) {
            const it_layout *b = cls->bases[j].udt->itanium;
            size_t k;
            if (b->primary_virtual && b->primary == p->virtuals[i].type) p->virtuals[i].indirect_primary = true;
            for (k = 0; k < b->virtual_count; ++k)
                if (b->virtuals[k].type == p->virtuals[i].type && b->virtuals[k].indirect_primary)
                    p->virtuals[i].indirect_primary = true;
        }
    }
    if (primary != SIZE_MAX) {
        l->primary = cls->bases[primary].udt;
        if (!it_place_base(gen, p, l->primary, &cursor, &extent, &align, &p->base_offsets[primary], true)) return false;
    } else if (l->dynamic) {
        size_t candidate = SIZE_MAX;
        for (i = 0; i < p->virtual_count; ++i) if (p->virtuals[i].type->itanium->nearly_empty) {
            if (candidate == SIZE_MAX) candidate = i;
            if (!p->virtuals[i].indirect_primary) { candidate = i; break; }
        }
        if (candidate != SIZE_MAX) {
            it_virtual *v = &p->virtuals[candidate];
            l->primary = v->type; l->primary_virtual = true;
            if (!it_place_base(gen, p, v->type, &cursor, &extent, &align, &v->offset, true)) return false;
            v->allocated = true; v->embedded = true;
        } else {
            cursor = extent = gen->pointer_size;
            align = pack ? min_u64(pack, gen->pointer_size) : gen->pointer_size;
        }
    }
    for (i = 0; i < cls->base_count; ++i) if (!cls->bases[i].kind) {
        if (i != primary && !it_place_base(gen, p, cls->bases[i].udt, &cursor, &extent, &align, &p->base_offsets[i], false)) return false;
        if (cls->bases[i].offset < 0 || p->base_offsets[i] != (uint64_t)cls->bases[i].offset) {
            p->reason = "nonvirtual base offset disagrees (no synthetic gap bases)"; return false;
        }
    }
    if (cursor > UINT64_MAX / 8) return false;
    bits = cursor * 8;
    for (i = 0; i < t.fields.count; ++i) {
        const xx_ctype_field *f = &t.fields.items[i];
        xx_ctype_type m;
        uint64_t a, expected, actual, size;
        cc_udt *held;
        if (f->kind != XX_CTYPE_FIELD_MEMBER || it_padding_field(gen, f)) continue;
        if (f->offset < 0 || (uint64_t)f->offset > UINT64_MAX / 8) {
            p->reason = "member location is dynamic or absent"; return false;
        }
        m = xx_ctype_get(gen->db, f->type);
        a = it_type_align(gen, f->type, 0);
        if (!it_power2(a)) return false;
        a = max_u64(a, f->alignment);
        if (pack) a = min_u64(a, pack);
        if (!it_power2(a) || a > 65536) return false;
        if (m.kind == XX_CTYPE_BITFIELD) {
            uint32_t declared = m.declared_type ? m.declared_type : m.element;
            uint64_t width = m.bit_size, unit = type_size(gen, declared, 0) * 8;
            if (it_target_has(gen, "mingw") || it_target_has(gen, "windows")) {
                p->reason = "target uses Microsoft bit-field allocation"; return false;
            }
            if (!unit) return false;
            if (width > unit) {
                /* Keep the original declared type and width in C++. The ABI
                 * allocates at the largest integral container not wider than
                 * the field; the extra bits remain padding, not value bits. */
                uint64_t container = 1, limit = gen->pointer_size == 8 ? 16 : 8;
                while (container < limit && container * 16 <= width) container *= 2;
                a = container;
                if (gen->pointer_size == 4 && (it_target_has(gen, "i386") || it_target_has(gen, "i486") ||
                    it_target_has(gen, "i586") || it_target_has(gen, "i686"))) a = min_u64(a, 4);
                a = max_u64(a, f->alignment);
                if (pack) a = min_u64(a, pack);
            }
            expected = (uint64_t)f->offset * 8 + m.bit_position + f->bit_offset;
            actual = is_union ? 0 : bits;
            if (!width || width > unit || f->alignment || (!pack && actual % (a * 8) + width > unit))
                actual = align_up_u64(actual, a * 8);
            if (actual != expected) {
                if (!gaps || is_union || expected < actual) return false;
                p->padding[i] = expected - bits;
                actual = expected;
                if (width <= unit && !pack && actual % (a * 8) + width > unit) return false;
            }
            if (width) {
                ++members; align = max_u64(align, a);
                if (!is_union) bits = add_u64_sat(actual, width);
                extent = max_u64(extent, (add_u64_sat(actual, width) + 7) / 8);
            } else if (!is_union) bits = actual;
        } else {
            held = value_udt(gen, f->type);
            if (held && (!held->native || !held->itanium || held->abstract)) {
                p->reason = "member type has no usable native layout"; return false;
            }
            size = type_size(gen, f->type, 0);
            if (!size) { p->reason = "zero-size or incomplete member"; return false; }
            expected = (uint64_t)f->offset;
            actual = is_union ? 0 : align_up_u64((bits + 7) / 8, a);
            if (!is_union) {
                size_t attempts = 0;
                while (!it_value_addresses(gen, p, f->type, actual, false, 0)) {
                    if (++attempts > IT_MAX_SUBOBJECTS || actual > UINT64_MAX - a) return false;
                    actual += a;
                }
            }
            if (actual != expected) {
                if (!gaps || is_union || expected < actual || expected % a) return false;
                /* Missing alignment (notably atomic records in DWARF 4) may
                 * explain a gap. Prefer the largest compatible power of two
                 * over silently adding bytes with a weaker alignment. */
                if (!pack && !f->alignment) {
                    uint64_t candidate;
                    for (candidate = a * 2; candidate <= 65536 && candidate <= udt->size; candidate *= 2)
                        if (align_up_u64((bits + 7) / 8, candidate) == expected && udt->size % candidate == 0 &&
                            (!t.alignment || candidate <= t.alignment) && (!udt->use_align || candidate <= udt->use_align))
                            p->member_align[i] = candidate;
                    if (p->member_align[i]) a = p->member_align[i];
                }
                if (!p->member_align[i]) p->padding[i] = (expected - (bits + 7) / 8) * 8;
                actual = expected;
            }
            if (!it_value_addresses(gen, p, f->type, actual, true, 0)) return false;
            ++members; align = max_u64(align, a);
            extent = max_u64(extent, add_u64_sat(actual, size));
            if (!is_union) bits = add_u64_sat(actual, size) * 8;
        }
        if (extent > udt->size || bits == UINT64_MAX) return false;
    }
    cursor = is_union ? extent : (bits + 7) / 8;
    l->empty = !l->dynamic && !members;
    for (i = 0; i < cls->base_count; ++i) if (!cls->bases[i].udt->itanium->empty) l->empty = false;
    if (l->empty) {
        if (!it_add_address(gen, p, udt, 0)) return false;
        extent = max_u64(extent, 1);
    }
    align = max_u64(align, p->declared_align);
    nv_extent = max_u64(extent, cursor);
    l->nvsize = nv_extent; l->nvalign = align; l->nv_address_count = p->address_count;
    l->nearly_empty = l->dynamic && !members && nv_extent == gen->pointer_size;
    p->virtual_phase = true;
    /* ABI phase III defers indirect primary virtuals to their owning base. */
    {
        unsigned phase;
        for (phase = 0; phase < 2; ++phase)
            for (i = 0; i < p->virtual_count; ++i)
                if (!p->virtuals[i].allocated && (phase || !p->virtuals[i].indirect_primary)) {
                    it_virtual *v = &p->virtuals[i];
                    if (!it_place_base(gen, p, v->type, &cursor, &extent, &align, &v->offset, false)) return false;
                    v->allocated = true;
                }
    }
    for (i = 0; i < t.fields.count; ++i) {
        const xx_ctype_field *f = &t.fields.items[i];
        if (f->kind == XX_CTYPE_FIELD_VBASE && !f->location_is_dynamic && f->offset >= 0) {
            size_t v = it_virtual_index(p, udt_of(gen, f->type));
            if (v == SIZE_MAX || p->virtuals[v].offset != (uint64_t)f->offset) {
                p->reason = "constant virtual-base location disagrees"; return false;
            }
        }
    }
    l->dsize = cursor;
    l->size = align_up_u64(max_u64(extent, 1), align);
    if (l->size < udt->size && !t.alignment) {
        uint64_t candidate;
        for (candidate = align * 2; candidate <= 65536; candidate *= 2) {
            if (align_up_u64(max_u64(extent, 1), candidate) == udt->size &&
                (!udt->use_align || candidate <= udt->use_align)) {
                p->declared_align = candidate;
                align = candidate; l->nvalign = candidate; l->size = udt->size;
            }
        }
    }
    if (l->size != udt->size) return false;
    if (nv_extent < l->size && it_unknown_defaulting(gen, udt, cls)) {
        p->reason = "special-member defaulting absent from DWARF; no tail-reuse evidence";
        return false;
    }
    l->align = align;
    if (l->pod) l->dsize = l->nvsize = l->size; /* ABI 2.2: no POD tail reuse */
    l->addresses = p->addresses; l->address_count = p->address_count;
    l->virtuals = p->virtuals; l->virtual_count = p->virtual_count;
    l->base_offsets = p->base_offsets;
    return true;
}

static void *it_arena_copy(cc_gen *gen, const void *source, size_t count, size_t size)
{
    void *copy;
    if (!count) return NULL;
    copy = xx_arena_alloc_array(&gen->arena, count, size);
    if (!copy) { gen->failed = true; return NULL; }
    memcpy(copy, source, count * size);
    return copy;
}

static void it_save_methods(cc_body *body, cc_udt *udt, const cc_class *cls)
{
    cc_gen *gen = body->gen;
    size_t i, j, total = body->vfn_count, count = 0;
    udt->vfns = (cc_vfn *)it_arena_copy(gen, body->vfns, body->vfn_count, sizeof(cc_vfn));
    udt->vfn_count = (uint32_t)body->vfn_count;
    udt->bases = (cc_udt **)xx_arena_alloc_array(&gen->arena, cls->base_count, sizeof(cc_udt *));
    for (i = 0; udt->bases && i < cls->base_count; ++i) if (cls->bases[i].kind != 2) {
        udt->bases[count++] = cls->bases[i].udt;
        total += cls->bases[i].udt->pure_count;
    }
    udt->base_count = (uint32_t)count;
    udt->pure_keys = total ? (const char **)xx_arena_alloc_array(&gen->arena, total, sizeof(char *)) : NULL;
    count = 0;
    for (i = 0; udt->pure_keys && i < udt->base_count; ++i) {
        for (j = 0; j < udt->bases[i]->pure_count; ++j) {
            const char *key = udt->bases[i]->pure_keys[j];
            size_t k;
            bool implemented = false;
            for (k = 0; k < body->vfn_count; ++k)
                if (!body->vfns[k].pure && !strcmp(body->vfns[k].key, key)) implemented = true;
            if (!implemented) udt->pure_keys[count++] = key;
        }
    }
    for (i = 0; udt->pure_keys && i < body->vfn_count; ++i)
        if (body->vfns[i].pure) udt->pure_keys[count++] = body->vfns[i].key;
    udt->pure_count = (uint32_t)count;
    udt->abstract = count != 0;
    for (i = 0; i < cls->fn_count; ++i)
        if (fn_is_pure(cls->fns[i].property) && cls->fns[i].name[0] == '~') udt->abstract = true;
}

static void it_marker(xx_buf_t *text, const char *kind, const char *owner, const char *member,
                      uint64_t offset, uint64_t width)
{
    xx_buf_append_str(text, "// XXIT_"); xx_buf_append_str(text, kind);
    xx_buf_append_char(text, ' '); xx_buf_append_str(text, owner);
    if (member) { xx_buf_append_char(text, ' '); xx_buf_append_str(text, member); }
    xx_buf_append_char(text, ' '); xx_buf_append_u64(text, offset);
    xx_buf_append_char(text, ' '); xx_buf_append_u64(text, width);
    xx_buf_append_char(text, '\n');
}

static void it_write_padding(cc_body *body, uint64_t start, uint64_t bits)
{
    if (start % 8 && bits) {
        uint64_t n = min_u64(bits, 8 - start % 8);
        xx_buf_append_str(body->text, "    unsigned char : ");
        xx_buf_append_u64(body->text, n); xx_buf_append_str(body->text, ";\n");
        bits -= n;
    }
    body_pad(body, bits / 8, 1);
    if (bits % 8) {
        xx_buf_append_str(body->text, "    unsigned char : ");
        xx_buf_append_u64(body->text, bits % 8); xx_buf_append_str(body->text, ";\n");
    }
}

static void it_base_expression(xx_buf_t *text, const char *base, uint64_t offset)
{
    xx_buf_append_str(text, "(reinterpret_cast<char *>(static_cast<");
    xx_buf_append_str(text, base);
    xx_buf_append_str(text, " *>(p)) - reinterpret_cast<char *>(p)) == ");
    xx_buf_append_u64(text, offset);
}

static bool it_unambiguous_base(cc_gen *gen, const cc_class *cls, size_t index)
{
    size_t j;
    const cc_udt *base = cls->bases[index].udt;
    for (j = 0; j < cls->base_count; ++j) if (j != index && cls->bases[j].kind != 2)
        if (derives_from(gen, cls->bases[j].udt, base)) return false;
    return true;
}

static void it_write_base_checks(cc_gen *gen, xx_buf_t *text, const cc_udt *udt, const cc_class *cls, const it_plan *p)
{
    size_t i;
    char suffix[32];
    bool any = false;
    if (!gen->checks || !cls->base_count) return;
    snprintf(suffix, sizeof(suffix), "%u", udt->index);
    xx_buf_append_str(text, "#ifdef "); xx_buf_append_str(text, gen->macro_layout_checks);
    xx_buf_append_str(text, "\n// Pass a live most-derived object; virtual offsets require its vtable.\ninline bool ");
    xx_buf_append_str(text, gen->ident_prefix_us); xx_buf_append_str(text, "bases_"); xx_buf_append_str(text, suffix);
    xx_buf_append_char(text, '('); xx_buf_append_str(text, udt->ident); xx_buf_append_str(text, " *p)\n{\n    return p");
    for (i = 0; i < cls->base_count; ++i) if (cls->bases[i].kind != 2 && it_unambiguous_base(gen, cls, i)) {
        uint64_t offset = p->base_offsets[i];
        if (cls->bases[i].kind) {
            size_t v = it_virtual_index(p, cls->bases[i].udt);
            if (v == SIZE_MAX) continue;
            offset = p->virtuals[v].offset;
        }
        xx_buf_append_str(text, "\n        && ");
        it_base_expression(text, cls->bases[i].udt->ident, offset);
    }
    xx_buf_append_str(text, ";\n}\n");
    for (i = 0; i < cls->base_count; ++i) if (!cls->bases[i].kind && it_unambiguous_base(gen, cls, i)) any = true;
    if (any) {
        /* Pointer adjustment is not an integral constant expression in C++17.
         * Optimized code generation folds nonvirtual casts; an error-attributed
         * call makes an incorrect adjustment fail compilation, without running
         * target code. The gate ALSO checks clang's record layout at syntax time. */
        xx_buf_append_str(text, "#if defined(__clang__) || defined(__GNUC__)\nextern void ");
        xx_buf_append_str(text, gen->ident_prefix_us); xx_buf_append_str(text, "bad_base_"); xx_buf_append_str(text, suffix);
        xx_buf_append_str(text, "() __attribute__((error(\"Itanium base offset mismatch\")));\n");
        xx_buf_append_str(text, "#if defined(__OPTIMIZE__)\n__attribute__((used)) static void ");
        xx_buf_append_str(text, gen->ident_prefix_us); xx_buf_append_str(text, "static_bases_"); xx_buf_append_str(text, suffix);
        xx_buf_append_str(text, "()\n{\n    "); xx_buf_append_str(text, udt->ident);
        xx_buf_append_str(text, " *p = reinterpret_cast<"); xx_buf_append_str(text, udt->ident);
        xx_buf_append_str(text, " *>(4096);\n");
        for (i = 0; i < cls->base_count; ++i) if (!cls->bases[i].kind && it_unambiguous_base(gen, cls, i)) {
            xx_buf_append_str(text, "    if (!("); it_base_expression(text, cls->bases[i].udt->ident, p->base_offsets[i]);
            xx_buf_append_str(text, ")) "); xx_buf_append_str(text, gen->ident_prefix_us);
            xx_buf_append_str(text, "bad_base_"); xx_buf_append_str(text, suffix); xx_buf_append_str(text, "();\n");
        }
        xx_buf_append_str(text, "}\n#endif\n#endif\n");
    }
    xx_buf_append_str(text, "#endif\n");
}

static void it_fallback(cc_gen *gen, cc_udt *udt, cc_items *list, const cc_class *cls, const char *reason)
{
    cc_class explicit_class = *cls;
    xx_ctype_type t = xx_ctype_get(gen->db, udt->index);
    size_t i, kept = 0;
    /* A native input keeps allocation-order bit positions rather than explicit
     * storage containers. Use byte spans in fallback; do not pretend its bit
     * fields still have the semantics of the original declared type. */
    for (i = 0; i < list->count; ++i) {
        if (list->items[i].kind == CC_ITEM_BITS) xx_mem_free(list->items[i].bits);
        else list->items[kept++] = list->items[i];
    }
    list->count = kept;
    for (i = 0; i < t.fields.count; ++i) {
        const xx_ctype_field *f = &t.fields.items[i];
        xx_ctype_type b = xx_ctype_get(gen->db, f->type);
        uint64_t start, end;
        cc_item *item;
        if (f->kind != XX_CTYPE_FIELD_MEMBER || b.kind != XX_CTYPE_BITFIELD || !b.bit_size || f->offset < 0 || it_padding_field(gen, f)) continue;
        start = (uint64_t)f->offset + ((uint64_t)b.bit_position + f->bit_offset) / 8;
        end = (uint64_t)f->offset + ((uint64_t)b.bit_position + f->bit_offset + b.bit_size + 7) / 8;
        if (end > udt->size || end <= start) continue;
        item = items_add(gen, list);
        if (!item) return;
        item->kind = CC_ITEM_RAW; item->offset = start; item->size = end - start;
        item->name = f->name; item->access = f->access;
    }
    gen_write(gen, "// Itanium explicit fallback: "); gen_write(gen, reason);
    gen_write(gen, ". Bit fields, if present, are raw byte spans.\n");
    /* Reuse the established explicit renderer, forcing its non-native branch. */
    explicit_class.blocked = true;
    if (list->count) {
        uint64_t end = 0;
        qsort(list->items, list->count, sizeof(cc_item), compare_items);
        for (i = 0; i < list->count; ++i) {
            const cc_item *item = &list->items[i];
            cc_udt *held = value_udt(gen, item->type_index);
            bool overlap = item->offset < end || (i + 1 < list->count && list->items[i + 1].offset < item_end(item));
            if (overlap && !item->opaque && held && held->itanium && !held->itanium->pod)
                explicit_class.storage_destructor = true;
            end = max_u64(end, item_end(item));
        }
    }
    write_class(gen, udt, list, &explicit_class);
    if (gen->checks) {
        xx_buf_t check;
        xx_buf_init(&check);
        xx_buf_append_str(&check, gen->macro_check); xx_buf_append_str(&check, "(alignof(");
        xx_buf_append_str(&check, udt->ident); xx_buf_append_str(&check, ") == 1, \"");
        xx_buf_append_str(&check, udt->ident); xx_buf_append_str(&check, " explicit storage alignment\")\n\n");
        gen_write(gen, xx_buf_cstr(&check)); gen_buf_free(gen, &check);
    }
    /* The shared explicit branch reports its forced 'blocked return'. */
    if (gen->by_hand[1]) --gen->by_hand[1];
    if (strstr(reason, "base has")) ++gen->by_hand[2];
    else if (strstr(reason, "vptr")) ++gen->by_hand[3];
    else ++gen->by_hand[4];
}

static void it_write_class(cc_gen *gen, cc_udt *udt, cc_items *list, const cc_class *cls)
{
    static const uint64_t packs[] = {0, 16, 8, 4, 2, 1};
    it_plan p = {0};
    xx_ctype_type t = xx_ctype_get(gen->db, udt->index);
    cc_body body = {0};
    xx_buf_t text;
    const char *reason = "insufficient layout evidence";
    size_t i, attempt;
    unsigned pass;
    bool found = false, virtual_method = false, inherited_dynamic = false;
    for (pass = 0; pass < 2 && !found && !gen->failed; ++pass) {
        for (attempt = 0; attempt < sizeof(packs) / sizeof(packs[0]) && !gen->failed; ++attempt) {
            if (it_simulate(gen, udt, cls, &p, packs[attempt], pass != 0)) { found = true; break; }
            reason = p.reason; it_plan_free(&p);
        }
    }
    if (!found) { if (!gen->failed) it_fallback(gen, udt, list, cls, reason); return; }
    udt->itanium = (it_layout *)it_arena_copy(gen, &p.layout, 1, sizeof(it_layout));
    if (!udt->itanium) { it_plan_free(&p); return; }
    udt->itanium->addresses = (it_address *)it_arena_copy(gen, p.addresses, p.address_count, sizeof(it_address));
    udt->itanium->virtuals = (it_virtual *)it_arena_copy(gen, p.virtuals, p.virtual_count, sizeof(it_virtual));
    udt->itanium->base_offsets = (uint64_t *)it_arena_copy(gen, p.base_offsets, cls->base_count, sizeof(uint64_t));
    udt->native = true; udt->polymorphic = p.layout.dynamic;
    udt->nvsize = p.layout.nvsize;
    udt->align = (uint8_t)min_u64(p.layout.align, 128);
    udt->declared = (uint8_t)min_u64(p.declared_align, 128);
    udt->pack = (uint8_t)p.pack;
    gen->native_classes++;
    xx_buf_init(&text); xx_buf_init(&body.checks);
    body.gen = gen; body.text = &text; body.members.arena = &gen->arena;
    body.class_ident = body.type_spelling = udt->ident;
    it_marker(&text, "LAYOUT", udt->ident, NULL, p.layout.size, p.layout.align);
    xx_buf_append_str(&text, "// XXIT_EXTENT "); xx_buf_append_str(&text, udt->ident);
    xx_buf_append_char(&text, ' '); xx_buf_append_u64(&text, p.layout.dsize);
    xx_buf_append_char(&text, ' '); xx_buf_append_u64(&text, p.layout.nvsize);
    xx_buf_append_char(&text, ' '); xx_buf_append_u64(&text, p.layout.nvalign);
    xx_buf_append_char(&text, '\n');
    xx_buf_append_str(&text, "// Itanium: dsize="); xx_buf_append_u64(&text, p.layout.dsize);
    xx_buf_append_str(&text, " nvsize="); xx_buf_append_u64(&text, p.layout.nvsize);
    xx_buf_append_str(&text, " nvalign="); xx_buf_append_u64(&text, p.layout.nvalign);
    xx_buf_append_str(&text, p.layout.pod ? " POD-for-layout\n" : " non-POD-for-layout\n");
    xx_buf_append_str(&text, t.pod_rule == 2 ? "// POD rule: GCC C++03 with defaulted-member refinements\n" :
        t.pod_rule == 3 || it_target_has(gen, "apple") ? "// POD rule: C++03 (including Apple ABI compatibility)\n" :
        "// POD rule: clang C++11 trivial/standard-layout with ABI C++03 caveats\n");
    if (p.pack) {
        xx_buf_append_str(&text, "#pragma pack(push, "); xx_buf_append_u64(&text, p.pack); xx_buf_append_str(&text, ")\n");
    }
    xx_buf_append_str(&text, udt_keyword(gen, udt)); xx_buf_append_char(&text, ' ');
    if (p.declared_align) {
        xx_buf_append_str(&text, "alignas("); xx_buf_append_u64(&text, p.declared_align); xx_buf_append_str(&text, ") ");
    }
    xx_buf_append_str(&text, udt->ident);
    {
        bool first = true;
        for (i = 0; i < cls->base_count; ++i) if (cls->bases[i].kind != 2) {
            xx_buf_append_str(&text, first ? " : " : ", "); first = false;
            xx_buf_append_str(&text, access_keyword(cls->bases[i].access));
            xx_buf_append_str(&text, cls->bases[i].kind ? " virtual " : " ");
            xx_buf_append_str(&text, cls->bases[i].udt->ident);
            if (cls->bases[i].udt->itanium->dynamic) inherited_dynamic = true;
        }
    }
    xx_buf_append_str(&text, "\n{\n");
    for (i = 0; i < cls->fn_count; ++i)
        if (!fn_skipped(&cls->fns[i]) && fn_is_virtual(cls->fns[i].property)) virtual_method = true;
    write_class_members(&body, udt, cls, true,
                        p.layout.dynamic && !virtual_method && !inherited_dynamic && !p.virtual_count, false);
    if (p.synthetic_ctor) {
        body_access(&body, XX_CTYPE_ACCESS_PUBLIC, 1);
        xx_buf_append_str(&text, "    "); xx_buf_append_str(&text, udt->ident);
        xx_buf_append_str(&text, "(); // preserves non-POD-for-layout status\n");
    }
    it_save_methods(&body, udt, cls);
    for (i = 0; i < t.fields.count; ++i) {
        const xx_ctype_field *f = &t.fields.items[i];
        xx_ctype_type m;
        cc_decl decl;
        const char *name;
        uint64_t position;
        if (f->kind != XX_CTYPE_FIELD_MEMBER || it_padding_field(gen, f)) continue;
        m = xx_ctype_get(gen->db, f->type);
        position = (uint64_t)f->offset * 8;
        if (m.kind == XX_CTYPE_BITFIELD) position += m.bit_position + f->bit_offset;
        body_access(&body, f->access, 1);
        if (p.padding[i]) it_write_padding(&body, position - p.padding[i], p.padding[i]);
        name = (m.kind == XX_CTYPE_BITFIELD && (!m.bit_size || !f->name || !f->name[0])) ? "" : member_name(&body, f->name);
        decl_init(&decl); gen->refs = true;
        render_type(gen, m.kind == XX_CTYPE_BITFIELD ? (m.declared_type ? m.declared_type : m.element) : f->type, &decl, 0);
        gen->refs = false;
        xx_buf_append_str(&text, "    ");
        {
            /* GNU aligned can express bit fields and packed fields whose
             * requested alignment is below the natural type alignment. Pack
             * caps it, including alignment inherited from a member UDT.
             * Byte-array spellings retain the original type's alignment. */
            uint64_t a = m.kind == XX_CTYPE_BITFIELD ? f->alignment :
                max_u64(max_u64(f->alignment, p.member_align[i]), it_type_align(gen, f->type, 0));
            if (a > 1) {
                xx_buf_append_str(&text, "__attribute__((aligned("); xx_buf_append_u64(&text, a);
                xx_buf_append_str(&text, "))) ");
            }
        }
        append_declarator(&text, &decl, name);
        if (m.kind == XX_CTYPE_BITFIELD) {
            xx_buf_append_str(&text, " : "); xx_buf_append_u64(&text, m.bit_size);
        }
        xx_buf_append_str(&text, ";\n");
        if (m.kind == XX_CTYPE_BITFIELD) {
            if (name[0]) it_marker(&text, "BIT", udt->ident, name, position, m.bit_size);
        } else body_check_offset(&body, name, (uint64_t)f->offset);
        decl_free(gen, &decl);
    }
    xx_buf_append_str(&text, "};\n");
    if (p.pack) xx_buf_append_str(&text, "#pragma pack(pop)\n");
    for (i = 0; i < cls->base_count; ++i) if (!cls->bases[i].kind)
        it_marker(&text, "BASE", udt->ident, cls->bases[i].udt->ident, p.base_offsets[i], 0);
    for (i = 0; i < p.virtual_count; ++i)
        it_marker(&text, "BASE", udt->ident, p.virtuals[i].type->ident, p.virtuals[i].offset, 1);
    if (gen->checks) {
        xx_buf_append_str(&text, gen->macro_check); xx_buf_append_str(&text, "(sizeof(");
        xx_buf_append_str(&text, udt->ident); xx_buf_append_str(&text, ") == "); xx_buf_append_u64(&text, udt->size);
        xx_buf_append_str(&text, ", \""); xx_buf_append_str(&text, udt->ident); xx_buf_append_str(&text, "\")\n");
        xx_buf_append_str(&text, gen->macro_check); xx_buf_append_str(&text, "(alignof(");
        xx_buf_append_str(&text, udt->ident); xx_buf_append_str(&text, ") == "); xx_buf_append_u64(&text, p.layout.align);
        xx_buf_append_str(&text, ", \""); xx_buf_append_str(&text, udt->ident); xx_buf_append_str(&text, " alignment\")\n");
        xx_buf_append_str(&text, xx_buf_cstr(&body.checks));
        it_write_base_checks(gen, &text, udt, cls, &p);
    }
    xx_buf_append_char(&text, '\n'); gen_write(gen, xx_buf_cstr(&text)); ++gen->emitted;
    if (gen->out.size >= CC_FLUSH_SIZE) gen_flush(gen);
    xx_mem_free(body.vfns); gen_names_free(gen, &body.members);
    gen_buf_free(gen, &body.checks); gen_buf_free(gen, &text); it_plan_free(&p);
}

