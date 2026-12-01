/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Private MSVC layout implementation included by xx_ctype_header.c.
 * A second ABI can provide write_class with the same model/cc_class input;
 * XX_CTYPE_ABI_ITANIUM is rejected at the public entry point for now.
 */

/* ---- layout: how the compiler places the class ----------------------------------------------- */

/* An overlap group the way body_union writes it, laid out by the compiler
 * under pack p: its extent and alignment; false when an item would not land
 * on its offset */
static bool sim_union(cc_gen *gen, cc_item **items, size_t count, uint64_t group_offset, uint64_t union_size, uint64_t p, uint64_t *extent, uint64_t *align_out,
                      uint64_t *declared_out)
{
    uint64_t union_declared = 0;
    uint64_t *branch_ends = NULL;
    size_t *branch_of = NULL;
    size_t branch_count = 0;
    uint64_t union_align = 1;
    uint64_t largest = 0;
    bool result = true;
    size_t i;
    size_t b;

    branch_ends = (uint64_t *)xx_mem_calloc(count ? count : 1, sizeof(uint64_t));
    branch_of = (size_t *)xx_mem_calloc(count ? count : 1, sizeof(size_t));

    if ((!branch_ends) || (!branch_of)) {
        gen->failed = true;
        result = false;
        goto done;
    }

    /* first fit, as body_union */
    for (i = 0; i < count; i++) {
        for (b = 0; b < branch_count; b++) {
            if (branch_ends[b] <= items[i]->offset) {
                break;
            }
        }

        if (b == branch_count) {
            branch_count++;
        }

        branch_of[i] = b;
        branch_ends[b] = item_end(items[i]);
    }

    for (b = 0; (b < branch_count) && result; b++) {
        size_t first = count;
        size_t members = 0;
        uint64_t cursor = group_offset;
        uint64_t branch_align = 1;
        uint64_t branch_declared = 0;
        uint64_t size;

        for (i = 0; i < count; i++) {
            if (branch_of[i] == b) {
                if (first == count) {
                    first = i;
                }

                members++;
            }
        }

        if ((members == 1) && (items[first]->offset == group_offset) && (items[first]->kind != CC_ITEM_BITS)) {
            branch_align = item_align(gen, items[first]);
            branch_declared = item_declared(gen, items[first]);
            size = items[first]->size;
        } else {
            for (i = first; i < count; i++) {
                uint64_t align;

                if (branch_of[i] != b) {
                    continue;
                }

                align = item_align(gen, items[i]);

                if ((items[i]->offset < cursor) || ((items[i]->offset % item_effective(gen, items[i], p)) != 0)) {
                    result = false;
                    break;
                }

                cursor = item_end(items[i]);
                branch_align = max_u64(branch_align, align);
                branch_declared = max_u64(branch_declared, item_declared(gen, items[i]));
            }

            size = align_up_u64(cursor - group_offset, effective_align(p, branch_align, branch_declared));
        }

        union_align = max_u64(union_align, branch_align);
        union_declared = max_u64(union_declared, branch_declared);
        largest = max_u64(largest, size);
    }

    if (result) {
        uint64_t effective = effective_align(p, union_align, union_declared);

        if (union_size > largest) {
            largest = union_size;
        }

        if ((group_offset % effective) != 0) {
            result = false;
        }

        *extent = align_up_u64(largest, effective);
        *align_out = union_align;
        *declared_out = union_declared;
    }

done:
    xx_mem_free(branch_ends);
    xx_mem_free(branch_of);

    return result;
}

/* The data of a class laid out by the compiler under pack p from `start`:
 * true when every item lands on its offset and the size can be reached
 * (check_size). *max_align is the largest alignment of the data. */
