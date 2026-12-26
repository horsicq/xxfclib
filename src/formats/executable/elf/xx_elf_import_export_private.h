/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * Private implementation shared by the independently optional providers.
 */
#include "xxfclib/formats/executable/elf/xx_elf.h"
#include "xxfclib/memory/xx_memory.h"
#include <limits.h>

#define ELF_IE_LIMIT UINT64_C(1048576)
#define ELF_IE_NAMES_LIMIT UINT64_C(67108864)
#define ELF_IE_VERSION_COUNT 32768U

typedef struct elf_ie_range {
    uint64_t offset;
    uint64_t size;
} elf_ie_range;

typedef struct elf_ie_version {
    elf_ie_range strings;
    uint32_t name;
    uint32_t library;
    bool present;
    bool requirement;
} elf_ie_version;

typedef struct elf_ie_cursor {
    xx_elf *elf;
    uint64_t available;
    uint64_t next_section;
    uint64_t symbol_index;
    uint64_t symbol_count;
    uint64_t stride;
    uint64_t visited;
    uint64_t metadata_steps;
    uint64_t mapping_steps;
    uint64_t name_bytes;
    elf_ie_range symbols;
    elf_ie_range strings;
    elf_ie_range versym;
    elf_ie_range xindex;
    uint64_t xindex_stride;
    elf_ie_version *versions;
    uint64_t *slots;
    bool big;
    bool wide;
    bool have_sections;
    bool dynamic_used;
    bool done;
} elf_ie_cursor;

static bool elf_ie_error(xx_pd_struct *pd, const char *message)
{
    xx_pd_set_error(pd, XXFC_ERR_INVALID_ARG, message);
    return false;
}

static bool elf_ie_running(xx_pd_struct *pd)
{
    return !xx_pd_is_stopped(pd) || elf_ie_error(pd, "ELF import/export cursor cancelled");
}

static bool elf_ie_work(elf_ie_cursor *c, xx_pd_struct *pd)
{
    if (++c->metadata_steps > ELF_IE_LIMIT) return elf_ie_error(pd, "ELF metadata traversal budget exceeded");
    return elf_ie_running(pd);
}

static uint16_t elf_ie_u16(const elf_ie_cursor *c, const uint8_t *p)
{
    return c->big ? (uint16_t)(((uint16_t)p[0] << 8U) | p[1]) : (uint16_t)(((uint16_t)p[1] << 8U) | p[0]);
}

static uint32_t elf_ie_u32(const elf_ie_cursor *c, const uint8_t *p)
{
    uint32_t result = 0U;
    unsigned i;
    for (i = 0U; i < 4U; ++i) result = (result << 8U) | p[c->big ? i : 3U - i];
    return result;
}

static uint64_t elf_ie_u64(const elf_ie_cursor *c, const uint8_t *p)
{
    uint64_t result = 0U;
    unsigned i;
    for (i = 0U; i < 8U; ++i) result = (result << 8U) | p[c->big ? i : 7U - i];
    return result;
}

static bool elf_ie_range_valid(const elf_ie_cursor *c, elf_ie_range r)
{
    return r.offset <= c->available && r.size <= c->available - r.offset;
}

static bool elf_ie_read(elf_ie_cursor *c, elf_ie_range r, uint64_t at, void *bytes, size_t size, xx_pd_struct *pd)
{
    int64_t absolute;
    if (!elf_ie_running(pd)) return false;
    if (!elf_ie_range_valid(c, r) || at > r.size || (uint64_t)size > r.size - at)
        return elf_ie_error(pd, "ELF import/export table read outside input");
    /* available was checked against INT64_MAX - base during initialization. */
    absolute = c->elf->format.base_address + (int64_t)(r.offset + at);
    if (!xx_io_read_at(c->elf->format.device, absolute, bytes, size))
        return elf_ie_error(pd, "Cannot read ELF import/export table");
    return true;
}

static elf_ie_range elf_ie_section(const xx_elf_section_header *s)
{
    elf_ie_range r;
    r.offset = s->offset;
    r.size = s->size;
    return r;
}

/* A VA must be backed by file bytes; memory_size includes zero-filled BSS. */
static bool elf_ie_map(elf_ie_cursor *c, uint64_t address, elf_ie_range *r)
{
    uint64_t i;
    for (i = 0U; i < c->elf->program_header_count; ++i) {
        const xx_elf_program_header *p = &c->elf->program_headers[i];
        uint64_t delta;
        /* File offsets are optional. Stop expensive repeated address lookups
         * rather than multiplying a large header count by every symbol. */
        if (c->mapping_steps >= ELF_IE_LIMIT) return false;
        ++c->mapping_steps;
        if (p->type != XX_ELF_PROGRAM_LOAD || address < p->virtual_address) continue;
        delta = address - p->virtual_address;
        if (delta >= p->file_size || p->offset > c->available || p->file_size > c->available - p->offset) continue;
        r->offset = p->offset + delta;
        r->size = p->file_size - delta;
        return true;
    }
    return false;
}

