/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * xdf5ebt: directory records followed by stored or LZMA/BCJ members.
 */
#include "../../xx_archive_reader_common.h"
#include "../../xx_archive_reader_templates.h"
#include "../../xx_archive_name_policy.h"
#include "../../xx_format_io_helpers.h"
#include "../../common/xx_format_options.h"
#include "../7zip/xx_7zip_branch.h"
#include "../7zip/xx_7zip_defs.h"
#include "xxfclib/formats/archive/xdf_ebt/xx_xdf_ebt.h"
#include "xxfclib/algo/lzma/xx_lzma.h"
#include "xxfclib/algo/deflate/xx_deflate.h"
#include "xxfclib/algo/crc/xx_crc.h"
#include "xxfclib/algo/store/xx_store.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/strings/xx_string.h"
#include "xxfclib/rt/xx_rt.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define XDF_MAX_ITEMS 100000U
#define XDF_MAX_NAME 4096U
#define XDF_MAX_MEMBER (256U * 1024U * 1024U)
/* The header: "xdf5ebt\0", the length of the document code with its NUL,
 * the code, then fields that follow it: the number of members 4 bytes after
 * it, the length of a text 0x39 bytes after it and the text itself 0x3D bytes
 * after it. The directory follows the text. Codes have 11 to 14 digits. */
#define XDF_DOCUMENT_CODE_OFFSET 0x0CU
#define XDF_MAX_DOCUMENT_CODE 256U
#define XDF_COUNT_FIELD 0x04U
#define XDF_TEXT_SIZE_FIELD 0x39U
#define XDF_TEXT_FIELD 0x3DU

typedef struct xx_xdf_ebt_member_s {
    char *name, *source_name;
    int64_t header, offset;
    uint32_t header_size, packed_size, size, crc;
    uint8_t method;
    bool synthetic;
    size_t page_index, header_index;
} xx_xdf_ebt_member;
typedef struct xx_xdf_ebt_stream_s {
    xx_xdf_ebt_member *items;
    size_t count, index;
    int64_t archive_size;
} xx_xdf_ebt_stream;

static uint32_t xdf_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static bool xdf_document_code(const uint8_t *header, uint32_t size, char *code)
{
    const uint8_t *start = header + XDF_DOCUMENT_CODE_OFFSET;
    const uint8_t *end = size ? (const uint8_t *)memchr(start, 0, size) : NULL;
    size_t i, length = end ? (size_t)(end - start) : 0U;
    if (!length) return false;
    for (i = 0; i < length; ++i) if (start[i] < '0' || start[i] > '9') return false;
    memcpy(code, start, length);
    code[length] = 0;
    return true;
}
static bool xdf_read(Abstractformat *self, int64_t off, void *out, size_t size)
{
    size_t done = 0;
    if (!self || !self->device || off < 0 || xx_io_seek64(self->device, off, SEEK_SET) != 0) return false;
    while (done < size) {
        ssize_t n = xx_format_read_chunks(self->device, (uint8_t *)out + done, size - done, 65536U);
        if (n <= 0 || (size_t)n > size - done) return false;
        done += (size_t)n;
    }
    return true;
}
static void xx_xdf_ebt_stream_free(void *pointer)
{
    xx_xdf_ebt_stream *stream = (xx_xdf_ebt_stream *)pointer;
    size_t i;
    if (!stream) return;
    if (stream->items) {
        for (i = 0; i < stream->count; ++i) {
            xx_mem_free(stream->items[i].name);
            xx_mem_free(stream->items[i].source_name);
        }
    }
    xx_mem_free(stream->items);
    xx_mem_free(stream);
}