static bool sim_class(cc_gen *gen, const cc_udt *udt, cc_item **sorted, size_t count, uint64_t start, uint64_t head_align, uint64_t head_declared, uint64_t p,
                      bool check_size, uint64_t *max_align, uint64_t *end)
{
    uint64_t cursor = start;
    uint64_t largest = head_align;
    uint64_t declared = head_declared;
    size_t group_start = 0;

    if (udt->kind == XX_CTYPE_UNION) {
        uint64_t extent = udt->size;
        uint64_t align = 1;
        uint64_t union_declared = 0;

        if (count && (!sim_union(gen, sorted, count, 0, udt->size, p, &extent, &align, &union_declared))) {
            return false;
        }

        *max_align = align;
        *end = extent;

        return align_up_u64(extent, effective_align(p, align, union_declared)) == udt->size;
    }

    while (group_start < count) {
        uint64_t group_offset = sorted[group_start]->offset;
        uint64_t group_end = item_end(sorted[group_start]);
        size_t group_next = group_start + 1;

        while ((group_next < count) && (sorted[group_next]->offset < group_end)) {
            group_end = max_u64(group_end, item_end(sorted[group_next]));
            group_next++;
        }

        if (group_offset < cursor) {
            return false;
        }

        if (group_next - group_start == 1) {
            uint64_t align = item_align(gen, sorted[group_start]);

            if ((group_offset % item_effective(gen, sorted[group_start], p)) != 0) {
                return false;
            }

            cursor = group_end;
            largest = max_u64(largest, align);
            declared = max_u64(declared, item_declared(gen, sorted[group_start]));
        } else {
            uint64_t extent = 0;
            uint64_t align = 1;
            uint64_t union_declared = 0;

            if (!sim_union(gen, sorted + group_start, group_next - group_start, group_offset, 0, p, &extent, &align, &union_declared)) {
                return false;
            }

            cursor = add_u64_sat(group_offset, extent);
            largest = max_u64(largest, align);
            declared = max_u64(declared, union_declared);
        }

        group_start = group_next;
    }

    *max_align = largest;
    *end = cursor;

    if (check_size) {
        uint64_t class_align = effective_align(p, largest, declared);

        if ((udt->size < cursor) || ((udt->size % class_align) != 0)) {
            return false;
        }
    }

    return true;
}

/* The bases, the vfptr and the vbptr placed the way MSVC places them under
 * pack p: the vfptr first, then a polymorphic base when the class has no vfptr
 * of its own, then the other bases in their order, then the vbptr. An empty
 * base takes one byte when the next base is empty too, else none; a base with
 * virtual bases takes its size without them. A vfptr or vbptr of the class
 * of itself takes the class's alignment (class_align), not only its own size.
 * True when each lands on its offset. *start is where the class's own data
 * begins. */
