#include "../../xx_archive_reader_common.h"
#include "../../xx_archive_unpack_helpers.h"
#include "../../xx_archive_reader_templates.h"
#include "../../xx_archive_record_helpers.h"
#include "../../xx_archive_name_policy.h"
/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * Half-Life WAD3 reader. Layout reference: https://github.com/ValveSoftware/halflife/blob/master/utils/common/wadlib.h
 * Parsing and extraction are independently implemented with bounded I/O.
 */

#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/formats/game/halflife_wad3/xx_halflife_wad3.h"
#include "../../common/xx_format_options.h"
#include "xxfclib/algo/store/xx_store.h"
#include "xxfclib/algo/crc/xx_crc.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/strings/xx_string.h"
#include <stdio.h>
#include "xxfclib/data/xx_data.h"

#define XX_halflife_wad3_MAX_MEMBERS 1000000U
typedef struct xx_halflife_wad3_member_s {
    char *name;
    int64_t header_offset, header_size, data_offset;
    int64_t compressed_size, uncompressed_size;
    uint32_t method;
    uint64_t timestamp;
    bool is_folder;
    int64_t preload_offset;
    uint32_t preload_size, crc32;
    bool has_crc, unavailable;
    xx_io_device *data_device;
} xx_halflife_wad3_member;
typedef struct xx_halflife_wad3_stream_s {
    xx_halflife_wad3_member *items;
    size_t count, capacity, index;
    int64_t archive_size;
    uint64_t unavailable_members, unsupported_members;
} xx_halflife_wad3_stream;
static void xx_halflife_wad3_vtable_destroy(Abstractformat *self);