static int xdf_header_compare(const void *a, const void *b)
{
    const xx_xdf_ebt_member *const *left = (const xx_xdf_ebt_member *const *)a;
    const xx_xdf_ebt_member *const *right = (const xx_xdf_ebt_member *const *)b;
    return strcmp((*left)->name, (*right)->name);
}
static unsigned xdf_path_char(unsigned char c)
{
#ifdef _WIN32
    if (c >= 'A' && c <= 'Z') c = (unsigned char)(c + ('a' - 'A'));
#endif
    /* Sort descendants immediately after their parent, before siblings
     * such as ebt.txt, so an adjacent check also finds file/directory clashes. */
    return c == '/' ? 1U : c;
}
static int xdf_output_compare(const void *a, const void *b)
{
    const xx_xdf_ebt_member *const *left = (const xx_xdf_ebt_member *const *)a;
    const xx_xdf_ebt_member *const *right = (const xx_xdf_ebt_member *const *)b;
    const unsigned char *l = (const unsigned char *)(*left)->name, *r = (const unsigned char *)(*right)->name;
    while (*l && xdf_path_char(*l) == xdf_path_char(*r)) { ++l; ++r; }
    return (int)xdf_path_char(*l) - (int)xdf_path_char(*r);
}
static bool xdf_names_unique(xx_xdf_ebt_stream *stream, xx_xdf_ebt_member **names)
{
    size_t i;
    for (i = 0; i < stream->count; ++i) names[i] = &stream->items[i];
    qsort(names, stream->count, sizeof(*names), xdf_output_compare);
    for (i = 1; i < stream->count; ++i) {
        const unsigned char *l = (const unsigned char *)names[i - 1U]->name, *r = (const unsigned char *)names[i]->name;
        while (*l && xdf_path_char(*l) == xdf_path_char(*r)) { ++l; ++r; }
        if (!*l && (!*r || *r == '/')) return false;
    }
    return true;
}
/* EBT pages use numeric basenames. Keep at least four digits, and put the
 * book's single "1/" namespace directly below ebt/ or swf/. Other namespaces
 * retain their path so that pages from different groups remain distinct. */
