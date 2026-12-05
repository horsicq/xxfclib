/* Transactional decoded-unit composition; included after the reader accessors. */
int xx_dwarf_import_unit(xx_dwarf *dst, const xx_dwarf *src, uint64_t unit_index,
                         uint64_t record_limit, uint64_t byte_limit)
{
    const xx_dwarf_unit *unit = xx_dwarf_get_unit(src, unit_index);
    xx_dwarf shadow;
    dwarf_import_storage *storage = NULL;
    uint64_t span, end, bytes, strings = 0, at;
    uint32_t first_attr, attrs, i, j;
    int result = 2;
    if (!dst || !src || !unit || !unit->die_count || dst->big_endian != src->big_endian) return 2;
    if ((unit->unit_type == DW_UT_TYPE || unit->unit_type == DW_UT_SPLIT_TYPE) &&
        !xx_dwarf_resolve_type_signature(src, unit->type_signature)) return 2;
    if (unit->type_signature && xx_dwarf_find_unit_by_signature(dst, unit->type_signature)) return 0;
    span = unit->length + (unit->offset_size == 8 ? 12U : 4U);
    if (span < unit->length || unit->offset > src->sections[unit->section].size ||
        span > src->sections[unit->section].size - unit->offset) return 2;
    first_attr = src->dies[unit->die_index].attribute_index;
    i = unit->die_index + unit->die_count - 1;
    attrs = src->dies[i].attribute_index + src->dies[i].attribute_count - first_attr;
    if (unit->die_count > DWARF_DIE_LIMIT - dst->die_count || attrs > DWARF_ATTRIBUTE_LIMIT - dst->attribute_count ||
        dst->unit_count >= DWARF_UNIT_LIMIT || dst->die_count > record_limit ||
        unit->die_count > record_limit - dst->die_count) return 3;
    end = dst->sections[DWARF_SLOT_TYPES].size;
    if (end > byte_limit || span > byte_limit - end || span > DWARF_SECTION_LIMIT - end) return 3;
    bytes = end + span;
    for (i = 0; i < attrs; i++) {
        const xx_dwarf_attribute *a = &src->attributes[first_attr + i];
        uint64_t n = a->string_value ? strlen(a->string_value) + 1U : 0;
        if (strings > byte_limit || n > byte_limit - strings) return 3;
        strings += n;
        /* Local and absolute references must stay in the imported unit.
         * External type-unit references use ref_sig8, never guessed offsets. */
        if (a->kind == XX_DWARF_VALUE_REFERENCE &&
            a->form != DW_FORM_REF_SUP4 && a->form != DW_FORM_REF_SUP8 && a->form != DW_FORM_GNU_REF_ALT &&
            (a->unsigned_value < unit->offset || a->unsigned_value - unit->offset >= span)) return 2;
    }
    if (dst->import_string_bytes > byte_limit - bytes || strings > byte_limit - bytes - dst->import_string_bytes) return 3;
    if (strings > SIZE_MAX - sizeof(*storage) || bytes > SIZE_MAX ||
        (uint64_t)(dst->unit_count + 1U) * sizeof(*dst->units) > SIZE_MAX ||
        (uint64_t)(dst->die_count + unit->die_count) * sizeof(*dst->dies) > SIZE_MAX ||
        (uint64_t)(dst->attribute_count + attrs) * sizeof(*dst->attributes) > SIZE_MAX) return 3;
    shadow = *dst;
    shadow.units = NULL; shadow.dies = NULL; shadow.attributes = NULL; shadow.signature_slots = NULL;
    shadow.sections[DWARF_SLOT_TYPES].data = NULL;
    storage = (dwarf_import_storage *)xx_mem_alloc(sizeof(*storage) + (size_t)strings);
    shadow.units = (xx_dwarf_unit *)xx_mem_alloc((size_t)(dst->unit_count + 1U) * sizeof(*dst->units));
    shadow.dies = (xx_dwarf_die *)xx_mem_alloc((size_t)(dst->die_count + unit->die_count) * sizeof(*dst->dies));
    shadow.attributes = (xx_dwarf_attribute *)xx_mem_alloc((size_t)(dst->attribute_count + attrs ? dst->attribute_count + attrs : 1U) * sizeof(*dst->attributes));
    shadow.sections[DWARF_SLOT_TYPES].data = (uint8_t *)xx_mem_alloc((size_t)bytes);
    result = 1;
    if (!storage || !shadow.units || !shadow.dies || !shadow.attributes || !shadow.sections[DWARF_SLOT_TYPES].data) goto cleanup;
    if (dst->unit_count) memcpy(shadow.units, dst->units, dst->unit_count * sizeof(*dst->units));
    if (dst->die_count) memcpy(shadow.dies, dst->dies, dst->die_count * sizeof(*dst->dies));
    if (dst->attribute_count) memcpy(shadow.attributes, dst->attributes, dst->attribute_count * sizeof(*dst->attributes));
    if (end) memcpy(shadow.sections[DWARF_SLOT_TYPES].data, dst->sections[DWARF_SLOT_TYPES].data, (size_t)end);
    memcpy(shadow.sections[DWARF_SLOT_TYPES].data + (size_t)end, src->sections[unit->section].data + (size_t)unit->offset, (size_t)span);
    shadow.sections[DWARF_SLOT_TYPES].size = bytes;
    /* Native DW_FORM_string attributes and cached unit strings borrow TYPES.
     * Rebase the shadow before releasing that buffer; failure still leaves all
     * original arrays and pointers intact. Other sections are not moved here.
     * DIE/unit links and signature/line hash slots contain indices, not pointers. */
    for (i = 0; i < dst->attribute_count; i++) {
        xx_dwarf_attribute *a = &shadow.attributes[i];
        uintptr_t p = (uintptr_t)a->string_value;
        uintptr_t start = (uintptr_t)dst->sections[DWARF_SLOT_TYPES].data;
        if (p >= start && p - start < end)
            a->string_value = (const char *)shadow.sections[DWARF_SLOT_TYPES].data + (size_t)(p - start);
    }
    for (i = 0; i < dst->unit_count; i++) {
        xx_dwarf_unit *u = &shadow.units[i];
        const char **cached[3] = { &u->name, &u->producer, &u->compilation_directory };
        for (j = 0; j < 3; j++) {
            uintptr_t p = (uintptr_t)*cached[j];
            uintptr_t start = (uintptr_t)dst->sections[DWARF_SLOT_TYPES].data;
            if (p >= start && p - start < end)
                *cached[j] = (const char *)shadow.sections[DWARF_SLOT_TYPES].data + (size_t)(p - start);
        }
    }
    shadow.units[dst->unit_count] = *unit;
    shadow.units[dst->unit_count].offset = end;
    shadow.units[dst->unit_count].section = XX_DWARF_SECTION_TYPES;
    shadow.units[dst->unit_count].die_index = dst->die_count;
    shadow.units[dst->unit_count].name = NULL;
    shadow.units[dst->unit_count].compilation_directory = NULL;
    shadow.units[dst->unit_count].producer = NULL;
    at = 0;
    for (i = 0; i < attrs; i++) {
        xx_dwarf_attribute *a = &shadow.attributes[dst->attribute_count + i];
        *a = src->attributes[first_attr + i];
        a->unit_index = dst->unit_count;
        a->section = XX_DWARF_SECTION_TYPES;
        if (a->string_value) {
            size_t n = strlen(a->string_value) + 1U;
            memcpy((char *)(storage + 1) + (size_t)at, a->string_value, n);
            a->string_value = (char *)(storage + 1) + (size_t)at;
            at += n;
        }
        if (a->data_offset >= unit->offset && a->data_offset - unit->offset < span)
            a->data_offset = end + a->data_offset - unit->offset;
        if (a->kind == XX_DWARF_VALUE_REFERENCE && a->form != DW_FORM_REF_ADDR &&
            a->form != DW_FORM_REF_SUP4 && a->form != DW_FORM_REF_SUP8 && a->form != DW_FORM_GNU_REF_ALT)
            a->unsigned_value = end + a->unsigned_value - unit->offset;
        else if (a->kind == XX_DWARF_VALUE_REFERENCE && a->form == DW_FORM_REF_ADDR) {
            a->form = DW_FORM_REF8;
            a->unsigned_value = end + a->unsigned_value - unit->offset;
        }
    }
    for (i = 0; i < unit->die_count; i++) {
        xx_dwarf_die *d = &shadow.dies[dst->die_count + i];
        uint32_t *links[3];
        *d = src->dies[unit->die_index + i];
        d->offset = end + d->offset - unit->offset;
        d->section = XX_DWARF_SECTION_TYPES;
        d->unit_index = dst->unit_count;
        d->attribute_index = dst->attribute_count + d->attribute_index - first_attr;
        links[0] = &d->parent_index; links[1] = &d->first_child_index; links[2] = &d->next_sibling_index;
        for (j = 0; j < 3; j++) if (*links[j] != XX_DWARF_INDEX_NONE)
            *links[j] = dst->die_count + *links[j] - unit->die_index;
    }
    for (i = 0; i < shadow.dies[dst->die_count].attribute_count; i++)
        dwarf_update_unit_from_attribute(&shadow.units[dst->unit_count], &shadow.attributes[dst->attribute_count + i]);
    shadow.unit_count++; shadow.die_count += unit->die_count; shadow.attribute_count += attrs;
    shadow.unit_capacity = shadow.unit_count; shadow.die_capacity = shadow.die_count; shadow.attribute_capacity = shadow.attribute_count;
    shadow.signature_capacity = 0;
    if (!dwarf_build_signatures(&shadow)) goto cleanup;
    xx_mem_free(dst->units); xx_mem_free(dst->dies); xx_mem_free(dst->attributes); xx_mem_free(dst->signature_slots);
    if (!(dst->shared_sections & (UINT32_C(1) << DWARF_SLOT_TYPES))) xx_mem_free(dst->sections[DWARF_SLOT_TYPES].data);
    shadow.shared_sections &= ~(UINT32_C(1) << DWARF_SLOT_TYPES);
    storage->next = dst->imports;
    shadow.imports = storage;
    shadow.import_string_bytes += strings;
    *dst = shadow;
    return 0;
cleanup:
    xx_mem_free(storage); xx_mem_free(shadow.units); xx_mem_free(shadow.dies); xx_mem_free(shadow.attributes);
    xx_mem_free(shadow.signature_slots); xx_mem_free(shadow.sections[DWARF_SLOT_TYPES].data);
    return result;
}

