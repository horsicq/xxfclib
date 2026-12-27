/* SPDX-License-Identifier: MIT
 * RAR3 custom filters. A program can outlive a reset of the program table:
 * pending filters own references until the raw LZ history has been saved. */
#define XX_RAR29_VM_STORAGE_LIMIT (32u * 1024u * 1024u)
#define XX_RAR29_VM_MEMORY_SIZE 0x40000u
#define XX_RAR29_VM_GLOBAL_BYTES 0x2000u
#define XX_RAR29_VM_FIXED_BYTES 64u
/* What it costs to clear the memory for a run, counted in instructions */
#define XX_RAR29_VM_RUN_COST 4096u

struct xx_rar29_vm_program {
    size_t refs, charge;
    xx_vm_insn *code;
    size_t count;
    uint8_t *static_data;
    size_t static_size, saved_size;
    uint8_t saved[XX_RAR29_VM_GLOBAL_BYTES - XX_RAR29_VM_FIXED_BYTES];
};

static void xx_rar29_vm_release(xx_rarx29_state *state, xx_rar29_vm_program *p)
{
    if (!p || --p->refs) return;
    state->vm_storage -= p->charge;
    xx_rarx_clear_free(p->code, p->count * sizeof(*p->code));
    xx_rarx_clear_free(p->static_data, p->static_size);
    xx_rarx_clear_free(p, sizeof(*p));
}

static void xx_rar29_clear_programs(xx_rarx29_state *state)
{
    while (state->program_count)
        xx_rar29_vm_release(state, state->programs[--state->program_count].vm);
}

static xx_rarx_status_t xx_rar29_vm_create(xx_rarx29_state *state, const uint8_t *bytes, size_t size, xx_rar29_vm_program **out)
{
    /* No instruction is shorter than four bits. Include the implicit RET. */
    size_t charge = sizeof(xx_rar29_vm_program) + size + (2u * size + 1u) * sizeof(xx_vm_insn);
    xx_rar29_vm_program *p;
    xx_rarx_status_t status;
    if (charge > XX_RAR29_VM_STORAGE_LIMIT - state->vm_storage) return XX_RARX_STATUS_LIMIT;
    p = (xx_rar29_vm_program *)xx_mem_alloc(sizeof(*p));
    if (!p) return XX_RARX_STATUS_NO_MEMORY;
    xx_mem_zero(p, sizeof(*p));
    status = xx_rar29_vm_parse(bytes, size, &p->code, &p->count, &p->static_data, &p->static_size);
    if (status != XX_RARX_STATUS_OK) {
        xx_mem_free(p);
        return status;
    }
    p->refs = 1;
    p->charge = charge;
    state->vm_storage += charge;
    *out = p;
    return XX_RARX_STATUS_OK;
}

static xx_rarx_status_t xx_rar29_vm_filter(xx_rarx29_state *state, const xx_rar29_filter *filter, uint8_t *data, uint64_t *budget, xx_pd_struct *progress)
{
    xx_rar29_vm_program *p = filter->vm;
    uint32_t r[8];
    size_t i, offset, length, saved, globals = filter->globals_size;
    uint8_t *mem, *g;
    xx_rarx_status_t status;
    if (progress && xx_pd_is_stopped(progress)) return XX_RARX_STATUS_CANCELLED;
    if (globals < p->saved_size) globals = p->saved_size;
    if (p->static_size > sizeof(p->saved) - globals || *budget < XX_RAR29_VM_RUN_COST) return XX_RARX_STATUS_LIMIT;
    *budget -= XX_RAR29_VM_RUN_COST;
    if (!state->vm_memory) state->vm_memory = (uint8_t *)xx_mem_alloc(XX_RAR29_VM_MEMORY_SIZE);
    mem = state->vm_memory;
    if (!mem) return XX_RARX_STATUS_NO_MEMORY;
    xx_rt_memset(mem, 0, XX_RAR29_VM_MEMORY_SIZE);
    xx_rt_memcpy(mem, data, filter->length);
    xx_rt_memcpy(r, filter->registers, sizeof(filter->registers));
    r[6] = (uint32_t)filter->start;
    r[7] = XX_RAR29_VM_MEMORY_SIZE;
    g = mem + XX_RAR29_VM_WORK_SIZE;
    for (i = 0; i < 7; ++i) xx_data_set_u32(g, 64, 4*i, r[i], false);
    xx_data_set_u32(g, 64, 0x1c, (uint32_t)filter->length, false);
    xx_data_set_u32(g, 64, 0x24, r[6], false);
    xx_data_set_u32(g, 64, 0x28, (uint32_t)((uint64_t)filter->start >> 32), false);
    xx_data_set_u32(g, 64, 0x2c, r[5], false);
    if (filter->globals_size) xx_rt_memcpy(g + 64, filter->globals, filter->globals_size);
    if (p->saved_size) xx_rt_memcpy(g + 64, p->saved, p->saved_size);
    if (p->static_size) xx_rt_memcpy(g + 64 + globals, p->static_data, p->static_size);
    status = xx_rar29_vm_run(p->code, p->count, mem, r, budget, progress);
    if (status == XX_RARX_STATUS_OK) {
        offset = xx_data_get_u32(g, 64, 0x20, false);
        length = xx_data_get_u32(g, 64, 0x1c, false);
        saved = xx_data_get_u32(g, 64, 0x30, false);
        if (offset > XX_RAR29_VM_MEMORY_SIZE || length > XX_RAR29_VM_MEMORY_SIZE - offset || saved > sizeof(p->saved))
            status = XX_RARX_STATUS_CORRUPT;
        else if (length != filter->length)
            status = XX_RARX_STATUS_UNSUPPORTED_FILTER;
        else {
            xx_rt_memcpy(data, mem + offset, length);
            if (saved) xx_rt_memcpy(p->saved, g + 64, saved);
            p->saved_size = saved;
        }
    }
    return status;
}
