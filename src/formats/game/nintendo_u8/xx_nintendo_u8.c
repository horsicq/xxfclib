/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * Nintendo U8 reader. Layout reference: https://github.com/wiidev/usbloadergx/blob/enhanced/source/utils/U8Archive.cpp
 * Parsing and extraction are independently implemented with bounded I/O.
 */

#include "../../xx_archive_reader_common.h"
#include "../../xx_archive_unpack_helpers.h"
#include "../../xx_archive_reader_templates.h"
#include "../../xx_archive_record_helpers.h"
#include "../../xx_archive_name_policy.h"
#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/formats/game/nintendo_u8/xx_nintendo_u8.h"
#include "../../common/xx_format_options.h"
#include "xxfclib/algo/store/xx_store.h"
#include "xxfclib/algo/crc/xx_crc.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/strings/xx_string.h"
#include <stdio.h>
#include "xxfclib/data/xx_data.h"

#define XX_nintendo_u8_MAX_MEMBERS 1000000U
typedef struct xx_nintendo_u8_member_s {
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
} xx_nintendo_u8_member;
typedef struct xx_nintendo_u8_stream_s {
    xx_nintendo_u8_member *items;
    size_t count, capacity, index;
    int64_t archive_size;
    uint64_t unavailable_members, unsupported_members;
} xx_nintendo_u8_stream;
static void xx_nintendo_u8_vtable_destroy(Abstractformat *self);

