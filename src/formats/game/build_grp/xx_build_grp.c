/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * Build Engine GRP archive reader (restored stub for lane build).
 */

#include "../../xx_archive_reader_common.h"
#include "../../xx_archive_unpack_helpers.h"
#include "../../xx_archive_reader_templates.h"
#include "../../xx_archive_record_helpers.h"
#include "../../xx_archive_name_policy.h"
#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/formats/game/build_grp/xx_build_grp.h"
#include "../../common/xx_format_options.h"
#include "xxfclib/algo/store/xx_store.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/strings/xx_string.h"
#include "xxfclib/data/xx_data.h"

#define XX_build_grp_MAX_MEMBERS 1000000U

typedef struct xx_build_grp_member_s {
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
} xx_build_grp_member;

typedef struct xx_build_grp_stream_s {
    xx_build_grp_member *items;
    size_t count, capacity, index;
    int64_t archive_size;
    uint64_t unavailable_members, unsupported_members;
} xx_build_grp_stream;

static void xx_build_grp_vtable_destroy(Abstractformat *self);

static bool xx_build_grp_range_within(int64_t span, int64_t offset, int64_t size)
{
    return offset >= 0 && size >= 0 && offset <= span && size <= span - offset;
}

static bool xx_build_grp_read_from(xx_io_device *dev, int64_t offset, uint8_t *out, size_t size)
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

static bool xx_build_grp_read_at(Abstractformat *self, int64_t offset, uint8_t *out, size_t size)
{
    return self && xx_build_grp_read_from(self->device, offset, out, size);
}

static bool xx_build_grp_read_rel(Abstractformat *self, int64_t span, int64_t offset, uint8_t *out, size_t size)
{
    return size <= (size_t)INT64_MAX && xx_build_grp_range_within(span, offset, (int64_t)size) &&
           xx_build_grp_read_at(self, self->base_address + offset, out, size);
}

static bool xx_build_grp_path_safe(const char *name)
{
    return xx_archive_name_policy_ok(name, XX_NAME_LEGACY_WINDOWS_STEM);
}

static void xx_build_grp_stream_free(void *pointer)
{
    xx_build_grp_stream *s = (xx_build_grp_stream *)pointer;
    size_t i;
    if (!s) return;
    for (i = 0; i < s->count; ++i) xx_str_free(s->items[i].name);
    xx_mem_free(s->items);
    xx_mem_free(s);
}

static bool xx_build_grp_decode(Abstractformat *self, const xx_build_grp_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd)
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
    if (size && !xx_build_grp_read_from(member->data_device ? member->data_device : self->device, member->data_offset, buffer, size)) {
        xx_mem_free(buffer);
        return false;
    }
    *out = buffer;
    *out_size = size;
    return true;
}

static xx_build_grp_stream *xx_build_grp_parse(Abstractformat *self, xx_pd_struct *pd)
{
    int64_t total, span;
    xx_build_grp_stream *s;
    uint8_t h[16];
    uint32_t count, i;
    int64_t table_bytes, data_off;
    if (!self || !self->device || self->base_address < 0 || (pd && xx_pd_is_stopped(pd))) return NULL;
    total = xx_io_total_size(self->device);
    if (total < self->base_address) return NULL;
    span = total - self->base_address;
    if (!xx_build_grp_read_rel(self, span, 0, h, sizeof(h)) || xx_rt_memcmp(h, "KenSilverman", 12U) != 0) return NULL;
    count = xx_data_get_u32(h + 12, 4, 0, false);
    if (count > XX_build_grp_MAX_MEMBERS) return NULL;
    table_bytes = (int64_t)count * 16;
    if (!xx_build_grp_range_within(span, 16, table_bytes)) return NULL;
    s = (xx_build_grp_stream *)xx_mem_alloc(sizeof(*s));
    if (!s) return NULL;
    xx_mem_zero(s, sizeof(*s));
    if (count > 0) {
        s->items = (xx_build_grp_member *)xx_mem_alloc((size_t)count * sizeof(*s->items));
        if (!s->items) {
            xx_mem_free(s);
            return NULL;
        }
        xx_mem_zero(s->items, (size_t)count * sizeof(*s->items));
        s->capacity = count;
    }
    data_off = 16 + table_bytes;
    s->archive_size = data_off;
    for (i = 0; i < count; ++i) {
        uint8_t ent[16];
        char name[13];
        size_t k = 0;
        int64_t sz;
        if ((pd && xx_pd_is_stopped(pd)) || !xx_build_grp_read_rel(self, span, 16 + (int64_t)i * 16, ent, sizeof(ent))) {
            xx_build_grp_stream_free(s);
            return NULL;
        }
        while (k < 12 && ent[k]) {
            name[k] = (char)ent[k];
            ++k;
        }
        name[k] = '\0';
        sz = xx_data_get_u32(ent + 12, 4, 0, false);
        if (k == 0 || !xx_build_grp_range_within(span, data_off, sz)) {
            xx_build_grp_stream_free(s);
            return NULL;
        }
        s->items[s->count].name = xx_str_dup(name);
        if (!s->items[s->count].name) {
            xx_build_grp_stream_free(s);
            return NULL;
        }
        s->items[s->count].header_offset = self->base_address + 16 + (int64_t)i * 16;
        s->items[s->count].header_size = 16;
        s->items[s->count].data_offset = self->base_address + data_off;
        s->items[s->count].compressed_size = sz;
        s->items[s->count].uncompressed_size = sz;
        ++s->count;
        data_off += sz;
        if (data_off > s->archive_size) s->archive_size = data_off;
    }
    return s;
}