#ifndef ELF_IE_METADATA_ONLY
static int64_t elf_ie_target_offset(elf_ie_cursor *c, uint64_t address, uint64_t size)
{
    elf_ie_range r;
    uint64_t i;
    if (elf_ie_map(c, address, &r) && size <= r.size) return c->elf->format.base_address + (int64_t)r.offset;
    for (i = 0U; i < c->elf->section_header_count; ++i) {
        const xx_elf_section_header *s = &c->elf->section_headers[i];
        uint64_t delta;
        if (c->mapping_steps >= ELF_IE_LIMIT) return -1;
        ++c->mapping_steps;
        if (s->type == XX_ELF_SECTION_NOBITS || !(s->flags & XX_ELF_SECTION_FLAG_ALLOC) || address < s->address) continue;
        delta = address - s->address;
        r = elf_ie_section(s);
        if (elf_ie_range_valid(c, r) && delta < r.size && size <= r.size - delta)
            return c->elf->format.base_address + (int64_t)(r.offset + delta);
    }
    return -1;
}

#endif /* ELF_IE_METADATA_ONLY */

#ifdef ELF_IE_METADATA_ONLY
static char *elf_ie_string(elf_ie_cursor *c, elf_ie_range strings, uint64_t index, xx_pd_struct *pd)
#else
static char *elf_ie_string(elf_ie_cursor *c, elf_ie_range strings, uint32_t index, xx_pd_struct *pd)
#endif /* ELF_IE_METADATA_ONLY */
{
    char *result = NULL;
    uint64_t used = 0U;
#ifdef ELF_IE_METADATA_ONLY
    /* Index zero denotes no name even when the string table is empty. */
    if (!strings.size && !index) {
        if (!elf_ie_range_valid(c, strings)) {
            elf_ie_error(pd, "Invalid ELF import/export string offset");
            return NULL;
        }
        if (c->name_bytes >= ELF_IE_NAMES_LIMIT) {
            elf_ie_error(pd, "ELF import/export string budget exceeded");
            return NULL;
        }
        result = (char *)xx_mem_alloc(1U);
        if (!result) {
            xx_pd_set_error(pd, XXFC_ERR_OUT_OF_MEMORY, "Cannot allocate ELF import/export name");
            return NULL;
        }
        result[0] = '\0';
        ++c->name_bytes;
        return result;
    }
#endif /* ELF_IE_METADATA_ONLY */
    if (!elf_ie_range_valid(c, strings) || index >= strings.size) {
        elf_ie_error(pd, "Invalid ELF import/export string offset");
        return NULL;
    }
    while (used < strings.size - index && used <= UINT64_C(65536)) {
        uint8_t bytes[256];
        size_t amount = (size_t)((strings.size - index - used) > sizeof(bytes) ? sizeof(bytes) : strings.size - index - used);
        size_t length;
        char *grown;
        if (!elf_ie_read(c, strings, index + used, bytes, amount, pd)) break;
        for (length = 0U; length < amount && bytes[length]; ++length) {}
        if (used + length > UINT64_C(65536) || used + length + 1U > ELF_IE_NAMES_LIMIT - c->name_bytes) break;
        grown = (char *)xx_mem_realloc(result, (size_t)(used + length + 1U));
        if (!grown) {
            xx_pd_set_error(pd, XXFC_ERR_OUT_OF_MEMORY, "Cannot allocate ELF import/export name");
            xx_mem_free(result);
            return NULL;
        }
        result = grown;
        xx_mem_copy(result + used, bytes, length);
        used += length;
        result[used] = '\0';
        if (length < amount) {
            c->name_bytes += used + 1U;
            return result;
        }
    }
    xx_mem_free(result);
    elf_ie_error(pd, "Unterminated or oversized ELF import/export name");
    return NULL;
}

static bool elf_ie_set_version(elf_ie_cursor *c, uint16_t index, elf_ie_range strings, uint32_t name, uint32_t library, bool requirement, xx_pd_struct *pd)
{
    elf_ie_version *v = &c->versions[index & 0x7fffU];
    if ((index & 0x7fffU) == 0U || v->present || name >= strings.size || (requirement && library >= strings.size))
        return elf_ie_error(pd, "Invalid or duplicate ELF version index");
    v->strings = strings;
    v->name = name;
    v->library = library;
    v->present = true;
    v->requirement = requirement;
    return true;
}

/* All next/aux offsets are relative to their enclosing node. Forward-only
 * traversal and a budget bound both cyclic and adversarially long chains. */