bool xx_dwarf_has_imports(const xx_dwarf *dwarf)
{
    return dwarf && dwarf->imports;
}
int xx_dwarf_imports_to_info(xx_dwarf *dwarf, uint64_t byte_limit)
{
    uint64_t base, size;
    uint32_t i;
    uint8_t *bytes;
    if (!dwarf || !dwarf->imports) return 0;
    base = dwarf->sections[DWARF_SLOT_INFO].size;
    size = dwarf->sections[DWARF_SLOT_TYPES].size;
    if (base > byte_limit || size > byte_limit - base || base > DWARF_SECTION_LIMIT ||
        size > DWARF_SECTION_LIMIT - base || base + size > SIZE_MAX) return 3;
    bytes = (uint8_t *)xx_mem_alloc((size_t)(base + size));
    if (!bytes) return 1;
    if (base) memcpy(bytes, dwarf->sections[DWARF_SLOT_INFO].data, (size_t)base);
    if (size) memcpy(bytes + (size_t)base, dwarf->sections[DWARF_SLOT_TYPES].data, (size_t)size);
    /* TYPES stays owned by the reader: its original inline strings may still
     * be referenced. INFO inline strings are rebased below before its release. */
    for (i = 0; i < dwarf->unit_count; i++) if (dwarf->units[i].section == XX_DWARF_SECTION_TYPES) {
        dwarf->units[i].section = XX_DWARF_SECTION_INFO;
        dwarf->units[i].offset += base;
    }
    for (i = 0; i < dwarf->die_count; i++) if (dwarf->dies[i].section == XX_DWARF_SECTION_TYPES) {
        dwarf->dies[i].section = XX_DWARF_SECTION_INFO;
        dwarf->dies[i].offset += base;
    }
    for (i = 0; i < dwarf->attribute_count; i++) {
        xx_dwarf_attribute *a = &dwarf->attributes[i];
        if (a->section != XX_DWARF_SECTION_TYPES) continue;
        a->section = XX_DWARF_SECTION_INFO;
        a->data_offset += base;
        if (a->kind == XX_DWARF_VALUE_REFERENCE && a->form != DW_FORM_REF_ADDR &&
            a->form != DW_FORM_REF_SUP4 && a->form != DW_FORM_REF_SUP8 && a->form != DW_FORM_GNU_REF_ALT)
            a->unsigned_value += base;
    }
    /* INFO string values are rebased only if they point into its old buffer. */
    for (i = 0; i < dwarf->attribute_count; i++) {
        xx_dwarf_attribute *a = &dwarf->attributes[i];
        uintptr_t p = (uintptr_t)a->string_value, start = (uintptr_t)dwarf->sections[DWARF_SLOT_INFO].data;
        if (p >= start && p - start < base) a->string_value = (const char *)bytes + (size_t)(p - start);
    }
    for (i = 0; i < dwarf->unit_count; i++) {
        xx_dwarf_unit *u = &dwarf->units[i];
        uint32_t j;
        u->name = NULL; u->producer = NULL; u->compilation_directory = NULL;
        if (u->die_count) for (j = 0; j < dwarf->dies[u->die_index].attribute_count; j++)
            dwarf_update_unit_from_attribute(u, &dwarf->attributes[dwarf->dies[u->die_index].attribute_index + j]);
    }
    if (!(dwarf->shared_sections & (UINT32_C(1) << DWARF_SLOT_INFO))) xx_mem_free(dwarf->sections[DWARF_SLOT_INFO].data);
    dwarf->sections[DWARF_SLOT_INFO].data = bytes;
    dwarf->sections[DWARF_SLOT_INFO].size = base + size;
    dwarf->shared_sections &= ~(UINT32_C(1) << DWARF_SLOT_INFO);
    return 0;
}