static bool sim_heads(cc_gen *gen, const cc_class *cls, uint64_t p, uint64_t class_align, uint64_t *start, uint64_t *gaps)
{
    uint64_t cursor = cls->own_vfptr ? align_up_u64(gen->pointer_size, class_align) : 0;
    size_t *order = NULL;
    size_t count = 0;
    size_t i;
    bool placed = false;
    bool result = true;

    if (cls->base_count) {
        order = (size_t *)xx_mem_alloc_array(cls->base_count, sizeof(size_t));

        if (!order) {
            gen->failed = true;
            return false;
        }
    }

    /* without a vfptr of its own, MSVC puts every polymorphic base first */
    for (i = 0; i < cls->base_count; i++) {
        if ((cls->bases[i].kind == 0) && cls->bases[i].udt->polymorphic && (!cls->own_vfptr)) {
            order[count++] = i;
        }
    }

    for (i = 0; i < cls->base_count; i++) {
        if ((cls->bases[i].kind == 0) && ((!cls->bases[i].udt->polymorphic) || cls->own_vfptr)) {
            order[count++] = i;
        }
    }

    for (i = 0; i < cls->base_count; i++) {
        gaps[i] = 0;
    }

    for (i = 0; (i < count) && result; i++) {
        const cc_base *base = &cls->bases[order[i]];
        uint64_t at;

        if (udt_is_empty(gen, base->udt, 0)) {
            at = cursor;

            if (((uint64_t)base->offset > cursor) && ((uint64_t)base->offset < cursor + 8)) {
                /* MSVC moves an empty base on when an empty subobject of the
                 * base before it is where it would go; the classes keep that
                 * structure, so the compiler moves it the same way */
                at = (uint64_t)base->offset;
                cursor = at + 1;
            } else if ((i + 1 < count) && udt_is_empty(gen, cls->bases[order[i + 1]].udt, 0)) {
                cursor = at + 1;
            }
        } else {
            uint64_t align = effective_align(p, base->udt->align, base->udt->declared);

            at = align_up_u64(cursor, align);

            if (((uint64_t)base->offset > at) && (((uint64_t)base->offset % align) == 0) && (!base->udt->polymorphic)) {
                /* more room before the base than its alignment explains (its
                 * class was declared with a larger one): a base of bytes in
                 * front of it (<ident_prefix>_gap). Not for a polymorphic base,
                 * which MSVC would move in front of the gap. */
                gaps[order[i]] = (uint64_t)base->offset - cursor;
                at = (uint64_t)base->offset;
            }

            cursor = add_u64_sat(at, base->udt->nvsize ? base->udt->nvsize : base->udt->size);
        }

        if ((uint64_t)base->offset != at) {
            result = false;
        }

        placed = true;
    }

    (void)placed;

    if (result && cls->has_vbptr && ((uint64_t)cls->vbptr_offset >= cursor)) {
        uint64_t at = align_up_u64(cursor, min_u64(p, cls->vbptr_size));

        if ((uint64_t)cls->vbptr_offset != at) {
            result = false;
        }

        cursor = align_up_u64(add_u64_sat(at, cls->vbptr_size), class_align);
    }

    *start = cursor;
    xx_mem_free(order);

    return result;
}

/* The size MSVC gives a class with virtual bases: its own part (nvsize),
 * then every virtual base (direct and indirect, in the order of the input's
 * vbtable) with its own part, each aligned; with vtordisp a 4 byte slot in
 * front of each polymorphic virtual base. */
static uint64_t predict_vbase_size(const cc_class *cls, uint64_t nvsize, uint64_t p, uint64_t class_align, bool vtordisp)
{
    uint64_t cursor = nvsize;
    size_t i;

    for (i = 0; i < cls->base_count; i++) {
        const cc_base *base = &cls->bases[i];
        uint64_t align;

        if ((base->kind == 0) || (!base->udt)) {
            continue;
        }

        align = effective_align(p, base->udt->align, base->udt->declared);

        if (vtordisp && base->udt->polymorphic) {
            cursor += 4;
        }

        cursor = add_u64_sat(align_up_u64(cursor, align), base->udt->nvsize ? base->udt->nvsize : base->udt->size);
    }

    return align_up_u64(cursor, class_align);
}

/* ---- one class ------------------------------------------------------------------------------- */

static const char *access_keyword(uint8_t access)
{
    return (access == XX_CTYPE_ACCESS_PRIVATE) ? "private" : (access == XX_CTYPE_ACCESS_PROTECTED) ? "protected" : "public";
}