static bool elf_ie_versions(elf_ie_cursor *c, elf_ie_range r, elf_ie_range strings, bool need, uint64_t expected, xx_pd_struct *pd)
{
    uint64_t at = 0U;
    uint64_t nodes = 0U;
    if (!elf_ie_range_valid(c, r) || !elf_ie_range_valid(c, strings) || !r.size)
        return elf_ie_error(pd, "Invalid ELF version table range");
    for (;;) {
        uint8_t b[20];
        uint32_t next, aux, library = 0U;
        uint16_t count, index = 0U;
        uint64_t a, j;
        unsigned minimum = need ? 16U : 20U;
        if (++nodes > ELF_IE_VERSION_COUNT || ++c->metadata_steps > ELF_IE_LIMIT)
            return elf_ie_error(pd, "ELF version traversal budget exceeded");
        if (!elf_ie_read(c, r, at, b, minimum, pd)) return false;
        if (elf_ie_u16(c, b) != 1U) return elf_ie_error(pd, "Invalid ELF version table revision");
        count = elf_ie_u16(c, b + (need ? 2U : 6U));
        if (need) library = elf_ie_u32(c, b + 4U);
        else index = elf_ie_u16(c, b + 4U);
        aux = elf_ie_u32(c, b + (need ? 8U : 12U));
        next = elf_ie_u32(c, b + (need ? 12U : 16U));
        if (!count || aux < minimum || aux > r.size - at || (next && (next < minimum || next > r.size - at)))
            return elf_ie_error(pd, "Invalid ELF version node links");
        a = at + aux;
        for (j = 0U; j < count; ++j) {
            uint32_t anext, name;
            if (++c->metadata_steps > ELF_IE_LIMIT) return elf_ie_error(pd, "ELF version traversal budget exceeded");
            if (!elf_ie_read(c, r, a, b, need ? 16U : 8U, pd)) return false;
            name = elf_ie_u32(c, b + (need ? 8U : 0U));
            anext = elf_ie_u32(c, b + (need ? 12U : 4U));
            if (need) index = elf_ie_u16(c, b + 6U);
            if ((need || j == 0U) && !elf_ie_set_version(c, index, strings, name, library, need, pd)) return false;
            if (name >= strings.size) return elf_ie_error(pd, "Invalid ELF version name");
            if (j + 1U < count) {
                if (anext < (need ? 16U : 8U) || anext > r.size - a) return elf_ie_error(pd, "Invalid ELF version auxiliary link");
                a += anext;
            } else if (anext) return elf_ie_error(pd, "ELF version auxiliary count mismatch");
        }
        if (!next) break;
        at += next;
    }
    return !expected || nodes == expected || elf_ie_error(pd, "ELF version node count mismatch");
}

#ifndef ELF_IE_METADATA_ONLY
static bool elf_ie_slot_type(const elf_ie_cursor *c, uint32_t type)
{
    switch (c->elf->machine) {
        case 3U:  /* i386 */
        case 62U: return type == 6U || type == 7U; /* x86-64 */
        case 40U: return type == 21U || type == 22U; /* ARM */
        case 183U: return type == 1025U || type == 1026U; /* AArch64 */
        case 20U:
        case 21U: return type == 20U || type == 21U; /* PowerPC */
        case 22U: return type == 10U || type == 11U; /* s390 */
        case 243U: return type == 5U; /* RISC-V JUMP_SLOT */
        default: return false;
    }
}

static bool elf_ie_relocations(elf_ie_cursor *c, elf_ie_range r, uint64_t stride, bool rela, xx_pd_struct *pd)
{
    uint64_t at, canonical = c->wide ? (rela ? 24U : 16U) : (rela ? 12U : 8U);
    if (!elf_ie_range_valid(c, r) || stride < canonical || r.size % stride || r.size / stride > ELF_IE_LIMIT)
        return elf_ie_error(pd, "Invalid ELF relocation table layout");
    for (at = 0U; at < r.size; at += stride) {
        uint8_t b[24];
        uint64_t info, symbol, address;
        uint32_t type;
        if (++c->metadata_steps > ELF_IE_LIMIT) return elf_ie_error(pd, "ELF relocation traversal budget exceeded");
        if (!elf_ie_read(c, r, at, b, (size_t)canonical, pd)) return false;
        address = c->wide ? elf_ie_u64(c, b) : elf_ie_u32(c, b);
        info = c->wide ? elf_ie_u64(c, b + 8U) : elf_ie_u32(c, b + 4U);
        symbol = c->wide ? info >> 32U : info >> 8U;
        type = c->wide ? (uint32_t)info : (uint32_t)(info & 0xffU);
        /* MIPS64 stores r_sym as a word followed by four byte fields,
         * rather than using the generic endian-dependent 64-bit r_info. */
        if (c->wide && c->elf->machine == 8U) {
            symbol = elf_ie_u32(c, b + 8U);
            type = b[15];
        }
        if (symbol >= c->symbol_count) return elf_ie_error(pd, "ELF relocation symbol outside dynamic table");
        if (symbol && elf_ie_slot_type(c, type) && c->slots[symbol] == UINT64_MAX) c->slots[symbol] = address;
    }
    return true;
}

#endif /* ELF_IE_METADATA_ONLY */