void xx_build_grp_init(xx_build_grp *archive, xx_io_device *device, int64_t base_address)
XX_ARCHIVE_INIT_BODY(archive, device, base_address, XX_ENDIAN_LITTLE, XX_FILE_TYPE_BUILD_GRP,
    "application/x-build-grp", "grp", xx_build_grp, archive->format.destroy = xx_build_grp_vtable_destroy;)

xx_build_grp *xx_build_grp_create(xx_io_device *device, int64_t base_address)
XX_ARCHIVE_CREATE_EARLY_BODY(xx_build_grp, archive, xx_build_grp_init, device, base_address)

void xx_build_grp_destroy(xx_build_grp *archive)
XX_ARCHIVE_DESTROY_BODY(archive)

void xx_build_grp_free(xx_build_grp *archive)
{
    if (!archive) return;
    xx_build_grp_destroy(archive);
    xx_mem_free(archive);
}

static void xx_build_grp_vtable_destroy(Abstractformat *self)
{
    xx_build_grp_destroy((xx_build_grp *)self);
}

bool xx_build_grp_check_is_valid(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_VALID_BODY(xx_build_grp_stream, xx_build_grp_parse, xx_build_grp_stream_free)
}

bool xx_build_grp_handle_base_info(Abstractformat *self, xx_pd_struct *pd)
{
    xx_build_grp *archive = (xx_build_grp *)self;
    xx_build_grp_stream *stream;
    if (!self || (pd && xx_pd_is_stopped(pd))) return false;
    self->base_info_handled = true;
    stream = xx_build_grp_parse(self, pd);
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
    xx_build_grp_stream_free(stream);
    return true;
}

int64_t xx_build_grp_get_format_size(Abstractformat *self, xx_pd_struct *pd)
{
    return xx_archive_size_cached(self, pd, 0, true);
}

uint64_t xx_build_grp_get_number_of_archive_records(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_COUNT_CACHED_BODY(self, pd, ((xx_build_grp *)self)->number_of_records, true)
}

static bool xx_build_grp_set_record(xx_archive_record *record, const xx_build_grp_member *member)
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

xx_archive_record_state *xx_build_grp_create_archive_records_reading(Abstractformat *self, const xx_list_s *options, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_CREATE_BODY(xx_build_grp_stream, xx_build_grp_parse, xx_build_grp_stream_free, xx_build_grp_set_record)
}

const xx_archive_record *xx_build_grp_get_current_archive_record(Abstractformat *self, xx_archive_record_state *state)
{
    return self && state && state->format == self && state->has_record ? &state->current_record : NULL;
}

bool xx_build_grp_archive_record_move_to_next(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_NEXT_BODY(xx_build_grp_stream, xx_build_grp_set_record)
}

XX_ARCHIVE_DEFINE_DECODED_UNPACK_ADAPTERS(xx_build_grp_unpack, xx_build_grp_stream, xx_build_grp_member, xx_build_grp_decode, xx_build_grp_path_safe)
bool xx_build_grp_unpack_current_archive_record(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    return xx_archive_unpack_decoded_legacy(self, state, &xx_build_grp_unpack_ops, pd);
}

void xx_build_grp_free_archive_records_reading(Abstractformat *self, xx_archive_record_state *state)
{
    (void)self;
    xx_archive_record_state_free(state);
}