static void write_class(cc_gen *gen, cc_udt *udt, cc_items *list, const cc_class *cls)
{
    cc_body body;
    xx_buf_t text;
    xx_buf_t spelling;
    cc_item **sorted = NULL;
    cc_item **data = NULL;
    size_t data_count = 0;
    size_t i;
    bool native = true;
    bool placeholder = false;
    bool has_vbases = false;
    bool nonvirtual_poly = false;
    bool any_poly = false;
    bool any_abstract = false;
    bool intro = false;
    bool pure = false;
    bool pure_dtor = false;
    uint64_t start = 0;
    uint64_t head_align = 1;
    uint64_t max_align = 1;
    uint64_t pack = 1;
    uint64_t end = 0;
    uint64_t declared_align = 0; /* alignas(N) of the class, 0 = none */
    uint64_t held_declared = 0;  /* declared alignment of what it holds */
    int reason = -1;             /* why it is laid out by hand: index of gen->by_hand */
    uint64_t *gaps = NULL;       /* bytes in front of each base (<ident_prefix>_gap) */
    bool vtordisp = false;       /* #pragma vtordisp(2): the input has vtordisp slots */
    bool size_checked = true;    /* the sizeof check is written */

    memset(&body, 0, sizeof(body));
    xx_buf_init(&text);
    xx_buf_init(&spelling);
    xx_buf_init(&body.checks);
    body.gen = gen;
    body.text = &text;
    body.members.arena = &gen->arena;
    body.class_ident = udt->ident;
    body.access = XX_CTYPE_ACCESS_NONE;
    udt_spelling(gen, udt, &spelling);
    body.type_spelling = xx_buf_cstr(&spelling);

    if (list->count) {
        qsort(list->items, list->count, sizeof(cc_item), compare_items);
        sorted = (cc_item **)xx_mem_alloc_array(list->count, sizeof(cc_item *));
        data = (cc_item **)xx_mem_alloc_array(list->count, sizeof(cc_item *));

        if ((!sorted) || (!data)) {
            gen->failed = true;
            goto done;
        }

        for (i = 0; i < list->count; i++) {
            sorted[i] = &list->items[i];

            if (list->items[i].role == 0) {
                data[data_count++] = &list->items[i];
            }
        }
    }

    /* ---- can the compiler lay it out? */
    for (i = 0; i < cls->fn_count; i++) {
        if (!fn_skipped(&cls->fns[i])) {
            intro = intro || fn_is_intro(cls->fns[i].property);
            pure = pure || fn_is_pure(cls->fns[i].property);

            if (fn_is_pure(cls->fns[i].property) && (cls->fns[i].name[0] == '~')) {
                pure_dtor = true;
            }
        }
    }

    if ((udt->kind == XX_CTYPE_UNION) && (cls->base_count || cls->own_vfptr)) {
        native = false;
        reason = 0;
    } else if (cls->blocked) {
        native = false;
        reason = 1;
    } else if (cls->own_vfptr && cls->vfptr_offset != 0) {
        /* MSVC's owned vfptr is at zero; preserve another ABI's location
         * with the explicit layout instead of synthesising one at zero. */
        native = false;
        reason = 3;
    }

    if (cls->own_vfptr) {
        head_align = gen->pointer_size;
    }

    for (i = 0; i < cls->base_count; i++) {
        const cc_base *base = &cls->bases[i];

        if ((!base->udt) || base->udt->is_enum || (!base->udt->defined) || (base->udt->size == 0) || (base->udt->state != 2) || (!base->udt->native)) {
            if (native) {
                reason = 2;
            }

            native = false;
            break;
        }

        any_poly = any_poly || base->udt->polymorphic;
        any_abstract = any_abstract || base->udt->abstract;
        head_align = max_u64(head_align, base->udt->align);

        if (base->kind == 0) {
            nonvirtual_poly = nonvirtual_poly || base->udt->polymorphic;
        } else {
            has_vbases = true;
        }
    }

    if (cls->has_vbptr) {
        head_align = max_u64(head_align, cls->vbptr_size);
    }

    /* the compiler makes a vfptr of its own for a class that introduces
     * virtual methods and has no non-virtual base with one */
    if (native) {
        bool compiler_own = intro && (!nonvirtual_poly);

        if (cls->own_vfptr && (!compiler_own)) {
            if (nonvirtual_poly) {
                native = false;
                reason = 3;
            } else {
                placeholder = true;
            }
        } else if ((!cls->own_vfptr) && compiler_own) {
            native = false;
            reason = 3;
        }
    }

    if (native && cls->base_count) {
        gaps = (uint64_t *)xx_mem_calloc(cls->base_count, sizeof(uint64_t));

        if (!gaps) {
            gen->failed = true;
            goto done;
        }
    }

    if (native) {
        bool found = false;
        uint64_t p;

        max_align = head_align;

        for (i = 0; i < data_count; i++) {
            max_align = max_u64(max_align, item_align(gen, data[i]));
        }

        max_align = pow2_ceil(max_align);

        for (i = 0; i < data_count; i++) {
            held_declared = max_u64(held_declared, item_declared(gen, data[i]));
        }

        for (i = 0; i < cls->base_count; i++) {
            held_declared = max_u64(held_declared, cls->bases[i].udt->declared);
        }

        for (p = max_align; (p >= 1) && (!found); p /= 2) {
            uint64_t data_align = 1;
            uint64_t data_start = 0;
            uint64_t data_end = 0;

            if (sim_heads(gen, cls, p, effective_align(p, max_align, held_declared), &data_start, gaps) &&
                sim_class(gen, udt, data, data_count, data_start, head_align, held_declared, p, !has_vbases, &data_align, &data_end)) {
                found = true;
                pack = p;
                start = data_start;
                end = data_end;
            }

            if (p == 1) {
                break;
            }
        }

        native = found;

        if (!found) {
            reason = 4;
        }
    }

    if (gen->annotate && gen->has_symbols) {
        const xx_ctype_header_symbols *symbols = gen->options->symbols;
        const char *source = symbols->type_source ? symbols->type_source(symbols->user, udt->index) : NULL;

        if (source) {
            xx_buf_append_str(&text, "// ");
            xx_buf_append_str(&text, source);
            xx_buf_append_char(&text, '\n');
        }
    }

    if (native && (!has_vbases) && (udt->kind != XX_CTYPE_UNION)) {
        /* More room at the end than the alignment explains: the class was
         * declared with a larger alignment (alignas / __declspec(align)) */
        uint64_t natural = effective_align(pack, max_align, held_declared);
        uint64_t compiler_size = align_up_u64(end, natural);
        uint64_t candidate;

        if (compiler_size == 0) {
            compiler_size = 1;
        }

        /* Several alignments can explain the size (alignas(16) on 12 bytes
         * of data gives 16, as alignas(8) would): the largest one the places
         * the class is held at allow, else the smallest */
        for (candidate = natural * 2; (udt->size > compiler_size) && (candidate <= 64); candidate *= 2) {
            if (((udt->size % candidate) == 0) && (align_up_u64(end, candidate) == udt->size)) {
                if (udt->use_align && (candidate <= udt->use_align)) {
                    declared_align = candidate;
                } else if ((!udt->use_align) && (!declared_align)) {
                    declared_align = candidate;
                }
            }
        }

        if (declared_align && (cls->own_vfptr || cls->has_vbptr)) {
            /* the vfptr / vbptr take the class's alignment: with alignas the
             * data would start later than simulated; keep the padding then */
            uint64_t *check = cls->base_count ? (uint64_t *)xx_mem_calloc(cls->base_count, sizeof(uint64_t)) : NULL;
            uint64_t check_start = 0;

            if ((cls->base_count && (!check)) || (!sim_heads(gen, cls, pack, max_u64(declared_align, natural), &check_start, check)) || (check_start != start)) {
                declared_align = 0;
            }

            xx_mem_free(check);
        }
    }

    if (native && has_vbases) {
        /* the virtual bases go behind the class's own part */
        uint64_t class_align = effective_align(pack, max_align, held_declared);
        uint64_t nvsize = align_up_u64(end, class_align);

        if (predict_vbase_size(cls, nvsize, pack, class_align, false) == udt->size) {
            size_checked = true;
        } else if (predict_vbase_size(cls, nvsize, pack, class_align, true) == udt->size) {
            vtordisp = true;
        } else {
            size_checked = false;
        }
    }

    if (native) {
        udt->native = true;
        udt->declared = (uint8_t)max_u64(declared_align, held_declared);
        udt->align = (uint8_t)max_u64(declared_align, effective_align(pack, max_align, held_declared));
        udt->pack = (pack < max_align) ? (uint8_t)pack : 0;
        udt->polymorphic = cls->own_vfptr || any_poly || placeholder;
        udt->abstract = false; /* below, from the methods written */
        gen->native_classes++;
        body.natural = true;
        body.pack = pack;
        body.no_offset_checks = false;

        if (vtordisp) {
            xx_buf_append_str(&text, "#pragma vtordisp(push, 2)\n");
        }

        if (udt->pack) {
            char line[48];

            snprintf(line, sizeof(line), "#pragma pack(push, %u)\n", (unsigned)udt->pack);
            xx_buf_append_str(&text, line);
        }

        xx_buf_append_str(&text, udt_keyword(gen, udt));
        xx_buf_append_char(&text, ' ');

        if (declared_align) {
            char line[32];

            snprintf(line, sizeof(line), "alignas(%u) ", (unsigned)declared_align);
            xx_buf_append_str(&text, line);
        }

        xx_buf_append_str(&text, udt->ident);

        {
            bool first = true;

            for (i = 0; i < cls->base_count; i++) {
                const cc_base *base = &cls->bases[i];

                if (base->kind == 2) {
                    continue; /* indirect: a base of a base */
                }

                if (gaps && gaps[i]) {
                    xx_buf_append_str(&text, first ? " : private " : ", private ");
                    xx_buf_append_str(&text, gen->ident_gap);
                    xx_buf_append_char(&text, '<');
                    xx_buf_append_u64(&text, gaps[i]);
                    xx_buf_append_str(&text, ", ");
                    xx_buf_append_u64(&text, (unsigned)i);
                    xx_buf_append_char(&text, '>');
                    first = false;
                }

                xx_buf_append_str(&text, first ? " : " : ", ");
                xx_buf_append_str(&text, access_keyword(base->access));
                xx_buf_append_str(&text, (base->kind == 1) ? " virtual " : " ");
                xx_buf_append_str(&text, base->udt->ident);
                first = false;
            }
        }
    } else {
        udt->native = false;

        if (reason >= 0) {
            gen->by_hand[reason]++;
        }

        udt->align = 1;
        udt->pack = 1;
        udt->polymorphic = false;
        udt->abstract = false;
        gen->explicit_classes++;
        body.natural = false;
        body.pack = 1;
        xx_mem_free(data);
        data = sorted;
        data_count = list->count;

        for (i = 0; i < list->count; i++) {
            if (item_declared(gen, &list->items[i])) {
                /* #pragma pack(1) does not lower a declared alignment */
                list->items[i].opaque = true;
                gen->opaque_members++;
            }
        }
        start = 0;
        has_vbases = false;

        xx_buf_append_str(&text, "// laid out by hand (as ");
        xx_buf_append_str(&text, gen->options->explicit_layout_name ? gen->options->explicit_layout_name : "the compilable header");
        xx_buf_append_str(&text, "):");

        if (cls->base_count) {
            bool first = true;

            xx_buf_append_str(&text, " bases");

            for (i = 0; i < cls->base_count; i++) {
                if (cls->bases[i].kind == 2) {
                    continue;
                }

                xx_buf_append_str(&text, first ? " " : ", ");
                xx_buf_append_str(&text, access_keyword(cls->bases[i].access));
                xx_buf_append_str(&text, (cls->bases[i].kind == 1) ? " virtual " : " ");
                xx_buf_append_str(&text, cls->bases[i].udt ? cls->bases[i].udt->ident : "?");
                first = false;
            }

            xx_buf_append_str(&text, " as members;");
        }

        xx_buf_append_str(&text, " virtual methods as comments\n#pragma pack(push, 1)\n");
        xx_buf_append_str(&text, udt_keyword(gen, udt));
        xx_buf_append_char(&text, ' ');
        xx_buf_append_str(&text, udt->ident);
    }

    xx_buf_append_str(&text, "\n{\n");

    if (native) {
        /* the bases, for the return types of overrides in derived classes */
        size_t count = 0;
        bool overlap = false;

        udt->bases = cls->base_count ? (cc_udt **)xx_arena_alloc(&gen->arena, cls->base_count * sizeof(cc_udt *)) : NULL;

        for (i = 0; udt->bases && (i < cls->base_count); i++) {
            if (cls->bases[i].kind != 2) {
                udt->bases[count++] = cls->bases[i].udt;
            }
        }

        udt->base_count = (uint32_t)count;

        for (i = 1; i < data_count; i++) {
            if (data[i]->offset < item_end(data[i - 1])) {
                overlap = true;
            }
        }

        write_class_members(&body, udt, cls, true, placeholder, overlap && (udt->polymorphic));

        if (body.vfn_count) {
            udt->vfns = (cc_vfn *)xx_arena_alloc(&gen->arena, body.vfn_count * sizeof(cc_vfn));

            if (udt->vfns) {
                memcpy(udt->vfns, body.vfns, body.vfn_count * sizeof(cc_vfn));
                udt->vfn_count = (uint32_t)body.vfn_count;
            }
        }

        /* abstract: a pure virtual method of its own or of a base that no
         * method of this class implements (a pure destructor counts) */
        {
            size_t total = body.vfn_count;
            size_t pure_n = 0;
            size_t b;
            uint32_t k;

            for (b = 0; b < udt->base_count; b++) {
                total += udt->bases[b] ? udt->bases[b]->pure_count : 0;
            }

            udt->pure_keys = total ? (const char **)xx_arena_alloc(&gen->arena, total * sizeof(const char *)) : NULL;

            for (b = 0; udt->pure_keys && (b < udt->base_count); b++) {
                for (k = 0; udt->bases[b] && (k < udt->bases[b]->pure_count); k++) {
                    const char *key = udt->bases[b]->pure_keys[k];
                    bool implemented = false;
                    size_t v;

                    for (v = 0; v < body.vfn_count; v++) {
                        if ((!body.vfns[v].pure) && (strcmp(body.vfns[v].key, key) == 0)) {
                            implemented = true;
                            break;
                        }
                    }

                    if (!implemented) {
                        udt->pure_keys[pure_n++] = key;
                    }
                }
            }

            for (k = 0; udt->pure_keys && (k < body.vfn_count); k++) {
                if (body.vfns[k].pure) {
                    udt->pure_keys[pure_n++] = body.vfns[k].key;
                }
            }

            udt->pure_count = (uint32_t)pure_n;
            udt->abstract = (pure_n > 0) || pure_dtor || (total && (!udt->pure_keys));
        }
    } else {
        write_class_members(&body, udt, cls, false, false, false);
    }

    if (udt->kind == XX_CTYPE_UNION) {
        if (data_count) {
            body_union(&body, data, data_count, 0, udt->size, 1, true);
        } else {
            body_access(&body, XX_CTYPE_ACCESS_PUBLIC, 1);
            body_pad(&body, udt->size, 1);
        }
    } else {
        uint64_t cursor = start;
        size_t group_start = 0;

        while (group_start < data_count) {
            uint64_t group_offset = data[group_start]->offset;
            uint64_t group_end = item_end(data[group_start]);
            size_t group_next = group_start + 1;

            while ((group_next < data_count) && (data[group_next]->offset < group_end)) {
                group_end = max_u64(group_end, item_end(data[group_next]));
                group_next++;
            }

            if (group_next - group_start == 1) {
                uint64_t pad = body_gap(&body, cursor, data[group_start]);
                bool after_bits = (group_start > 0) && (data[group_start - 1]->kind == CC_ITEM_BITS) && (data[group_start]->kind == CC_ITEM_BITS) &&
                                  (group_offset == cursor) && (pad == 0);

                if (pad) {
                    body_access(&body, data[group_start]->access, 1);
                    body_pad(&body, pad, 1);
                }

                body_access(&body, data[group_start]->access, 1);
                body_item(&body, data[group_start], 1, after_bits);
                cursor = group_end;
            } else {
                uint64_t extent = group_end - group_offset;
                uint64_t align = 1;

                if (body.natural) {
                    uint64_t natural;
                    uint64_t union_declared = 0;

                    sim_union(gen, data + group_start, group_next - group_start, group_offset, 0, pack, &extent, &align, &union_declared);
                    natural = align_up_u64(cursor, effective_align(pack, align, union_declared));

                    if (natural != group_offset) {
                        body_access(&body, data[group_start]->access, 1);
                        body_pad(&body, group_offset - cursor, 1);
                    }
                } else if (group_offset > cursor) {
                    body_pad(&body, group_offset - cursor, 1);
                }

                body_union(&body, data + group_start, group_next - group_start, group_offset, 0, 1, false);
                cursor = body.natural ? (add_u64_sat(group_offset, extent)) : max_u64(cursor, group_end);
            }

            group_start = group_next;
        }

        if (has_vbases) {
            /* as a base it takes its own data, aligned; the virtual bases go
             * to the end of the class that derives from it */
            udt->nvsize = align_up_u64(cursor, effective_align(pack, max_align, held_declared));
        } else {
            uint64_t class_align = body.natural ? max_u64(declared_align, effective_align(pack, max_align, held_declared)) : 1;
            uint64_t compiler_size = align_up_u64(cursor, class_align);

            if (body.natural && (compiler_size == 0)) {
                compiler_size = 1; /* an empty class: no padding, it has to stay empty */
            }

            /* MSVC: a class declared with alignas takes only its data
             * (aligned the natural way) as a base, not the alignas padding */
            udt->nvsize = (body.natural && declared_align) ? align_up_u64(cursor, effective_align(pack, max_align, held_declared)) : udt->size;

            if ((udt->size > cursor) && (compiler_size != udt->size)) {
                body_pad(&body, udt->size - cursor, 1);
            } else if (udt->size < cursor) {
                xx_buf_append_str(&text, "    /* the members end behind the size of the type */\n");
            }
        }
    }

    xx_buf_append_str(&text, "};\n");

    if ((!native) || udt->pack) {
        xx_buf_append_str(&text, "#pragma pack(pop)\n");
    }

    if (vtordisp) {
        xx_buf_append_str(&text, "#pragma vtordisp(pop)\n");
    }

    if (gen->checks) {
        if (!size_checked) {
            /* virtual bases placed in a way not reproduced: only the offsets */
            gen->unchecked_classes++;
        } else {
            xx_buf_append_str(&text, gen->macro_check);
            xx_buf_append_str(&text, "(sizeof(");
            xx_buf_append_str(&text, body.type_spelling);
            xx_buf_append_str(&text, ") == ");
            xx_buf_append_u64(&text, udt->size);
            xx_buf_append_str(&text, ", \"");
            xx_buf_append_str(&text, udt->ident);
            xx_buf_append_str(&text, "\")\n");
        }

        {
            xx_buf_append_str(&text, xx_buf_cstr(&body.checks));
        }
    }

    xx_buf_append_char(&text, '\n');
    gen_write(gen, xx_buf_cstr(&text));
    gen->emitted++;

    if (gen->out.size >= CC_FLUSH_SIZE) {
        gen_flush(gen);
    }

done:
    if (text.failed || body.checks.failed || spelling.failed) {
        gen->failed = true;
    }

    if (data != sorted) {
        xx_mem_free(data);
    }

    xx_mem_free(gaps);
    xx_mem_free(sorted);
    xx_mem_free(body.vfns);
    gen_names_free(gen, &body.members);
    gen_buf_free(gen, &body.checks);
    gen_buf_free(gen, &spelling);
    gen_buf_free(gen, &text);
}