static char *xdf_output_name(const char *name, bool swf)
{
    const char *base = strrchr(name, '/');
    const char *digits;
    size_t prefix, length, padding;
    char *result;
    base = base ? base + 1 : name;
    digits = base;
    while (*digits >= '0' && *digits <= '9') ++digits;
    if (digits == base || strcmp(digits, ".ebt") != 0) {
        if (swf || strcmp(base, "h.ebt") != 0) return xx_str_dup(name);
    }
    prefix = (size_t)(base - name);
    if (prefix == 2U && name[0] == '1' && name[1] == '/') prefix = 0;
    length = (size_t)(digits - base);
    padding = length && length < 4U ? 4U - length : 0U;
    result = (char *)xx_mem_alloc(4U + prefix + padding + strlen(base) + 1U);
    if (!result) return NULL;
    memcpy(result, swf ? "swf/" : "ebt/", 4U);
    if (prefix) memcpy(result + 4U, name, prefix);
    memset(result + 4U + prefix, '0', padding);
    strcpy(result + 4U + prefix + padding, base);
    if (swf) memcpy(result + strlen(result) - 3U, "swf", 3U);
    return result;
}
static xx_xdf_ebt_stream *xx_xdf_ebt_parse(Abstractformat *self, xx_pd_struct *pd)
{
    uint8_t h[XDF_DOCUMENT_CODE_OFFSET + XDF_MAX_DOCUMENT_CODE + XDF_TEXT_FIELD], record[24], method;
    char document_code[XDF_MAX_DOCUMENT_CODE + 1U];
    int64_t total, span, pos, data;
    uint32_t count, i, code_size, fields;
    xx_xdf_ebt_stream *stream = NULL;
    xx_xdf_ebt_member **headers = NULL;
    size_t header_count = 0;
    if (!self || !self->device || self->base_address < 0 || (pd && xx_pd_is_stopped(pd))) return NULL;
    total = xx_io_total_size(self->device);
    if (total < self->base_address || total - self->base_address < (int64_t)(XDF_DOCUMENT_CODE_OFFSET + XDF_TEXT_FIELD)) return NULL;
    span = total - self->base_address;
    if (!xdf_read(self, self->base_address, h, XDF_DOCUMENT_CODE_OFFSET) || memcmp(h, "xdf5ebt\0", 8) != 0) return NULL;
    code_size = xdf_u32(h + 8);
    if (code_size > XDF_MAX_DOCUMENT_CODE || span < (int64_t)(XDF_DOCUMENT_CODE_OFFSET + code_size + XDF_TEXT_FIELD)) return NULL;
    fields = XDF_DOCUMENT_CODE_OFFSET + code_size;
    if (!xdf_read(self, self->base_address + XDF_DOCUMENT_CODE_OFFSET, h + XDF_DOCUMENT_CODE_OFFSET, code_size + XDF_TEXT_FIELD)) return NULL;
    count = xdf_u32(h + fields + XDF_COUNT_FIELD);
    pos = (int64_t)fields + XDF_TEXT_FIELD + (int64_t)xdf_u32(h + fields + XDF_TEXT_SIZE_FIELD);
    if (!count || count > XDF_MAX_ITEMS || pos > span || (int64_t)count > (span - pos) / 25) return NULL;
    stream = (xx_xdf_ebt_stream *)xx_mem_alloc(sizeof(*stream));
    if (!stream) return NULL;
    xx_mem_zero(stream, sizeof(*stream));
    stream->items = (xx_xdf_ebt_member *)xx_mem_alloc((size_t)count * 2U * sizeof(*stream->items));
    if (!stream->items) goto fail;
    xx_mem_zero(stream->items, (size_t)count * 2U * sizeof(*stream->items));
    stream->count = count;
    for (i = 0; i < count; ++i) {
        xx_xdf_ebt_member *m = &stream->items[i];
        uint32_t size;
        size_t j, length;
        if ((pd && xx_pd_is_stopped(pd)) || pos > span - 24 || !xdf_read(self, self->base_address + pos, record, sizeof(record))) goto fail;
        size = xdf_u32(record);
        if (size < 26U || size > 24U + XDF_MAX_NAME || (int64_t)size > span - pos) goto fail;
        length = size - 24U;
        m->name = (char *)xx_mem_alloc(length);
        if (!m->name || !xdf_read(self, self->base_address + pos + 24, m->name, length)) goto fail;
        if (m->name[length - 1] != 0 || memchr(m->name, 0, length - 1)) goto fail;
        for (j = 0; j + 1U < length; ++j) if (m->name[j] == '\\') m->name[j] = '/';
        if (!xx_archive_name_policy_ok(m->name, XX_NAME_LEGACY_COMPONENTS)) goto fail;
        m->header = self->base_address + pos;
        m->header_size = size;
        m->packed_size = xdf_u32(record + 4);
        m->size = xdf_u32(record + 8);
        m->crc = xdf_u32(record + 12);
        if (!m->packed_size || m->packed_size > XDF_MAX_MEMBER || m->size > XDF_MAX_MEMBER) goto fail;
        pos += size;
    }
    if (pos > span - 4) goto fail;
    data = pos + 4;
    for (i = 0; i < count; ++i) {
        xx_xdf_ebt_member *m = &stream->items[i];
        if ((int64_t)m->packed_size > span - data || !xdf_read(self, self->base_address + data, &method, 1)) goto fail;
        if ((method == 0xff && m->packed_size - 1U != m->size) || (method <= 1 && m->packed_size < 6U) || (method != 0xff && method > 1)) goto fail;
        m->method = method;
        m->offset = self->base_address + data;
        data += m->packed_size;
    }
    stream->archive_size = data;
    /* Search a sorted set of header names so even many pages without a
     * matching header cannot trigger a quadratic scan. */
    headers = (xx_xdf_ebt_member **)xx_mem_alloc((size_t)count * 2U * sizeof(*headers));
    if (!headers) goto fail;
    for (i = 0; i < count; ++i) {
        const char *name = stream->items[i].name;
        const char *base = strrchr(name, '/');
        base = base ? base + 1 : name;
        if (strcmp(base, "h.ebt") == 0) headers[header_count++] = &stream->items[i];
    }
    qsort(headers, header_count, sizeof(*headers), xdf_header_compare);
    /* A page and its sibling h.ebt form one generated SWF. No page is
     * inflated during detection; a damaged page remains visible and fails
     * when it is extracted. */
    for (i = 0; i < count; ++i) {
        const char *name = stream->items[i].name;
        const char *base = strrchr(name, '/');
        const char *q;
        size_t prefix;
        char key_name[XDF_MAX_NAME + 1U], *new_name;
        xx_xdf_ebt_member key, *key_ptr = &key, **found, *m;
        base = base ? base + 1 : name;
        prefix = (size_t)(base - name);
        q = base;
        while (*q >= '0' && *q <= '9') ++q;
        if (q == base || strcmp(q, ".ebt") != 0 || prefix + 6U > sizeof(key_name)) continue;
        memcpy(key_name, name, prefix);
        memcpy(key_name + prefix, "h.ebt", 6U);
        key.name = key_name;
        found = (xx_xdf_ebt_member **)bsearch(&key_ptr, headers, header_count, sizeof(*headers), xdf_header_compare);
        if (!found) continue;
        new_name = xdf_output_name(name, true);
        if (!new_name) goto fail;
        m = &stream->items[stream->count++];
        m->name = new_name;
        m->synthetic = true;
        m->page_index = i;
        m->header_index = (size_t)(*found - stream->items);
    }
    /* Resolve header/page associations against the original archive names
     * before changing the paths exposed to list and extraction callers. */
    for (i = 0; i < count; ++i) {
        char *new_name = xdf_output_name(stream->items[i].name, false);
        if (!new_name) goto fail;
        stream->items[i].source_name = stream->items[i].name;
        stream->items[i].name = new_name;
    }
    /* Padding must not merge distinct archive entries such as 1.ebt and
     * 0001.ebt. Ambiguous books retain their original paths instead. */
    if (!xdf_names_unique(stream, headers)) {
        for (i = 0; i < count; ++i) {
            xx_mem_free(stream->items[i].name);
            stream->items[i].name = stream->items[i].source_name;
            stream->items[i].source_name = NULL;
        }
        for (i = count; i < stream->count; ++i) {
            xx_xdf_ebt_member *m = &stream->items[i];
            char *new_name = xx_str_concat3("swf/", stream->items[m->page_index].name, "");
            if (!new_name) goto fail;
            memcpy(new_name + strlen(new_name) - 3U, "swf", 3U);
            xx_mem_free(m->name);
            m->name = new_name;
        }
        if (!xdf_names_unique(stream, headers)) goto fail;
    }
    for (i = 0; i < count; ++i) {
        xx_mem_free(stream->items[i].source_name);
        stream->items[i].source_name = NULL;
    }
    /* The decimal document code is an ASCII string, not an integer: retain
     * leading zeroes. Apply it after resolving name collisions so every file,
     * including XML and any original-path fallback, stays inside this book. */
    if (xdf_document_code(h, code_size, document_code)) {
        for (i = 0; i < stream->count; ++i) {
            char *new_name = xx_str_concat3(document_code, "/", stream->items[i].name);
            if (!new_name) goto fail;
            xx_mem_free(stream->items[i].name);
            stream->items[i].name = new_name;
        }
    }
    xx_mem_free(headers);
    return stream;
fail:
    xx_mem_free(headers);
    xx_xdf_ebt_stream_free(stream);
    return NULL;
}

