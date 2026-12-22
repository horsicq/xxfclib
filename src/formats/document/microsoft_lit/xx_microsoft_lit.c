/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT. Native in-process reader: container, sealing (DRM 0/1/3), LZX, OEB conversion. */
#include "xxfclib/formats/document/microsoft_lit/xx_microsoft_lit.h"
#include "../../ue2_indexed.h"
#include "xxfclib/data/xx_data.h"
#include "xxfclib/algo/lzx/xx_lzx.h"
#define LIT_TYPE XX_FILE_TYPE_MICROSOFT_LIT
#define LIT_MAX_BLOB (64U * 1024U * 1024U)
#define LIT_DEFAULT_MEMORY (UINT64_C(256) * 1024 * 1024)
#include "xx_microsoft_lit_crypt.inc"
#include "xx_microsoft_lit_tables.inc"
#include "xx_microsoft_lit_fold.inc"
#include "xx_microsoft_lit_book.inc"
#include "xx_microsoft_lit_explode.inc"

static bool lit_valid(Abstractformat *f, xx_pd_struct *pd)
{
    uint8_t h[40], table[80];
    uint32_t header, secondary, i;
    uint64_t start, total;
    int64_t size = f && f->device ? xx_io_total_size(f->device) : -1;
    if (pd && xx_pd_is_stopped(pd)) return false;
    if (!f || f->base_address < 0 || !ue2_read(f, f->base_address, h, 40) || xx_rt_memcmp(h, "ITOLITLS", 8) || xx_data_get_u32(h + 8, 4, 0, false) != 1 ||
        xx_data_get_u32(h + 16, 4, 0, false) != 5)
        return false;
    header = xx_data_get_u32(h + 12, 4, 0, false);
    secondary = xx_data_get_u32(h + 20, 4, 0, false);
    if (header < 40 || header > 65536 || secondary < 232 || secondary > 65536 || !ue2_range(size, f->base_address + (int64_t)header, 80 + (int64_t)secondary))
        return false;
    if (!ue2_read(f, f->base_address + header, table, 80)) return false;
    start = (uint64_t)header + 80 + secondary;
    total = (uint64_t)(size - f->base_address);
    for (i = 0; i < 5; ++i) {
        uint64_t at = xx_data_get_u64(table + i * 16, 8, 0, false), n = xx_data_get_u64(table + i * 16 + 8, 8, 0, false);
        if (at < start || at > total || n > total - at || at > UINT32_MAX || n > UINT32_MAX) return false;
        if ((i == 0 && n != 24) || ((i == 1 || i == 2) && n < 32) || ((i == 3 || i == 4) && n != 16)) return false;
    }
    return true;
}
static bool lit_info(Abstractformat *f, xx_pd_struct *pd)
{
    if (!lit_valid(f, pd)) {
        return false;
    }
    f->format_size = xx_io_total_size(f->device) - f->base_address;
    f->is_valid = true;
    f->base_info_handled = true;
    return true;
}
static const xx_archive_record *lit_current(Abstractformat *f, xx_archive_record_state *state)
{
    const xx_archive_record *r = ue2_current(f, state);
    if (r && !xx_archive_record_set_meta_bool(&state->current_record, XX_META_ID_IS_ENCRYPTED, ((xx_microsoft_lit *)f)->drm_level != 0)) return NULL;
    return r;
}
static uint64_t lit_memory_option(const xx_list_s *options)
{
    size_t i;
    uint64_t limit = LIT_DEFAULT_MEMORY;
    for (i = 0; options && i < options->count; ++i) {
        const xx_meta *m = (const xx_meta *)xx_list_at((const xx_list_t *)options, i);
        if (m && m->meta_id == XX_META_ID_OPT_MEMORY_LIMIT) limit = xx_var_get_u64(&m->var);
    }
    return limit > LIT_DEFAULT_MEMORY ? LIT_DEFAULT_MEMORY : limit;
}
/* Name of the package member: the book's file name with .opf for .lit, as the reference converter names it. */
static void lit_package_name(Abstractformat *f, char *out, size_t capacity)
{
    const char *path = f->device ? xx_io_source_path(f->device) : NULL, *base = path;
    char norm[LIT_MAX_NAME + 1U];
    size_t n = 0, norm_len = 0, parent = 0;
    for (; path && *path; ++path)
        if (*path == '/' || *path == '\\') base = path + 1;
    if (base) n = xx_rt_strlen(base);
    if (n >= 4U && base[n - 4U] == '.' && xx_rt_ascii_tolower((unsigned char)base[n - 3U]) == 'l' && xx_rt_ascii_tolower((unsigned char)base[n - 2U]) == 'i' &&
        xx_rt_ascii_tolower((unsigned char)base[n - 1U]) == 't')
        n -= 4U;
    if (n && n + 5U <= capacity && n + 4U <= 255U) {
        xx_rt_memcpy(out, base, n);
        xx_rt_memcpy(out + n, ".opf", 5);
        /* only a name that can be extracted as it is */
        if (lit_fs_normalize(out, n + 4U, norm, &norm_len, &parent) && norm_len == n + 4U && !parent && ue2_read_name(out)) return;
    }
    xx_rt_memcpy(out, "book.opf", 9);
}
static bool lit_decode(Abstractformat *f, uint64_t limit, xx_pd_struct *pd)
{
    xx_microsoft_lit *a = (xx_microsoft_lit *)f;
    lit_book *book = NULL;
    ue2_index *index = NULL;
    uint8_t *input = NULL;
    char package[260];
    uint64_t size;
    size_t i;
    bool ok = false;
    /* A decoded book is never thrown away: record states may point into its index. decode_memory_limit is what
       that decode needed at its peak; a caller with a smaller limit is refused, as a new decode under that limit
       would be. */
    if (a->index) {
        if (a->decode_memory_limit > limit) {
            xx_pd_set_error(pd, 1, "LIT input or decoder exceeds archive memory limit");
            return false;
        }
        return !(pd && xx_pd_is_stopped(pd));
    }
    if (!f->base_info_handled && !xx_format_handle_base_info(f, pd)) return false;
    size = (uint64_t)f->format_size;
    if (size > LIT_MAX_BLOB || size > limit || sizeof(*book) > limit - size) {
        xx_pd_set_error(pd, 1, "LIT input or decoder exceeds archive memory limit");
        return false;
    }
    input = (uint8_t *)xx_mem_alloc((size_t)size ? (size_t)size : 1U);
    book = (lit_book *)xx_mem_calloc(1, sizeof(*book));
    index = (ue2_index *)xx_mem_calloc(1, sizeof(*index));
    if (!input || !book || !index || !ue2_read(f, f->base_address, input, (size_t)size)) goto done;
    lit_package_name(f, package, sizeof(package));
    if (!lit_book_convert(book, input, (size_t)size, package, limit, size + sizeof(*book), pd)) goto done;
    for (i = 0; i < book->member_count; ++i) {
        const lit_member *m = &book->members[i];
        if (!ue2_read_name(m->name) || !ue2_add(index, m->name, (int64_t)m->at, (int64_t)m->size, m->failed ? 1U : 0U)) goto done;
    }
    index->size = f->format_size;
    a->index = index;
    index = NULL;
    a->decoded = book->out;
    a->decoded_size = book->out_size;
    book->out = NULL;
    a->drm_level = book->drm_level;
    a->decode_memory_limit = book->peak;
    f->number_of_archive_records = book->member_count;
    ok = true;
done:
    if (!ok && (!pd || !xx_pd_is_stopped(pd))) xx_pd_set_error(pd, 1, book && book->error ? book->error : "LIT book is damaged, unsupported or exceeds archive memory limit");
    if (book) lit_book_free(book);
    xx_mem_free(book);
    ue2_index_free(index);
    xx_mem_free(input);
    return ok;
}
static uint64_t lit_count(Abstractformat *f, xx_pd_struct *pd)
{
    return ((xx_microsoft_lit *)f)->index || lit_decode(f, LIT_DEFAULT_MEMORY, pd) ? f->number_of_archive_records : 0;
}
static xx_archive_record_state *lit_records(Abstractformat *f, const xx_list_s *options, xx_pd_struct *pd)
{
    return lit_decode(f, lit_memory_option(options), pd) ? ue2_records(f, options, pd) : NULL;
}
static bool lit_unpack(Abstractformat *f, xx_archive_record_state *state, xx_pd_struct *pd)
{
    xx_microsoft_lit *a = (xx_microsoft_lit *)f;
    const xx_archive_record *r = ue2_current(f, state);
    xx_io_device *memory;
    const xx_var *option = NULL;
    const char *base = NULL;
    char *owned = NULL, *path = NULL;
    bool result = false;
    size_t i;
    int level;
    if (!r || !a->decoded || (pd && xx_pd_is_stopped(pd)) || !ue2_range((int64_t)a->decoded_size, r->data_offset, r->compressed_size)) return false;
    {
        const ue2_state *cursor = (const ue2_state *)state->internal_state;
        if (cursor && cursor->cursor < cursor->index->count && cursor->index->members[cursor->cursor].tag) {
            xx_pd_set_error(pd, 1, "LIT member is damaged");
            return false;
        }
    }
    for (i = 0; i < state->options.count; ++i) {
        const xx_meta *m = (const xx_meta *)xx_list_at((const xx_list_t *)&state->options, i);
        if (m && m->meta_id == XX_META_ID_OPT_UNPACK_PATH) {
            option = &m->var;
            break;
        }
    }
    if (!option) {
        int64_t n = 0;
        level = xx_pd_enter_level(pd, (uint64_t)r->compressed_size, "Testing Microsoft Reader member");
        while (n < r->compressed_size) {
            if (pd && xx_pd_is_stopped(pd)) break;
            n += r->compressed_size - n > 65536 ? 65536 : r->compressed_size - n;
            xx_pd_set_current(pd, level, (uint64_t)n);
        }
        xx_pd_leave_level(pd, level);
        return !(pd && xx_pd_is_stopped(pd));
    }
    if (option->type == XX_VAR_TYPE_STRING || option->type == XX_VAR_TYPE_STRING_VIEW) base = xx_var_get_str(option);
    else if (option->type == XX_VAR_TYPE_WSTRING || option->type == XX_VAR_TYPE_WSTRING_VIEW) {
        owned = xx_str_unicode_to_utf8(xx_var_get_wstr(option));
        base = owned;
    }
    if (base && ue2_safe_name(xx_archive_record_get_original_name(r))) path = xx_str_concat3(base, "/", xx_archive_record_get_original_name(r));
    memory = xx_io_mem_open_ro(a->decoded, a->decoded_size);
    if (path && memory && xx_store_create_dirs_a(path, false)) result = xx_store_unpack_device_to_file(memory, r->data_offset, r->compressed_size, path, pd);
    if (memory) {
        xx_io_close(memory);
    }
    xx_str_free(path);
    xx_str_free(owned);
    return result;
}
static void lit_destroy(Abstractformat *f)
{
    xx_microsoft_lit *a = (xx_microsoft_lit *)f;
    ue2_destroy_format(f);
    xx_mem_free(a->decoded);
    a->decoded = NULL;
    a->decoded_size = 0;
    a->decode_memory_limit = 0;
}
void xx_microsoft_lit_init(xx_microsoft_lit *a, xx_io_device *device, int64_t base)
{
    if (!a) {
        return;
    }
    xx_mem_zero(a, sizeof(*a));
    ue2_init_format(&a->format, device, base, LIT_TYPE, "lit", "application/x-ms-reader");
    a->format.check_is_valid = lit_valid;
    a->format.handle_base_info = lit_info;
    a->format.get_number_of_archive_records = lit_count;
    a->format.get_current_archive_record = lit_current;
    a->format.create_archive_records_reading = lit_records;
    a->format.unpack_current_archive_record = lit_unpack;
    a->format.destroy = lit_destroy;
}
xx_microsoft_lit *xx_microsoft_lit_create(xx_io_device *device, int64_t base)
{
    xx_microsoft_lit *a = xx_mem_alloc(sizeof(*a));
    if (a) xx_microsoft_lit_init(a, device, base);
    return a;
}
void xx_microsoft_lit_destroy(xx_microsoft_lit *a)
{
    if (a) lit_destroy(&a->format);
}
void xx_microsoft_lit_free(xx_microsoft_lit *a)
{
    if (a) {
        xx_microsoft_lit_destroy(a);
        xx_mem_free(a);
    }
}