static bool elf_ie_table(elf_ie_cursor *c, xx_pd_struct *pd)
{
    uint64_t canonical = c->wide ? 24U : 16U;
    uint64_t i;
#ifdef ELF_IE_METADATA_ONLY
    if (!elf_ie_range_valid(c, c->symbols) || !elf_ie_range_valid(c, c->strings) ||
        c->stride < canonical || c->symbols.size % c->stride)
#else
    if (!elf_ie_range_valid(c, c->symbols) || !elf_ie_range_valid(c, c->strings) || !c->strings.size ||
        c->stride < canonical || c->symbols.size % c->stride)
#endif /* ELF_IE_METADATA_ONLY */
        return elf_ie_error(pd, "Invalid ELF dynamic symbol table layout");
    c->symbol_count = c->symbols.size / c->stride;
    if (c->symbol_count > ELF_IE_LIMIT - c->visited) return elf_ie_error(pd, "ELF dynamic symbol budget exceeded");
    c->visited += c->symbol_count;
    c->symbol_index = 1U; /* STN_UNDEF is never an import or export. */
    if (c->versym.size && (!elf_ie_range_valid(c, c->versym) || c->symbol_count > c->versym.size / 2U))
        return elf_ie_error(pd, "Truncated ELF version index table");
    if (c->xindex.size && (!elf_ie_range_valid(c, c->xindex) || c->xindex_stride < 4U ||
        c->xindex.size % c->xindex_stride || c->symbol_count > c->xindex.size / c->xindex_stride))
        return elf_ie_error(pd, "Truncated ELF extended symbol section table");
    if (c->versym.size) {
        c->versions = (elf_ie_version *)xx_mem_calloc(ELF_IE_VERSION_COUNT, sizeof(*c->versions));
        if (!c->versions) goto memory;
    }
    if (c->symbol_count) {
        c->slots = (uint64_t *)xx_mem_alloc((size_t)c->symbol_count * sizeof(*c->slots));
        if (!c->slots) goto memory;
        for (i = 0U; i < c->symbol_count; ++i) c->slots[i] = UINT64_MAX;
    }
    return true;
memory:
    xx_pd_set_error(pd, XXFC_ERR_OUT_OF_MEMORY, "Cannot allocate ELF dynamic symbol metadata");
    return false;
}

static bool elf_ie_section_table(elf_ie_cursor *c, uint64_t index, xx_pd_struct *pd)
{
    const xx_elf_section_header *s = &c->elf->section_headers[index];
    uint64_t i;
    c->symbols = elf_ie_section(s);
    c->stride = s->entry_size;
    if (s->link >= c->elf->section_header_count || c->elf->section_headers[s->link].type != XX_ELF_SECTION_STRTAB)
        return elf_ie_error(pd, "Invalid ELF dynamic symbol string table link");
    c->strings = elf_ie_section(&c->elf->section_headers[s->link]);
    for (i = 0U; i < c->elf->section_header_count; ++i) {
        const xx_elf_section_header *v = &c->elf->section_headers[i];
        if (!elf_ie_work(c, pd)) return false;
        if (v->type == XX_ELF_SECTION_GNU_VERSYM && v->link == index) {
            if (c->versym.size || v->entry_size != 2U || v->size % 2U) return elf_ie_error(pd, "Invalid ELF version index layout");
            c->versym = elf_ie_section(v);
            if (!v->size && c->symbols.size) return elf_ie_error(pd, "Empty ELF version index table");
        }
        if (v->type == XX_ELF_SECTION_SYMTAB_SHNDX && v->link == index) {
            if (c->xindex.size || (!v->size && c->symbols.size)) return elf_ie_error(pd, "Invalid ELF extended symbol section table");
            c->xindex = elf_ie_section(v);
            c->xindex_stride = v->entry_size ? v->entry_size : 4U;
        }
    }
    if (!elf_ie_table(c, pd)) return false;
    for (i = 0U; i < c->elf->section_header_count; ++i) {
        const xx_elf_section_header *v = &c->elf->section_headers[i];
        if (!elf_ie_work(c, pd)) return false;
#ifndef ELF_IE_METADATA_ONLY
        if ((v->type == XX_ELF_SECTION_REL || v->type == XX_ELF_SECTION_RELA) && v->link == index) {
            if (!elf_ie_relocations(c, elf_ie_section(v), v->entry_size, v->type == XX_ELF_SECTION_RELA, pd)) return false;
        }
#endif /* ELF_IE_METADATA_ONLY */
        if (c->versions && (v->type == XX_ELF_SECTION_GNU_VERNEED || v->type == XX_ELF_SECTION_GNU_VERDEF) && v->link == s->link) {
            if (!elf_ie_versions(c, elf_ie_section(v), c->strings, v->type == XX_ELF_SECTION_GNU_VERNEED, v->info, pd)) return false;
        }
    }
    return true;
}

typedef struct elf_ie_dynamic {
    uint64_t symtab, syment, strtab, strsz, hash, gnu_hash, xindex;
#ifdef ELF_IE_METADATA_ONLY
    /* METADATA_ONLY pointer-presence: VA zero is file-backed too. */
    bool have_symtab, have_strtab, have_strsz, have_hash, have_gnu_hash;
    bool have_versym, have_xindex, have_verneed, have_verdef;
#endif /* ELF_IE_METADATA_ONLY */
    uint64_t versym, verneed, verneednum, verdef, verdefnum;
    uint64_t rel, relsz, relent, rela, relasz, relaent, jmprel, pltrelsz, pltrel;
} elf_ie_dynamic;