static void xx_xdf_ebt_vtable_destroy(Abstractformat *self);
void xx_xdf_ebt_init(xx_xdf_ebt *archive, xx_io_device *device, int64_t base_address)
XX_ARCHIVE_INIT_BODY(archive, device, base_address, XX_ENDIAN_LITTLE, XX_FILE_TYPE_XDF_EBT,
    "application/x-xdf-ebt", "xdf", xx_xdf_ebt, archive->format.destroy = xx_xdf_ebt_vtable_destroy;)
xx_xdf_ebt *xx_xdf_ebt_create(xx_io_device *device, int64_t base_address)
XX_ARCHIVE_CREATE_EARLY_BODY(xx_xdf_ebt, archive, xx_xdf_ebt_init, device, base_address)
void xx_xdf_ebt_destroy(xx_xdf_ebt *archive) XX_ARCHIVE_DESTROY_BODY(archive)
void xx_xdf_ebt_free(xx_xdf_ebt *archive) XX_ARCHIVE_FREE_BODY(archive, xx_xdf_ebt_destroy)
static void xx_xdf_ebt_vtable_destroy(Abstractformat *self) { xx_xdf_ebt_destroy((xx_xdf_ebt *)self); }
bool xx_xdf_ebt_check_is_valid(Abstractformat *self, xx_pd_struct *pd)
{ XX_ARCHIVE_VALID_BODY(xx_xdf_ebt_stream, xx_xdf_ebt_parse, xx_xdf_ebt_stream_free) }
bool xx_xdf_ebt_handle_base_info(Abstractformat *self, xx_pd_struct *pd)
XX_ARCHIVE_HANDLE_BASE_BODY(xx_xdf_ebt, xx_xdf_ebt_stream, xx_xdf_ebt_parse, xx_xdf_ebt_stream_free)
int64_t xx_xdf_ebt_get_format_size(Abstractformat *self, xx_pd_struct *pd) { return xx_archive_size_cached(self, pd, 0, true); }
uint64_t xx_xdf_ebt_get_number_of_archive_records(Abstractformat *self, xx_pd_struct *pd)
{ XX_ARCHIVE_COUNT_CACHED_BODY(self, pd, ((xx_xdf_ebt *)self)->number_of_records, true) }
static bool xx_xdf_ebt_set_record(xx_archive_record *record, const xx_xdf_ebt_member *m)
{
    xx_archive_record_cleanup(record);
    xx_archive_record_init(record);
    if (m->synthetic) {
        return xx_archive_record_set_original_name(record, m->name) &&
            xx_archive_record_set_meta_bool(record, XX_META_ID_IS_FOLDER, false) &&
            xx_archive_record_set_meta_bool(record, XX_META_ID_IS_ENCRYPTED, false);
    }
    record->header_offset = m->header;
    record->header_size = m->header_size;
    record->data_offset = m->offset;
    record->compressed_size = m->packed_size;
    return xx_archive_record_set_original_name(record, m->name) &&
        xx_archive_record_set_meta_u64(record, XX_META_ID_COMPRESSED_SIZE, m->packed_size) &&
        xx_archive_record_set_meta_u64(record, XX_META_ID_UNCOMPRESSED_SIZE, m->size) &&
        xx_archive_record_set_meta_u64(record, XX_META_ID_CRC32, m->crc) &&
        xx_archive_record_set_meta_bool(record, XX_META_ID_IS_FOLDER, false) &&
        xx_archive_record_set_meta_bool(record, XX_META_ID_IS_ENCRYPTED, false);
}
xx_archive_record_state *xx_xdf_ebt_create_archive_records_reading(Abstractformat *self, const xx_list_s *options, xx_pd_struct *pd)
{ XX_ARCHIVE_RECORDS_CREATE_BODY(xx_xdf_ebt_stream, xx_xdf_ebt_parse, xx_xdf_ebt_stream_free, xx_xdf_ebt_set_record) }
const xx_archive_record *xx_xdf_ebt_get_current_archive_record(Abstractformat *self, xx_archive_record_state *state)
{ return self && state && state->format == self && state->has_record ? &state->current_record : NULL; }
bool xx_xdf_ebt_archive_record_move_to_next(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{ XX_ARCHIVE_RECORDS_NEXT_BODY(xx_xdf_ebt_stream, xx_xdf_ebt_set_record) }
void xx_xdf_ebt_free_archive_records_reading(Abstractformat *self, xx_archive_record_state *state)
{ (void)self; xx_archive_record_state_free(state); }

/* Decode one archive member and verify the checksum stored in its directory. */
static bool xdf_member_plain(Abstractformat *self, const xx_xdf_ebt_member *m, xx_pd_struct *pd, uint8_t **out)
{
    uint8_t *plain, props[5];
    size_t written = 0;
    plain = (uint8_t *)xx_mem_alloc(m->size ? m->size : 1U);
    if (!plain) return false;
    if (m->method == 0xff) {
        if (!xdf_read(self, m->offset + 1, plain, m->size)) goto fail;
    } else {
        xx_7zip_branch_state filter;
        if (!xdf_read(self, m->offset + 1, props, sizeof(props)) ||
            !xx_lzma_unpack_device_to_memory(self->device, m->offset + 6, m->packed_size - 6, props, sizeof(props), m->size, plain, m->size, &written, pd) || written != m->size) goto fail;
        /* This is the LZMA86 filter flag, not a compression method id.
         * Each member resets the x86 BCJ state and starts at address zero.
         * The directory CRC describes the bytes after reversing the filter. */
        if (m->method == 1 && (!xx_7zip_branch_state_init(&filter, XX_7ZIP_METHOD_BCJ, NULL, 0) ||
            xx_7zip_branch_process(&filter, plain, m->size, true) != m->size)) goto fail;
    }
    if (xx_crc32(XX_CRC_TYPE_CRC32, plain, m->size) != m->crc) goto fail;
    *out = plain;
    return true;
fail:
    xx_mem_free(plain);
    return false;
}

/* EBT fragments carry a complete zlib stream after a 32/40 byte prefix.
 * Their inflated size is not recorded, so grow only when the decoder reports
 * an output limit, and enforce a bounded allocation. */
static bool xdf_inflate(const uint8_t *input, size_t input_size, uint8_t **out, size_t *out_size)
{
    size_t capacity = 4096U;
    if (!xx_zlib_stream_header_is_valid(input, input_size)) return false;
    for (;;) {
        uint8_t *buffer = (uint8_t *)xx_mem_alloc(capacity);
        size_t written = 0;
        xx_deflate_decode_status status = XX_DEFLATE_DECODE_BAD_DATA;
        if (!buffer) return false;
        if (xx_zlib_stream_decode_memory_ex(input, input_size, buffer, capacity, &written, &status)) {
            if (!xx_zlib_stream_trailer_matches(input, input_size, buffer, written)) { xx_mem_free(buffer); return false; }
            *out = buffer;
            *out_size = written;
            return true;
        }
        xx_mem_free(buffer);
        if (status != XX_DEFLATE_DECODE_LIMIT || capacity >= XDF_MAX_MEMBER) return false;
        capacity *= 2U;
    }
}
static bool xdf_make_swf(Abstractformat *self, xx_xdf_ebt_stream *stream, const xx_xdf_ebt_member *m,
                         xx_pd_struct *pd, uint8_t **out, size_t *out_size)
{
    xx_xdf_ebt_member *head = &stream->items[m->header_index], *page = &stream->items[m->page_index];
    uint8_t *hraw = NULL, *praw = NULL, *h = NULL, *p = NULL, *swf = NULL;
    size_t hs = 0, ps = 0, total;
    bool ok = false;
    if (head->size < 46U || page->size < 38U || !xdf_member_plain(self, head, pd, &hraw) || !xdf_member_plain(self, page, pd, &praw) ||
        memcmp(hraw, "YBD", 3) != 0 || !xdf_inflate(hraw + 40, head->size - 40U, &h, &hs) ||
        !xdf_inflate(praw + 32, page->size - 32U, &p, &ps)) goto done;
    if (hs < 8U || memcmp(h, "FWS", 3) != 0 || hs > XDF_MAX_MEMBER || ps > XDF_MAX_MEMBER - hs || hs + ps > XDF_MAX_MEMBER - 4U) goto done;
    total = hs + ps + 4U;
    swf = (uint8_t *)xx_mem_alloc(total);
    if (!swf) goto done;
    memcpy(swf, h, hs);
    memcpy(swf + hs, p, ps);
    swf[hs + ps] = 0x40; swf[hs + ps + 1U] = 0; swf[hs + ps + 2U] = 0; swf[hs + ps + 3U] = 0;
    swf[4] = (uint8_t)total; swf[5] = (uint8_t)(total >> 8); swf[6] = (uint8_t)(total >> 16); swf[7] = (uint8_t)(total >> 24);
    *out = swf; *out_size = total; swf = NULL; ok = true;
done:
    xx_mem_free(hraw); xx_mem_free(praw); xx_mem_free(h); xx_mem_free(p); xx_mem_free(swf);
    return ok;
}

bool xx_xdf_ebt_unpack_current_archive_record(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    xx_xdf_ebt_stream *stream;
    xx_xdf_ebt_member *m;
    const xx_var *path_option;
    const char *base;
    char *converted = NULL, *target = NULL;
    uint8_t *plain = NULL;
    size_t done = 0, size = 0;
    bool result = false, created = false;
    xx_io_device *output = NULL;
    if (!self || !state || state->format != self || !state->has_record || (pd && xx_pd_is_stopped(pd))) return false;
    stream = (xx_xdf_ebt_stream *)state->internal_state;
    if (!stream || stream->index >= stream->count) return false;
    m = &stream->items[stream->index];
    if (m->synthetic) {
        if (!xdf_make_swf(self, stream, m, pd, &plain, &size)) goto done;
    } else {
        if (!xdf_member_plain(self, m, pd, &plain)) goto done;
        size = m->size;
    }
    path_option = xx_format_find_option(&state->options, XX_META_ID_OPT_UNPACK_PATH);
    if (!path_option) { result = true; goto done; }
    if (path_option->type == XX_VAR_TYPE_STRING || path_option->type == XX_VAR_TYPE_STRING_VIEW) base = xx_var_get_str(path_option);
    else if (path_option->type == XX_VAR_TYPE_WSTRING || path_option->type == XX_VAR_TYPE_WSTRING_VIEW) { converted = xx_str_unicode_to_utf8(xx_var_get_wstr(path_option)); base = converted; }
    else goto done;
    if (!base || !xx_archive_name_policy_ok(m->name, XX_NAME_LEGACY_COMPONENTS)) goto done;
    target = xx_str_concat3(base, "/", m->name);
    if (!target || !xx_store_create_dirs_a(target, false)) goto done;
    output = xx_io_file_open(target, "wb");
    if (!output) goto done;
    created = true;
    while (done < size) {
        ssize_t sent;
        if (pd && xx_pd_is_stopped(pd)) goto done;
        sent = xx_format_write_chunks(output, plain + done, size - done, 65536U);
        if (sent <= 0 || (size_t)sent > size - done) goto done;
        done += (size_t)sent;
    }
    result = true;
done:
    if (output && xx_io_close(output) != 0) result = false;
    if (!result && created) xx_rt_remove(target);
    xx_str_free(target); xx_str_free(converted); xx_mem_free(plain);
    return result;
}