static bool xx_halflife_wad3_range_within(int64_t span, int64_t offset, int64_t size)
{
    return offset >= 0 && size >= 0 && offset <= span && size <= span - offset;
}
static bool xx_halflife_wad3_read_from(xx_io_device *dev, int64_t offset, uint8_t *out, size_t size)
{
    size_t done = 0;
    if (!dev || offset < 0 || xx_io_seek64(dev, offset, SEEK_SET) != 0) return false;
    while (done < size) {
        ssize_t received = xx_io_read(dev, out + done, size - done);
        if (received <= 0 || (size_t)received > size - done) return false;
        done += (size_t)received;
    }
    return true;
}
static bool xx_halflife_wad3_read_at(Abstractformat *self, int64_t offset, uint8_t *out, size_t size)
{
    return self && xx_halflife_wad3_read_from(self->device, offset, out, size);
}
static bool xx_halflife_wad3_read_rel(Abstractformat *self, int64_t span, int64_t offset, uint8_t *out, size_t size)
{
    return size <= (size_t)INT64_MAX && xx_halflife_wad3_range_within(span, offset, (int64_t)size) &&
           xx_halflife_wad3_read_at(self, self->base_address + offset, out, size);
}
static bool xx_halflife_wad3_path_safe(const char *name)
{
    return xx_archive_name_policy_ok(name, XX_NAME_LEGACY_WINDOWS_STEM);
}
static void xx_halflife_wad3_stream_free(void *pointer)
{
    xx_halflife_wad3_stream *s = (xx_halflife_wad3_stream *)pointer;
    size_t i;
    if (!s) return;
    for (i = 0; i < s->count; ++i) xx_str_free(s->items[i].name);
    xx_mem_free(s->items);
    xx_mem_free(s);
}
static bool xx_halflife_wad3_names_equal(const char *a, const char *b)
{
    while (*a && *b) {
        unsigned char ca = (unsigned char)*a++, cb = (unsigned char)*b++;
        if (ca >= 'A' && ca <= 'Z') ca = (unsigned char)(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z') cb = (unsigned char)(cb - 'A' + 'a');
        if (ca != cb) return false;
    }
    return *a == *b;
}
/* Duplicate lump names are legal: preserve every record under a unique name. */
static bool xx_halflife_wad3_add(xx_halflife_wad3_stream *s, xx_halflife_wad3_member *m)
{
    size_t i;
    char *original = m->name;
    unsigned suffix = 1U;
    if (s->count >= XX_halflife_wad3_MAX_MEMBERS || !original) return false;
    for (;;) {
        bool found = false;
        for (i = 0; i < s->count; ++i)
            if (xx_halflife_wad3_names_equal(s->items[i].name, m->name)) {
                found = true;
                break;
            }
        if (!found) break;
        {
            char tail[32];
            char *replacement;
            xx_rt_snprintf(tail, sizeof(tail), "__%u", ++suffix);
            replacement = xx_str_concat(original, tail);
            if (!replacement) {
                if (m->name != original) xx_str_free(m->name);
                m->name = original;
                return false;
            }
            if (m->name != original) xx_str_free(m->name);
            m->name = replacement;
        }
    }
    if (s->count == s->capacity) {
        size_t cap = s->capacity ? s->capacity * 2U : 16U;
        xx_halflife_wad3_member *grown;
        if (cap > XX_halflife_wad3_MAX_MEMBERS) cap = XX_halflife_wad3_MAX_MEMBERS;
        grown = (xx_halflife_wad3_member *)xx_mem_realloc(s->items, cap * sizeof(*grown));
        if (!grown) {
            if (m->name != original) xx_str_free(m->name);
            m->name = original;
            return false;
        }
        s->items = grown;
        s->capacity = cap;
    }
    if (m->name != original) xx_str_free(original);
    s->items[s->count++] = *m;
    return true;
}
static bool xx_halflife_wad3_add_member(Abstractformat *self, xx_halflife_wad3_stream *s, const char *name, int64_t h, int64_t hs, int64_t off, int64_t size, bool folder)
{
    xx_halflife_wad3_member m;
    size_t i;
    xx_mem_zero(&m, sizeof(m));
    m.name = xx_str_dup(name);
    if (!m.name) return false;
    for (i = 0; m.name[i]; ++i)
        if (m.name[i] == '\\') m.name[i] = '/';
    m.header_offset = self->base_address + h;
    m.header_size = hs;
    m.data_offset = self->base_address + off;
    m.compressed_size = size;
    m.uncompressed_size = size;
    m.is_folder = folder;
    if (!xx_halflife_wad3_add(s, &m)) {
        xx_str_free(m.name);
        return false;
    }
    if (off + size > s->archive_size) s->archive_size = off + size;
    return true;
}
static inline bool xx_halflife_wad3_fixed_name(const uint8_t *src, size_t size, char *out)
{
    size_t i = 0;
    while (i < size && src[i]) {
        if (src[i] < 32U) return false;
        out[i] = (char)src[i];
        ++i;
    }
    out[i] = 0;
    return i != 0;
}
static inline bool xx_halflife_wad3_string(Abstractformat *self, int64_t span, int64_t *offset, int64_t end, char *out, size_t capacity)
{
    size_t i = 0;
    while (*offset < end && i + 1U < capacity) {
        uint8_t c;
        if (!xx_halflife_wad3_read_rel(self, span, (*offset)++, &c, 1U)) return false;
        out[i++] = (char)c;
        if (!c) return true;
        if (c < 32U) return false;
    }
    return false;
}
static inline bool xx_halflife_wad3_pool_name(Abstractformat *self, int64_t span, int64_t pool, int64_t pool_size, uint32_t offset, char *out, size_t capacity)
{
    int64_t at = pool + (int64_t)offset;
    return (int64_t)offset < pool_size && xx_halflife_wad3_string(self, span, &at, pool + pool_size, out, capacity) && out[0];
}

static bool xx_halflife_wad3_decode(Abstractformat *self, const xx_halflife_wad3_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd)
{
    uint8_t *buffer;
    size_t size;
    *out = NULL;
    *out_size = 0;
    if (member->unavailable || member->method != 0U || member->uncompressed_size < 0 || (uint64_t)member->uncompressed_size > SIZE_MAX || (pd && xx_pd_is_stopped(pd)))
        return false;
    size = (size_t)member->uncompressed_size;
    buffer = (uint8_t *)xx_mem_alloc(size ? size : 1U);
    if (!buffer) return false;
    if ((member->preload_size && !xx_halflife_wad3_read_at(self, member->preload_offset, buffer, member->preload_size)) ||
        (size > member->preload_size && !xx_halflife_wad3_read_from(member->data_device ? member->data_device : self->device, member->data_offset,
                                                                    buffer + member->preload_size, size - member->preload_size)) ||
        (member->has_crc && xx_crc32(XX_CRC_TYPE_CRC32, buffer, size) != member->crc32)) {
        xx_mem_free(buffer);
        return false;
    }
    *out = buffer;
    *out_size = size;
    return true;
}

static xx_halflife_wad3_stream *xx_halflife_wad3_parse(Abstractformat *self, xx_pd_struct *pd)
{
    int64_t total, span;
    xx_halflife_wad3_stream *s;
    if (!self || !self->device || self->base_address < 0 || (pd && xx_pd_is_stopped(pd))) return NULL;
    total = xx_io_total_size(self->device);
    if (total < self->base_address) return NULL;
    span = total - self->base_address;
    s = (xx_halflife_wad3_stream *)xx_mem_alloc(sizeof(*s));
    if (!s) return NULL;
    xx_mem_zero(s, sizeof(*s));
    {
        uint8_t h[12], entry[32];
        uint32_t count, i;
        int64_t table, bytes;
        if (!xx_halflife_wad3_read_rel(self, span, 0, h, sizeof(h)) || xx_rt_memcmp(h, "WAD3", 4U)) goto fail;
        count = xx_data_get_u32(h + 4, 4, 0, false);
        table = xx_data_get_u32(h + 8, 4, 0, false);
        bytes = (int64_t)count * 32;
        if (count > XX_halflife_wad3_MAX_MEMBERS || table < 12 || !xx_halflife_wad3_range_within(span, table, bytes)) goto fail;
        s->archive_size = table + bytes;
        for (i = 0; i < count; ++i) {
            char name[17];
            int64_t off, packed, size;
            if ((pd && xx_pd_is_stopped(pd)) || !xx_halflife_wad3_read_rel(self, span, table + (int64_t)i * 32, entry, sizeof(entry)) ||
                !xx_halflife_wad3_fixed_name(entry + 16, 16U, name))
                goto fail;
            off = xx_data_get_u32(entry, 4, 0, false);
            packed = xx_data_get_u32(entry + 4, 4, 0, false);
            size = xx_data_get_u32(entry + 8, 4, 0, false);
            if (entry[13] > 1U || (!entry[13] && packed != size) || !xx_halflife_wad3_range_within(span, off, packed) || (packed && off < 12) ||
                (packed && off < table + bytes && off + packed > table) || !xx_halflife_wad3_add_member(self, s, name, table + (int64_t)i * 32, 32, off, packed, false))
                goto fail;
            s->items[s->count - 1U].uncompressed_size = size;
            s->items[s->count - 1U].method = entry[13];
            if (entry[13]) ++s->unsupported_members;
        }
    }
    return s;
fail:
    xx_halflife_wad3_stream_free(s);
    return NULL;
}
/* ---------------------------------------------------------- lifecycle --- */

void xx_halflife_wad3_init(xx_halflife_wad3 *archive, xx_io_device *device, int64_t base_address)
XX_ARCHIVE_INIT_BODY(archive, device, base_address, XX_ENDIAN_LITTLE, XX_FILE_TYPE_HALFLIFE_WAD3,
    "application/x-halflife-wad3", "wad", xx_halflife_wad3, archive->format.destroy = xx_halflife_wad3_vtable_destroy;)

xx_halflife_wad3 *xx_halflife_wad3_create(xx_io_device *device, int64_t base_address)
{
    xx_halflife_wad3 *archive = (xx_halflife_wad3 *)xx_mem_alloc(sizeof(*archive));

    if (!archive) return NULL;
    xx_halflife_wad3_init(archive, device, base_address);
    return archive;
}

void xx_halflife_wad3_destroy(xx_halflife_wad3 *archive)
XX_ARCHIVE_DESTROY_BODY(archive)

void xx_halflife_wad3_free(xx_halflife_wad3 *archive)
{
    if (!archive) return;
    xx_halflife_wad3_destroy(archive);
    xx_mem_free(archive);
}

static void xx_halflife_wad3_vtable_destroy(Abstractformat *self)
{
    xx_halflife_wad3_destroy((xx_halflife_wad3 *)self);
}

/* -------------------------------------------------------------- format -- */

bool xx_halflife_wad3_check_is_valid(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_VALID_BODY(xx_halflife_wad3_stream, xx_halflife_wad3_parse, xx_halflife_wad3_stream_free)
}

bool xx_halflife_wad3_handle_base_info(Abstractformat *self, xx_pd_struct *pd)
{
    xx_halflife_wad3 *archive = (xx_halflife_wad3 *)self;
    xx_halflife_wad3_stream *stream;

    if (!self || (pd && xx_pd_is_stopped(pd))) return false;

    self->base_info_handled = true;
    stream = xx_halflife_wad3_parse(self, pd);
    if (!stream) {
        self->is_valid = false;
        self->format_size = 0;
        return false;
    }
    self->is_valid = true;
    self->format_size = stream->archive_size;
    self->number_of_archive_records = stream->count;
    archive->number_of_records = stream->count;
    archive->unavailable_members = stream->unavailable_members;
    archive->unsupported_members = stream->unsupported_members;
    xx_halflife_wad3_stream_free(stream);
    return true;
}

int64_t xx_halflife_wad3_get_format_size(Abstractformat *self, xx_pd_struct *pd)
{
    return xx_archive_size_cached(self, pd, 0, true);
}

uint64_t xx_halflife_wad3_get_number_of_archive_records(Abstractformat *self, xx_pd_struct *pd)
{
    if (!self || (!self->base_info_handled && !xx_format_handle_base_info(self, pd))) {
        return 0U;
    }
    return self->is_valid ? ((xx_halflife_wad3 *)self)->number_of_records : 0U;
}

/* ------------------------------------------------------------- records -- */

static bool xx_halflife_wad3_set_record(xx_archive_record *record, const xx_halflife_wad3_member *member)
{
    const xx_archive_record_fields fields = {
        member->name,
        member->header_offset, member->header_size, member->data_offset,
        member->compressed_size,
        (uint64_t)member->uncompressed_size,
        member->method,
        member->timestamp, 0U, member->is_folder, false
    };
    return xx_archive_record_from_fields(record, &fields, XX_RECORD_TIMESTAMP);
}

xx_archive_record_state *xx_halflife_wad3_create_archive_records_reading(Abstractformat *self, const xx_list_s *options, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_CREATE_BODY(xx_halflife_wad3_stream, xx_halflife_wad3_parse, xx_halflife_wad3_stream_free, xx_halflife_wad3_set_record)
}

const xx_archive_record *xx_halflife_wad3_get_current_archive_record(Abstractformat *self, xx_archive_record_state *state)
{
    return self && state && state->format == self && state->has_record ? &state->current_record : NULL;
}

bool xx_halflife_wad3_archive_record_move_to_next(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_NEXT_BODY(xx_halflife_wad3_stream, xx_halflife_wad3_set_record)
}

XX_ARCHIVE_DEFINE_DECODED_UNPACK_ADAPTERS(xx_halflife_wad3_unpack_current_archive_record_b14, xx_halflife_wad3_stream, xx_halflife_wad3_member, xx_halflife_wad3_decode, xx_halflife_wad3_path_safe)
bool xx_halflife_wad3_unpack_current_archive_record(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    return xx_archive_unpack_decoded_legacy(self, state, &xx_halflife_wad3_unpack_current_archive_record_b14_ops, pd);
}

void xx_halflife_wad3_free_archive_records_reading(Abstractformat *self, xx_archive_record_state *state)
{
    (void)self;
    xx_archive_record_state_free(state);
}