static bool elf_ie_hash_count(elf_ie_cursor *c, const elf_ie_dynamic *d, uint64_t *count, xx_pd_struct *pd)
{
    elf_ie_range r;
    uint8_t b[16];
#ifdef ELF_IE_METADATA_ONLY
    if (d->have_hash) {
#else
    if (d->hash) {
#endif /* ELF_IE_METADATA_ONLY */
        uint64_t buckets, chains;
        if (!elf_ie_map(c, d->hash, &r) || !elf_ie_read(c, r, 0U, b, 8U, pd)) return elf_ie_error(pd, "Invalid ELF SysV hash table");
        buckets = elf_ie_u32(c, b);
        chains = elf_ie_u32(c, b + 4U);
        if (!buckets || chains > ELF_IE_LIMIT || 8U + (buckets + chains) * 4U > r.size)
            return elf_ie_error(pd, "Truncated ELF SysV hash table");
        *count = chains;
        return true;
    }
#ifdef ELF_IE_METADATA_ONLY
    if (d->have_gnu_hash) {
#else
    if (d->gnu_hash) {
#endif /* ELF_IE_METADATA_ONLY */
        uint64_t buckets, first, bloom, bucket_at, chain_at, i, maximum = 0U, steps = 0U;
        if (!elf_ie_map(c, d->gnu_hash, &r) || !elf_ie_read(c, r, 0U, b, 16U, pd)) return elf_ie_error(pd, "Invalid ELF GNU hash table");
        buckets = elf_ie_u32(c, b);
        first = elf_ie_u32(c, b + 4U);
        bloom = elf_ie_u32(c, b + 8U);
        bucket_at = 16U + bloom * (c->wide ? 8U : 4U);
        chain_at = bucket_at + buckets * 4U;
        if (!buckets || !bloom || buckets > ELF_IE_LIMIT || first > ELF_IE_LIMIT || chain_at > r.size)
            return elf_ie_error(pd, "Invalid ELF GNU hash table layout");
        for (i = 0U; i < buckets; ++i) {
            uint64_t symbol;
            if (!elf_ie_read(c, r, bucket_at + i * 4U, b, 4U, pd)) return false;
            symbol = elf_ie_u32(c, b);
            if (!symbol) continue;
            if (symbol < first || symbol >= ELF_IE_LIMIT) return elf_ie_error(pd, "Invalid ELF GNU hash bucket");
            if (symbol > maximum) maximum = symbol;
        }
        /* Only the last nonempty bucket's chain is needed for the extent. */
        if (maximum) {
            uint64_t symbol = maximum;
            for (;;) {
                if (++steps > ELF_IE_LIMIT || symbol >= ELF_IE_LIMIT ||
                    !elf_ie_read(c, r, chain_at + (symbol - first) * 4U, b, 4U, pd))
                    return elf_ie_error(pd, "Unterminated ELF GNU hash chain");
                ++symbol;
                if (elf_ie_u32(c, b) & 1U) break;
            }
            *count = symbol;
        } else {
            *count = first;
            /* GNU ld writes an empty table, whose first symbol is always 1, when
             * a file exports nothing. It then says nothing about the imports,
             * but GNU ld puts the string table right behind the symbols. */
            if (first == 1U && d->syment && d->strtab > d->symtab && !((d->strtab - d->symtab) % d->syment) &&
                (d->strtab - d->symtab) / d->syment <= ELF_IE_LIMIT) *count = (d->strtab - d->symtab) / d->syment;
        }
        return true;
    }
    return elf_ie_error(pd, "ELF dynamic symbol count requires a hash table");
}

static bool elf_ie_dynamic_range(elf_ie_cursor *c, uint64_t address, uint64_t size, elf_ie_range *r, xx_pd_struct *pd)
{
    if (!elf_ie_map(c, address, r) || size > r->size) return elf_ie_error(pd, "ELF dynamic table outside load segment");
    r->size = size;
    return true;
}

static bool elf_ie_dynamic_table(elf_ie_cursor *c, xx_pd_struct *pd)
{
    elf_ie_dynamic d = {0};
    elf_ie_range dynamic = {0}, r;
    uint64_t i, at, count, entry = c->wide ? 16U : 8U;
    bool found = false, terminated = false;
    for (i = 0U; i < c->elf->program_header_count; ++i) {
        const xx_elf_program_header *p = &c->elf->program_headers[i];
        if (!elf_ie_work(c, pd)) return false;
        if (p->type != XX_ELF_PROGRAM_DYNAMIC) continue;
        if (found) return elf_ie_error(pd, "Multiple ELF dynamic segments");
        found = true;
        dynamic.offset = p->offset;
        dynamic.size = p->file_size;
    }
    if (!found) { c->done = true; return true; }
    if (!elf_ie_range_valid(c, dynamic) || dynamic.size % entry || dynamic.size / entry > ELF_IE_LIMIT)
        return elf_ie_error(pd, "Invalid ELF dynamic segment layout");
    for (at = 0U; at < dynamic.size; at += entry) {
        uint8_t b[16];
        uint64_t tag, value;
        if (!elf_ie_read(c, dynamic, at, b, (size_t)entry, pd)) return false;
        tag = c->wide ? elf_ie_u64(c, b) : elf_ie_u32(c, b);
        value = c->wide ? elf_ie_u64(c, b + 8U) : elf_ie_u32(c, b + 4U);
        if (!tag) { terminated = true; break; }
        switch (tag) {
            case 4U: d.hash = value; break;
            case 5U: d.strtab = value; break;
            case 6U: d.symtab = value; break;
            case 7U: d.rela = value; break;
            case 8U: d.relasz = value; break;
            case 9U: d.relaent = value; break;
            case 10U: d.strsz = value; break;
            case 11U: d.syment = value; break;
            case 17U: d.rel = value; break;
            case 18U: d.relsz = value; break;
            case 19U: d.relent = value; break;
            case 20U: d.pltrel = value; break;
            case 23U: d.jmprel = value; break;
            case 34U: d.xindex = value; break; /* DT_SYMTAB_SHNDX */
            case 2U: d.pltrelsz = value; break;
            case UINT64_C(0x6ffffef5): d.gnu_hash = value; break;
            case UINT64_C(0x6ffffff0): d.versym = value; break;
            case UINT64_C(0x6ffffffc): d.verdef = value; break;
            case UINT64_C(0x6ffffffd): d.verdefnum = value; break;
            case UINT64_C(0x6ffffffe): d.verneed = value; break;
            case UINT64_C(0x6fffffff): d.verneednum = value; break;
            default: break;
        }
#ifdef ELF_IE_METADATA_ONLY
        switch (tag) {
            case 4U: d.have_hash = true; break;
            case 5U: d.have_strtab = true; break;
            case 6U: d.have_symtab = true; break;
            case 10U: d.have_strsz = true; break;
            case 34U: d.have_xindex = true; break;
            case UINT64_C(0x6ffffef5): d.have_gnu_hash = true; break;
            case UINT64_C(0x6ffffff0): d.have_versym = true; break;
            case UINT64_C(0x6ffffffc): d.have_verdef = true; break;
            case UINT64_C(0x6ffffffe): d.have_verneed = true; break;
            default: break;
        }
#endif /* ELF_IE_METADATA_ONLY */
    }
    if (!terminated) return elf_ie_error(pd, "Unterminated ELF dynamic segment");
#ifdef ELF_IE_METADATA_ONLY
    if (!d.have_symtab && !d.syment) { c->done = true; return true; }
    if (!d.have_symtab || !d.have_strtab || !d.have_strsz || d.syment < (c->wide ? 24U : 16U))
        return elf_ie_error(pd, "Incomplete ELF dynamic symbol table");
#else
    if (!d.symtab && !d.syment) { c->done = true; return true; }
    if (!d.symtab || !d.strtab || !d.strsz || d.syment < (c->wide ? 24U : 16U))
        return elf_ie_error(pd, "Incomplete ELF dynamic symbol table");
#endif /* ELF_IE_METADATA_ONLY */
    if (!elf_ie_hash_count(c, &d, &count, pd)) return false;
    if (d.syment > UINT64_MAX / (count ? count : 1U)) return elf_ie_error(pd, "ELF dynamic symbol table size overflow");
    c->stride = d.syment;
    if (!elf_ie_dynamic_range(c, d.symtab, count * d.syment, &c->symbols, pd) ||
        !elf_ie_dynamic_range(c, d.strtab, d.strsz, &c->strings, pd)) return false;
#ifdef ELF_IE_METADATA_ONLY
    if (d.have_versym && !elf_ie_dynamic_range(c, d.versym, count * 2U, &c->versym, pd)) return false;
#else
    if (d.versym && !elf_ie_dynamic_range(c, d.versym, count * 2U, &c->versym, pd)) return false;
#endif /* ELF_IE_METADATA_ONLY */
#ifdef ELF_IE_METADATA_ONLY
    if (d.have_xindex) {
#else
    if (d.xindex) {
#endif /* ELF_IE_METADATA_ONLY */
        if (!elf_ie_dynamic_range(c, d.xindex, count * 4U, &c->xindex, pd)) return false;
        c->xindex_stride = 4U;
    }
    if (!elf_ie_table(c, pd)) return false;
#ifdef ELF_IE_METADATA_ONLY
    if (c->versions && d.have_verneed) {
#else
    if (c->versions && d.verneed) {
#endif /* ELF_IE_METADATA_ONLY */
        if (!d.verneednum || !elf_ie_map(c, d.verneed, &r) || !elf_ie_versions(c, r, c->strings, true, d.verneednum, pd))
            return elf_ie_error(pd, "Invalid ELF dynamic version requirements");
    }
#ifdef ELF_IE_METADATA_ONLY
    if (c->versions && d.have_verdef) {
#else
    if (c->versions && d.verdef) {
#endif /* ELF_IE_METADATA_ONLY */
        if (!d.verdefnum || !elf_ie_map(c, d.verdef, &r) || !elf_ie_versions(c, r, c->strings, false, d.verdefnum, pd))
            return elf_ie_error(pd, "Invalid ELF dynamic version definitions");
    }
#ifndef ELF_IE_METADATA_ONLY
    if (d.rel || d.relsz) {
        if (!d.rel || !elf_ie_dynamic_range(c, d.rel, d.relsz, &r, pd) || !elf_ie_relocations(c, r, d.relent, false, pd)) return false;
    }
    if (d.rela || d.relasz) {
        if (!d.rela || !elf_ie_dynamic_range(c, d.rela, d.relasz, &r, pd) || !elf_ie_relocations(c, r, d.relaent, true, pd)) return false;
    }
    if (d.jmprel || d.pltrelsz) {
        bool rela = d.pltrel == 7U;
        if (!d.jmprel || (d.pltrel != 7U && d.pltrel != 17U) || !elf_ie_dynamic_range(c, d.jmprel, d.pltrelsz, &r, pd))
            return elf_ie_error(pd, "Invalid ELF PLT relocation table");
        if (!elf_ie_relocations(c, r, c->wide ? (rela ? 24U : 16U) : (rela ? 12U : 8U), rela, pd)) return false;
    }
#endif /* ELF_IE_METADATA_ONLY */
    return true;
}

static void elf_ie_clear_table(elf_ie_cursor *c)
{
    xx_mem_free(c->versions);
    xx_mem_free(c->slots);
    c->versions = NULL;
    c->slots = NULL;
    c->versym.offset = 0U;
    c->versym.size = 0U;
    c->xindex.offset = 0U;
    c->xindex.size = 0U;
    c->xindex_stride = 0U;
    c->symbol_count = 0U;
    c->symbol_index = 0U;
}

#ifndef ELF_IE_METADATA_ONLY
static void elf_ie_free(void *ptr)
{
    elf_ie_cursor *c = (elf_ie_cursor *)ptr;
    if (!c) return;
    elf_ie_clear_table(c);
    xx_mem_free(c);
}

static bool elf_ie_next_table(elf_ie_cursor *c, xx_pd_struct *pd)
{
    elf_ie_clear_table(c);
    while (c->next_section < c->elf->section_header_count) {
        uint64_t index = c->next_section++;
        if (!elf_ie_work(c, pd)) return false;
        if (c->elf->section_headers[index].type == XX_ELF_SECTION_DYNSYM) {
            c->have_sections = true;
            return elf_ie_section_table(c, index, pd);
        }
    }
    if (!c->have_sections && !c->dynamic_used) {
        c->dynamic_used = true;
        return elf_ie_dynamic_table(c, pd);
    }
    c->done = true;
    return true;
}

#if ELF_IE_IMPORT
#define ELF_IE_RECORD xx_import_record
#define ELF_IE_STATE xx_import_state
#define ELF_IE_INIT xx_import_state_init
#define ELF_IE_CLEANUP xx_import_record_cleanup
#define ELF_IE_STATE_FREE xx_import_state_free
#else
#define ELF_IE_RECORD xx_export_record
#define ELF_IE_STATE xx_export_state
#define ELF_IE_INIT xx_export_state_init
#define ELF_IE_CLEANUP xx_export_record_cleanup
#define ELF_IE_STATE_FREE xx_export_state_free
#endif

static bool elf_ie_next(Abstractformat *format, ELF_IE_STATE *state, xx_pd_struct *pd)
{
    elf_ie_cursor *c;
    if (!format || !state || state->format != format || !state->internal_state || state->failed) return false;
    c = (elf_ie_cursor *)state->internal_state;
    ELF_IE_CLEANUP(&state->current_record);
    state->has_record = false;
    if (c->done) return false;
    for (;;) {
        uint8_t b[24], info;
        uint32_t name, section;
        uint64_t symbol, value, size;
        uint16_t version = 0U;
        ELF_IE_RECORD *record = &state->current_record;
        if (!elf_ie_running(pd)) goto failed;
        if (c->symbol_index >= c->symbol_count) {
            if (!elf_ie_next_table(c, pd)) goto failed;
            if (c->done) { state->total_records = state->current_index + 1; return false; }
            continue;
        }
        symbol = c->symbol_index++;
        if (!elf_ie_read(c, c->symbols, symbol * c->stride, b, c->wide ? 24U : 16U, pd)) goto failed;
        name = elf_ie_u32(c, b);
        info = b[c->wide ? 4U : 12U];
        section = elf_ie_u16(c, b + (c->wide ? 6U : 14U));
        value = c->wide ? elf_ie_u64(c, b + 8U) : elf_ie_u32(c, b + 4U);
        size = c->wide ? elf_ie_u64(c, b + 16U) : elf_ie_u32(c, b + 8U);
        if (section == 0xffffU) {
            if (!c->xindex.size) { elf_ie_error(pd, "Missing ELF extended dynamic symbol section index"); goto failed; }
            if (!elf_ie_read(c, c->xindex, symbol * c->xindex_stride, b, 4U, pd)) goto failed;
            section = elf_ie_u32(c, b);
        }
        if (name >= c->strings.size) { elf_ie_error(pd, "ELF dynamic symbol name outside string table"); goto failed; }
#if ELF_IE_IMPORT
        if (section != 0U) continue;
#else
        if (!section || ((info >> 4U) != 1U && (info >> 4U) != 2U)) continue;
#endif
        record->name = elf_ie_string(c, c->strings, name, pd);
        if (!record->name) goto failed;
        record->native_type = info & 0xfU;
        switch (info >> 4U) {
            case 0U: record->binding = XX_SYMBOL_BINDING_LOCAL; break;
            case 1U: record->binding = XX_SYMBOL_BINDING_GLOBAL; break;
            case 2U: record->binding = XX_SYMBOL_BINDING_WEAK; break;
            default: record->binding = XX_SYMBOL_BINDING_UNKNOWN; break;
        }
        if (c->versym.size) {
            if (!elf_ie_read(c, c->versym, symbol * 2U, b, 2U, pd)) goto failed;
            version = elf_ie_u16(c, b) & 0x7fffU;
        }
        if (version > 1U) {
            const elf_ie_version *v = &c->versions[version];
            if (!v->present) { elf_ie_error(pd, "Unresolved ELF symbol version index"); goto failed; }
            record->version_name = elf_ie_string(c, v->strings, v->name, pd);
            if (!record->version_name) goto failed;
#if ELF_IE_IMPORT
            if (v->requirement) {
                record->library_name = elf_ie_string(c, v->strings, v->library, pd);
                if (!record->library_name) goto failed;
            }
#endif
        }
#if ELF_IE_IMPORT
        (void)value;
        (void)size;
        record->address = c->slots[symbol];
        if (record->address != UINT64_MAX) record->offset = elf_ie_target_offset(c, record->address, c->wide ? 8U : 4U);
#else
        record->address = value;
        record->size = size;
        /* ABS, COMMON and TLS values do not identify ordinary file VAs. */
        if (section != 0xfff1U && section != 0xfff2U && record->native_type != 6U)
            record->offset = elf_ie_target_offset(c, value, size ? size : 1U);
#endif
        if (!elf_ie_running(pd)) goto failed;
        ++state->current_index;
        state->has_record = true;
        return true;
    }
failed:
    if (pd && !pd->last_error) elf_ie_error(pd, "Malformed ELF import/export metadata");
    ELF_IE_CLEANUP(&state->current_record);
    state->failed = true;
    c->done = true;
    return false;
}

static ELF_IE_STATE *elf_ie_create(Abstractformat *format, xx_pd_struct *pd)
{
    ELF_IE_STATE *state;
    elf_ie_cursor *c;
    int64_t total, saved;
    bool ready;
    if (!format || !format->device) return NULL;
    state = (ELF_IE_STATE *)xx_mem_alloc(sizeof(*state));
    c = (elf_ie_cursor *)xx_mem_calloc(1U, sizeof(*c));
    if (!state || !c) {
        xx_mem_free(state);
        xx_mem_free(c);
        xx_pd_set_error(pd, XXFC_ERR_OUT_OF_MEMORY, "Cannot allocate ELF import/export cursor");
        return NULL;
    }
    ELF_IE_INIT(state, format);
    state->internal_state = c;
    state->free_internal = elf_ie_free;
    c->elf = (xx_elf *)format;
    saved = xx_io_tell(format->device);
    total = xx_io_total_size(format->device);
    ready = saved >= 0 && elf_ie_running(pd) && (format->base_info_handled || xx_elf_handle_base_info(format, pd)) &&
            format->is_valid && format->base_address >= 0 && total >= format->base_address;
    /* The core ELF header decoder uses scalar I/O helpers that can seek.
     * Direct provider/count calls promise the same preservation as wrappers. */
    if (saved >= 0 && xx_io_seek64(format->device, saved, 0) != 0) ready = false;
    if (!ready) {
        elf_ie_error(pd, "Invalid ELF import/export input");
        state->failed = true;
        return state;
    }
    c->available = (uint64_t)(total - format->base_address);
    c->wide = c->elf->elf_class == XX_ELF_CLASS_64;
    c->big = c->elf->data_encoding == XX_ELF_DATA_MSB;
    (void)elf_ie_next(format, state, pd);
    return state;
}

static const ELF_IE_RECORD *elf_ie_current(Abstractformat *format, ELF_IE_STATE *state)
{
    return state && state->format == format && state->has_record && !state->failed ? &state->current_record : NULL;
}

static void elf_ie_free_state(Abstractformat *format, ELF_IE_STATE *state)
{
    (void)format;
    ELF_IE_STATE_FREE(state);
}

static uint64_t elf_ie_count(Abstractformat *format, xx_pd_struct *pd)
{
    ELF_IE_STATE *state = elf_ie_create(format, pd);
    uint64_t count = 0U;
    if (!state) return 0U;
    while (state->has_record) {
        ++count;
        if (!elf_ie_next(format, state, pd)) break;
    }
    if (state->failed) count = 0U;
    ELF_IE_STATE_FREE(state);
#if ELF_IE_IMPORT
    if (format) format->number_of_imports = count;
#else
    if (format) format->number_of_exports = count;
#endif
    return count;
}

#if ELF_IE_IMPORT
const StreamImport *xx_elf_get_stream_import(void)
{
    static const StreamImport stream = {.get_number_of_imports = elf_ie_count,
                                        .create_imports_reading = elf_ie_create,
                                        .get_current_import = elf_ie_current,
                                        .import_move_to_next = elf_ie_next,
                                        .free_imports_reading = elf_ie_free_state};
    return &stream;
}
#else
const StreamExport *xx_elf_get_stream_export(void)
{
    static const StreamExport stream = {.get_number_of_exports = elf_ie_count,
                                        .create_exports_reading = elf_ie_create,
                                        .get_current_export = elf_ie_current,
                                        .export_move_to_next = elf_ie_next,
                                        .free_exports_reading = elf_ie_free_state};
    return &stream;
}
#endif

#endif /* ELF_IE_METADATA_ONLY */