static bool xx_nintendo_u8_range_within(int64_t span, int64_t offset, int64_t size)
{
    return offset >= 0 && size >= 0 && offset <= span && size <= span - offset;
}
static bool xx_nintendo_u8_read_from(xx_io_device *dev, int64_t offset, uint8_t *out, size_t size)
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
static bool xx_nintendo_u8_read_at(Abstractformat *self, int64_t offset, uint8_t *out, size_t size)
{
    return self && xx_nintendo_u8_read_from(self->device, offset, out, size);
}
static bool xx_nintendo_u8_read_rel(Abstractformat *self, int64_t span, int64_t offset, uint8_t *out, size_t size)
{
    return size <= (size_t)INT64_MAX && xx_nintendo_u8_range_within(span, offset, (int64_t)size) && xx_nintendo_u8_read_at(self, self->base_address + offset, out, size);
}
static bool xx_nintendo_u8_path_safe(const char *name)
{
    return xx_archive_name_policy_ok(name, XX_NAME_LEGACY_WINDOWS_STEM);
}
static void xx_nintendo_u8_stream_free(void *pointer)
{
    xx_nintendo_u8_stream *s = (xx_nintendo_u8_stream *)pointer;
    size_t i;
    if (!s) return;
    for (i = 0; i < s->count; ++i) xx_str_free(s->items[i].name);
    xx_mem_free(s->items);
    xx_mem_free(s);
}
static bool xx_nintendo_u8_names_equal(const char *a, const char *b)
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
static bool xx_nintendo_u8_add(xx_nintendo_u8_stream *s, xx_nintendo_u8_member *m)
{
    size_t i;
    char *original = m->name;
    unsigned suffix = 1U;
    if (s->count >= XX_nintendo_u8_MAX_MEMBERS || !original) return false;
    for (;;) {
        bool found = false;
        for (i = 0; i < s->count; ++i)
            if (xx_nintendo_u8_names_equal(s->items[i].name, m->name)) {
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
        xx_nintendo_u8_member *grown;
        if (cap > XX_nintendo_u8_MAX_MEMBERS) cap = XX_nintendo_u8_MAX_MEMBERS;
        grown = (xx_nintendo_u8_member *)xx_mem_realloc(s->items, cap * sizeof(*grown));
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
static bool xx_nintendo_u8_add_member(Abstractformat *self, xx_nintendo_u8_stream *s, const char *name, int64_t h, int64_t hs, int64_t off, int64_t size, bool folder)
{
    xx_nintendo_u8_member m;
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
    if (!xx_nintendo_u8_add(s, &m)) {
        xx_str_free(m.name);
        return false;
    }
    if (off + size > s->archive_size) s->archive_size = off + size;
    return true;
}
static inline bool xx_nintendo_u8_fixed_name(const uint8_t *src, size_t size, char *out)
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
static inline bool xx_nintendo_u8_string(Abstractformat *self, int64_t span, int64_t *offset, int64_t end, char *out, size_t capacity)
{
    size_t i = 0;
    while (*offset < end && i + 1U < capacity) {
        uint8_t c;
        if (!xx_nintendo_u8_read_rel(self, span, (*offset)++, &c, 1U)) return false;
        out[i++] = (char)c;
        if (!c) return true;
        if (c < 32U) return false;
    }
    return false;
}
static inline bool xx_nintendo_u8_pool_name(Abstractformat *self, int64_t span, int64_t pool, int64_t pool_size, uint32_t offset, char *out, size_t capacity)
{
    int64_t at = pool + (int64_t)offset;
    return (int64_t)offset < pool_size && xx_nintendo_u8_string(self, span, &at, pool + pool_size, out, capacity) && out[0];
}

static bool xx_nintendo_u8_decode(Abstractformat *self, const xx_nintendo_u8_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd)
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
    if ((member->preload_size && !xx_nintendo_u8_read_at(self, member->preload_offset, buffer, member->preload_size)) ||
        (size > member->preload_size && !xx_nintendo_u8_read_from(member->data_device ? member->data_device : self->device, member->data_offset,
                                                                  buffer + member->preload_size, size - member->preload_size)) ||
        (member->has_crc && xx_crc32(XX_CRC_TYPE_CRC32, buffer, size) != member->crc32)) {
        xx_mem_free(buffer);
        return false;
    }
    *out = buffer;
    *out_size = size;
    return true;
}

static bool xx_nintendo_u8_magic_at(Abstractformat *self, int64_t span, int64_t offset)
{
    uint8_t m[8];
    /* big-endian magic followed by the fixed root node offset 0x20 */
    return xx_nintendo_u8_read_rel(self, span, offset, m, sizeof(m)) && m[0] == 0x55U && m[1] == 0xAAU && m[2] == 0x38U && m[3] == 0x2DU &&
           xx_data_get_u32(m + 4, 4, 0, true) == 0x20U;
}
/* Banner wrappers (U8_WRAPPERS). A channel banner stores its U8 archive behind an IMD5 header
 * (32 bytes: magic, payload size, 8 zero bytes, MD5) or behind an IMET header (0x600 hashed bytes:
 * magic at 0x40 for a disc opening.bnr -> U8 at 0x600, magic at 0x80 after a build tag for a NAND
 * 00000000.app -> U8 at 0x640). Every offset stored inside the U8 structure is relative to the U8
 * magic, so the reader only has to shift its base. Returns -1 when the file is none of the shapes;
 * an IMD5 header whose payload is an LZ77 stream belongs to the LZ77 reader and is refused here. */
static int64_t xx_nintendo_u8_wrapper_size(Abstractformat *self, int64_t span)
{
    uint8_t b[8];
    if (!xx_nintendo_u8_read_rel(self, span, 0, b, 4U)) return -1;
    if ((b[0] == 0x55U && b[1] == 0xAAU && b[2] == 0x38U && b[3] == 0x2DU) || (b[0] == 0x2DU && b[1] == 0x38U && b[2] == 0xAAU && b[3] == 0x55U)) return 0;
    if (b[0] == 'I' && b[1] == 'M' && b[2] == 'D' && b[3] == '5') return xx_nintendo_u8_magic_at(self, span, 0x20) ? 0x20 : -1;
    if (xx_nintendo_u8_read_rel(self, span, 0x40, b, sizeof(b)) && b[0] == 'I' && b[1] == 'M' && b[2] == 'E' && b[3] == 'T' &&
        xx_data_get_u32(b + 4, 4, 0, true) == 0x600U && xx_nintendo_u8_magic_at(self, span, 0x600))
        return 0x600;
    if (xx_nintendo_u8_read_rel(self, span, 0x80, b, sizeof(b)) && b[0] == 'I' && b[1] == 'M' && b[2] == 'E' && b[3] == 'T' &&
        xx_data_get_u32(b + 4, 4, 0, true) == 0x600U && xx_nintendo_u8_magic_at(self, span, 0x640))
        return 0x640;
    return -1;
}

static xx_nintendo_u8_stream *xx_nintendo_u8_parse(Abstractformat *self, xx_pd_struct *pd)
{
    int64_t total, span, wrap;
    xx_nintendo_u8_stream *s;
    if (!self || !self->device || self->base_address < 0 || (pd && xx_pd_is_stopped(pd))) return NULL;
    total = xx_io_total_size(self->device);
    if (total < self->base_address) return NULL;
    span = total - self->base_address;
    wrap = xx_nintendo_u8_wrapper_size(self, span);
    if (wrap < 0) return NULL;
    s = (xx_nintendo_u8_stream *)xx_mem_alloc(sizeof(*s));
    if (!s) return NULL;
    xx_mem_zero(s, sizeof(*s));
    /* Parse relative to the U8 magic; restored on every exit so repeated parses do not accumulate. */
    self->base_address += wrap;
    span -= wrap;
    {
        uint8_t h[32], node[12];
        bool be, no_data;
        uint32_t root_off, count, i;
        int64_t fst_end, pool, pool_size, data_start;
        uint32_t *parents = NULL, *ends = NULL;
        char **paths = NULL;
        size_t depth = 0;
        if (!xx_nintendo_u8_read_rel(self, span, 0, h, sizeof(h))) goto fail;
        be = xx_data_get_u32(h, 4, 0, true) == 0x55AA382DU;
        if (!be && xx_data_get_u32(h, 4, 0, false) != 0x55AA382DU) goto fail;
        root_off = xx_data_get_u32(h + 4, 4, 0, be);
        fst_end = (int64_t)root_off + xx_data_get_u32(h + 8, 4, 0, be);
        data_start = xx_data_get_u32(h + 12, 4, 0, be);
        /* A directory-only tree may leave the data offset at 0 (seen from homebrew writers); it is then
         * legal only as long as no member carries a payload. */
        no_data = data_start == 0;
        if (root_off < 32 || (fst_end > data_start && !no_data) || fst_end > span || data_start > span || !xx_nintendo_u8_read_rel(self, span, root_off, node, sizeof(node)) ||
            (xx_data_get_u32(node, 4, 0, be) >> 24) != 1U || xx_data_get_u32(node + 4, 4, 0, be) != 0U)
            goto fail;
        count = xx_data_get_u32(node + 8, 4, 0, be);
        pool = (int64_t)root_off + (int64_t)count * 12;
        pool_size = fst_end - pool;
        if (!count || count > XX_nintendo_u8_MAX_MEMBERS || pool_size < 1) goto fail;
        {
            uint32_t noff = xx_data_get_u32(node, 4, 0, be) & 0xFFFFFFU;
            uint8_t terminator;
            if ((int64_t)noff >= pool_size || !xx_nintendo_u8_read_rel(self, span, pool + noff, &terminator, 1U) || terminator) goto fail;
        }
        parents = (uint32_t *)xx_mem_alloc((size_t)count * sizeof(*parents));
        ends = (uint32_t *)xx_mem_alloc((size_t)count * sizeof(*ends));
        paths = (char **)xx_mem_calloc(count, sizeof(*paths));
        if (!parents || !ends || !paths) goto u8_fail;
        parents[0] = 0;
        ends[0] = count;
        paths[0] = xx_str_dup("");
        depth = 1;
        if (!paths[0]) goto u8_fail;
        s->archive_size = data_start > fst_end ? data_start : fst_end;
        for (i = 1; i < count; ++i) {
            uint32_t field, type, off, size;
            char leaf[1024];
            char *name;
            while (depth > 1U && i >= ends[depth - 1U]) xx_str_free(paths[--depth]);
            if ((pd && xx_pd_is_stopped(pd)) || !xx_nintendo_u8_read_rel(self, span, (int64_t)root_off + (int64_t)i * 12, node, sizeof(node))) goto u8_fail;
            field = xx_data_get_u32(node, 4, 0, be);
            type = field >> 24;
            off = xx_data_get_u32(node + 4, 4, 0, be);
            size = xx_data_get_u32(node + 8, 4, 0, be);
            if (type > 1U || !xx_nintendo_u8_pool_name(self, span, pool, pool_size, field & 0xFFFFFFU, leaf, sizeof(leaf))) goto u8_fail;
            if (xx_rt_strchr(leaf, '/') || xx_rt_strchr(leaf, '\\')) goto u8_fail;
            name = paths[depth - 1U][0] ? xx_str_concat3(paths[depth - 1U], "/", leaf) : xx_str_dup(leaf);
            if (!name || xx_str_len(name) > 4095U) {
                xx_str_free(name);
                goto u8_fail;
            }
            if (type) {
                /* +4 of a directory node is the parent index in Nintendo files and a nesting depth in
                 * files from other writers: never used for nesting, so never validated. */
                if (size <= i || size > ends[depth - 1U] ||
                    !xx_nintendo_u8_add_member(self, s, name, (int64_t)root_off + (int64_t)i * 12, 12, 0, 0, true)) {
                    xx_str_free(name);
                    goto u8_fail;
                }
                parents[depth] = i;
                ends[depth] = size;
                paths[depth++] = name;
            } else {
                bool placed = size == 0U ? (int64_t)off <= span : (!no_data && off >= data_start && xx_nintendo_u8_range_within(span, off, size));
                bool added = placed &&
                             xx_nintendo_u8_add_member(self, s, name, (int64_t)root_off + (int64_t)i * 12, 12, off, size, false);
                xx_str_free(name);
                if (!added) goto u8_fail;
            }
        }
        while (depth) xx_str_free(paths[--depth]);
        xx_mem_free(paths);
        xx_mem_free(parents);
        xx_mem_free(ends);
        self->endian = be ? XX_ENDIAN_BIG : XX_ENDIAN_LITTLE;
        goto u8_done;
    u8_fail:
        while (depth) xx_str_free(paths[--depth]);
        xx_mem_free(paths);
        xx_mem_free(parents);
        xx_mem_free(ends);
        goto fail;
    u8_done:;
    }
    self->base_address -= wrap;
    s->archive_size += wrap;
    return s;
fail:
    self->base_address -= wrap;
    xx_nintendo_u8_stream_free(s);
    return NULL;
}
/* ---------------------------------------------------------- lifecycle --- */

void xx_nintendo_u8_init(xx_nintendo_u8 *archive, xx_io_device *device, int64_t base_address)
XX_ARCHIVE_INIT_BODY(archive, device, base_address, XX_ENDIAN_LITTLE, XX_FILE_TYPE_NINTENDO_U8,
    "application/x-nintendo-u8", "arc", xx_nintendo_u8, archive->format.destroy = xx_nintendo_u8_vtable_destroy;)

xx_nintendo_u8 *xx_nintendo_u8_create(xx_io_device *device, int64_t base_address)
XX_ARCHIVE_CREATE_EARLY_BODY(xx_nintendo_u8, archive, xx_nintendo_u8_init, device, base_address)

void xx_nintendo_u8_destroy(xx_nintendo_u8 *archive)
XX_ARCHIVE_DESTROY_BODY(archive)

void xx_nintendo_u8_free(xx_nintendo_u8 *archive)
{
    if (!archive) return;
    xx_nintendo_u8_destroy(archive);
    xx_mem_free(archive);
}

static void xx_nintendo_u8_vtable_destroy(Abstractformat *self)
{
    xx_nintendo_u8_destroy((xx_nintendo_u8 *)self);
}

/* -------------------------------------------------------------- format -- */

bool xx_nintendo_u8_check_is_valid(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_VALID_BODY(xx_nintendo_u8_stream, xx_nintendo_u8_parse, xx_nintendo_u8_stream_free)
}

bool xx_nintendo_u8_handle_base_info(Abstractformat *self, xx_pd_struct *pd)
{
    xx_nintendo_u8 *archive = (xx_nintendo_u8 *)self;
    xx_nintendo_u8_stream *stream;

    if (!self || (pd && xx_pd_is_stopped(pd))) return false;

    self->base_info_handled = true;
    stream = xx_nintendo_u8_parse(self, pd);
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
    xx_nintendo_u8_stream_free(stream);
    return true;
}

int64_t xx_nintendo_u8_get_format_size(Abstractformat *self, xx_pd_struct *pd)
{
    return xx_archive_size_cached(self, pd, 0, true);
}

uint64_t xx_nintendo_u8_get_number_of_archive_records(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_COUNT_CACHED_BODY(self, pd, ((xx_nintendo_u8 *)self)->number_of_records, true)
}

/* ------------------------------------------------------------- records -- */

static bool xx_nintendo_u8_set_record(xx_archive_record *record, const xx_nintendo_u8_member *member)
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

xx_archive_record_state *xx_nintendo_u8_create_archive_records_reading(Abstractformat *self, const xx_list_s *options, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_CREATE_BODY(xx_nintendo_u8_stream, xx_nintendo_u8_parse, xx_nintendo_u8_stream_free, xx_nintendo_u8_set_record)
}

const xx_archive_record *xx_nintendo_u8_get_current_archive_record(Abstractformat *self, xx_archive_record_state *state)
{
    return self && state && state->format == self && state->has_record ? &state->current_record : NULL;
}

bool xx_nintendo_u8_archive_record_move_to_next(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_NEXT_BODY(xx_nintendo_u8_stream, xx_nintendo_u8_set_record)
}

XX_ARCHIVE_DEFINE_DECODED_UNPACK_ADAPTERS(xx_nintendo_u8_unpack, xx_nintendo_u8_stream, xx_nintendo_u8_member, xx_nintendo_u8_decode, xx_nintendo_u8_path_safe)
bool xx_nintendo_u8_unpack_current_archive_record(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    return xx_archive_unpack_decoded_legacy(self, state, &xx_nintendo_u8_unpack_ops, pd);
}

void xx_nintendo_u8_free_archive_records_reading(Abstractformat *self, xx_archive_record_state *state)
{
    (void)self;
    xx_archive_record_state_free(state);
}
