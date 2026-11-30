#include "../../xx_archive_reader_common.h"
#include "../../xx_archive_unpack_helpers.h"
#include "../../xx_archive_reader_templates.h"
#include "../../xx_archive_record_helpers.h"
#include "../../xx_archive_names.h"
#include "../../xx_archive_name_policy.h"
#include "../../xx_format_io_helpers.h"
/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * ".RES" game resource files (the Fuzzy's World / SPF-ANI family).
 * XArchive has no module for this one.  The layout was recovered from the reference reader's
 * RES handler -- class pdb, VMT 00623e78, recognition predicate
 * decompiled/functions/0062/00624250.c, which tail-calls
 * decompiled/functions/0062/00623ef0.c -- and then confirmed byte for byte
 * against the corpus.
 *
 *   header, 2 bytes at offset 0:
 *     0x00   2  u16 LE   member count
 *
 *   table, 22 bytes per member, starting at 2:
 *     +0x00  1  u8       name length, 1..12
 *     +0x01 12  char[12] name, NUL padded to the full 12 bytes
 *     +0x0d  4  u32 LE   absolute payload offset
 *     +0x11  4  u32 LE   payload size
 *     +0x15  1  u8       resource type; 1 and 2 both occur
 *
 *   payloads follow the table back to back in table order, stored verbatim.
 *
 * The reference reader's predicate is exactly: count > 1; entry 0's offset equals 2 + count*22
 * (the header's own size); entry 1's offset equals entry 0's offset plus its
 * size; both sizes are positive; and both name lengths are in 1..12 (its
 * `(1 << len) & 0x1ffe` test).  This reader keeps all of that and adds the
 * stronger whole-file version: EVERY payload must follow the previous one
 * exactly, and the last must end precisely on end-of-file.  That is what
 * stands in for a magic number, since the format has none.
 *
 * All 3 corpus samples in F:\ARC\ARC\RES parse, for 158 members total.
 */

#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/formats/game/res/xx_res.h"
#include "../../common/xx_format_options.h"

#include "xxfclib/algo/store/xx_store.h"
#include "xxfclib/io/xx_io.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/strings/xx_string.h"

#include <stdio.h>
#include "xxfclib/data/xx_data.h"

#ifdef RES
#define XX_RES_FILE_TYPE XX_FILE_TYPE_RES
#else
#define XX_RES_FILE_TYPE XX_FILE_TYPE_UNKNOWN
#endif

#define XX_RES_METHOD_STORE 0U
#define XX_RES_HEADER_SIZE 2
#define XX_RES_ENTRY_SIZE 22
#define XX_RES_NAME_SIZE 12
/* The 16-bit count is its own ceiling; the table-fits-in-the-file check is
 * what actually bounds the allocation. */
#define XX_RES_MAX_MEMBERS 0xffffU

typedef struct xx_res_member_s {
    char *name;
    int64_t header_offset;
    int64_t header_size;
    int64_t data_offset;
    int64_t packed_size;
    uint64_t unpacked_size;
    uint32_t crc32;
    uint32_t method;
    bool has_crc;
    bool is_folder;
} xx_res_member;

typedef struct xx_res_stream_s {
    xx_res_member *items;
    size_t count;
    size_t capacity;
    size_t index;
    int64_t archive_size;
} xx_res_stream;

static void xx_res_vtable_destroy(Abstractformat *self);

/* ------------------------------------------------------------- helpers -- */

static bool xx_res_read_at(Abstractformat *self, int64_t offset, uint8_t *buffer, size_t size)
{
    return self && xx_format_read_exact_abs(self->device, offset, buffer, size, SIZE_MAX);
}

/* Refuse anything that would escape the extraction directory. */
static bool xx_res_path_safe(const char *path)
{
    return xx_archive_name_policy_ok(path, XX_NAME_LEGACY_SLASH_COMPONENTS);
}

/* Build a filesystem-safe name from raw 8-bit bytes.  Backslashes become
 * path separators, everything a filesystem would object to becomes '_'. */
static char *xx_res_make_name(const uint8_t *raw, size_t size, bool keep_path)
{
    return xx_archive_ascii_member_name(raw, size, keep_path);
}

static void xx_res_stream_free(void *pointer)
{
    XX_ARCHIVE_STREAM_FREE_BODY(xx_res_stream)
}

/* Grow the member vector one entry at a time.  The caller has already bounded
 * the member count against the real file size, so this cannot be driven to an
 * unbounded allocation by a small header. */
static bool xx_res_add(xx_res_stream *stream, const xx_res_member *member)
{
    if (!stream || !member) return false;
    if (stream->count == stream->capacity) {
        size_t wanted = stream->capacity ? stream->capacity * 2U : 16U;
        xx_res_member *grown;
        if (wanted > SIZE_MAX / sizeof(*grown)) return false;
        grown = (xx_res_member *)xx_mem_realloc(stream->items, wanted * sizeof(*grown));
        if (!grown) return false;
        stream->items = grown;
        stream->capacity = wanted;
    }
    stream->items[stream->count++] = *member;
    return true;
}

/* --------------------------------------------------------------- parse -- */

static xx_res_stream *xx_res_parse(Abstractformat *self, xx_pd_struct *pd)
{
    xx_res_stream *stream = NULL;
    uint8_t head[XX_RES_HEADER_SIZE];
    uint8_t *table = NULL;
    int64_t total;
    int64_t span;
    int64_t table_size;
    int64_t cursor;
    uint32_t count;
    uint32_t index;

    if (!self || !self->device || self->base_address < 0) return NULL;
    if (pd && xx_pd_is_stopped(pd)) return NULL;
    total = xx_io_total_size(self->device);
    if (total < self->base_address) return NULL;
    span = total - self->base_address;
    if (span < XX_RES_HEADER_SIZE + 2 * XX_RES_ENTRY_SIZE) return NULL;
    if (!xx_res_read_at(self, self->base_address, head, sizeof(head))) {
        return NULL;
    }

    /* The reference reader's predicate refuses a single-member file outright: two entries are
     * what the identifying arithmetic needs. */
    count = xx_data_get_u16(head, 2, 0, false);
    if (count < 2U || count > XX_RES_MAX_MEMBERS) return NULL;
    /* Bound the table against the real file before allocating it. */
    table_size = (int64_t)count * XX_RES_ENTRY_SIZE;
    if (table_size > span - XX_RES_HEADER_SIZE) return NULL;

    table = (uint8_t *)xx_mem_alloc((size_t)table_size);
    if (!table) return NULL;
    if (!xx_res_read_at(self, self->base_address + XX_RES_HEADER_SIZE, table, (size_t)table_size)) {
        goto fail;
    }

    stream = (xx_res_stream *)xx_mem_alloc(sizeof(*stream));
    if (!stream) goto fail;
    xx_mem_zero(stream, sizeof(*stream));

    cursor = XX_RES_HEADER_SIZE + table_size;
    for (index = 0U; index < count; ++index) {
        const uint8_t *entry = table + (size_t)index * XX_RES_ENTRY_SIZE;
        uint32_t name_size = entry[0];
        int64_t offset = (int64_t)xx_data_get_u32(entry + 13, 4, 0, false);
        int64_t size = (int64_t)xx_data_get_u32(entry + 17, 4, 0, false);
        xx_res_member member;

        if (pd && xx_pd_is_stopped(pd)) goto fail;
        /* The reference reader gates the name length with (1 << len) & 0x1ffe, i.e. 1..12, and
         * the rest of the 12-byte buffer is zero padding in every sample --
         * a cheap extra bit of evidence for a format with no magic. */
        if (name_size < 1U || name_size > XX_RES_NAME_SIZE) goto fail;
        {
            uint32_t pad;
            for (pad = name_size; pad < XX_RES_NAME_SIZE; ++pad) {
                if (entry[1 + pad] != 0x00U) goto fail;
            }
        }
        /* The whole-file form of the reference reader's two-entry check: every payload starts
         * exactly where the previous one ended, so a corrupt table cannot
         * describe a plausible file, and a size is bounded against what is
         * left before it moves the cursor. */
        if (offset != cursor || size <= 0 || size > span - cursor) goto fail;

        xx_mem_zero(&member, sizeof(member));
        member.name = xx_res_make_name(entry + 1, (size_t)name_size, false);
        if (!member.name) goto fail;
        member.header_offset = self->base_address + XX_RES_HEADER_SIZE + (int64_t)index * XX_RES_ENTRY_SIZE;
        member.header_size = XX_RES_ENTRY_SIZE;
        member.data_offset = self->base_address + offset;
        member.packed_size = size;
        member.unpacked_size = (uint64_t)size;
        member.method = XX_RES_METHOD_STORE;
        if (!xx_res_add(stream, &member)) {
            xx_str_free(member.name);
            goto fail;
        }
        cursor = offset + size;
    }

    /* The payloads are contiguous and fill the file; a leftover tail means
     * the table did not describe this file. */
    if (cursor != span) goto fail;

    xx_mem_free(table);
    stream->archive_size = span;
    return stream;

fail:
    if (table) xx_mem_free(table);
    xx_res_stream_free(stream);
    return NULL;
}

/* Members are stored verbatim, so "decoding" is a bounded read; the length
 * comes from offsets parse already proved lie inside the file. */
static bool xx_res_decode(Abstractformat *self, const xx_res_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd)
{
    {
        uint8_t *output;

        *out = NULL;
        *out_size = 0U;
        if (!self || !member || member->packed_size < 0) return false;
        if (pd && xx_pd_is_stopped(pd)) return false;
        if (member->packed_size == 0) return true;
        if ((uint64_t)member->packed_size > (uint64_t)SIZE_MAX) return false;
        output = (uint8_t *)xx_mem_alloc((size_t)member->packed_size);
        if (!output) return false;
        if (!xx_res_read_at(self, member->data_offset, output, (size_t)member->packed_size)) {
            {
                xx_mem_free(output);
                return false;
            }
        }
        *out = output;
        *out_size = (size_t)member->packed_size;
        return true;
    }
}

/* ---------------------------------------------------------- lifecycle --- */

void xx_res_init(xx_res *archive, xx_io_device *device, int64_t base_address)
XX_ARCHIVE_INIT_BODY(archive, device, base_address, XX_ENDIAN_LITTLE, XX_RES_FILE_TYPE,
    "application/x-res-resource", "res", xx_res, archive->format.destroy = xx_res_vtable_destroy;)

xx_res *xx_res_create(xx_io_device *device, int64_t base_address)
{
    xx_res *archive = (xx_res *)xx_mem_alloc(sizeof(*archive));

    if (!archive) return NULL;
    xx_res_init(archive, device, base_address);
    return archive;
}

void xx_res_destroy(xx_res *archive)
XX_ARCHIVE_DESTROY_BODY(archive)

void xx_res_free(xx_res *archive)
{
    if (!archive) return;
    xx_res_destroy(archive);
    xx_mem_free(archive);
}

static void xx_res_vtable_destroy(Abstractformat *self)
{
    xx_res_destroy((xx_res *)self);
}

/* -------------------------------------------------------------- format -- */

bool xx_res_check_is_valid(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_VALID_BODY(xx_res_stream, xx_res_parse, xx_res_stream_free)
}

bool xx_res_handle_base_info(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_HANDLE_BASE_BODY(xx_res, xx_res_stream, xx_res_parse, xx_res_stream_free)
}

int64_t xx_res_get_format_size(Abstractformat *self, xx_pd_struct *pd)
{
    return xx_archive_size_cached(self, pd, 0, true);
}

uint64_t xx_res_get_number_of_archive_records(Abstractformat *self, xx_pd_struct *pd)
{
    if (!self || (!self->base_info_handled && !xx_format_handle_base_info(self, pd))) {
        return 0U;
    }
    return self->is_valid ? ((xx_res *)self)->number_of_records : 0U;
}

/* ------------------------------------------------------------- records -- */

static bool xx_res_set_record(xx_archive_record *record, const xx_res_member *member)
{
    const xx_archive_record_fields fields = {
        member->name,
        member->header_offset, member->header_size, member->data_offset,
        member->packed_size,
        member->unpacked_size,
        member->method,
        0U, member->crc32, member->is_folder, member->has_crc
    };
    return xx_archive_record_from_fields(record, &fields, XX_RECORD_CRC);
}

xx_archive_record_state *xx_res_create_archive_records_reading(Abstractformat *self, const xx_list_s *options, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_CREATE_BODY(xx_res_stream, xx_res_parse, xx_res_stream_free, xx_res_set_record)
}

const xx_archive_record *xx_res_get_current_archive_record(Abstractformat *self, xx_archive_record_state *state)
{
    return self && state && state->format == self && state->has_record ? &state->current_record : NULL;
}

bool xx_res_archive_record_move_to_next(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_NEXT_BODY(xx_res_stream, xx_res_set_record)
}

XX_ARCHIVE_DEFINE_DECODED_UNPACK_ADAPTERS(xx_res_unpack_current_archive_record_b14, xx_res_stream, xx_res_member, xx_res_decode, xx_res_path_safe)
bool xx_res_unpack_current_archive_record(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    return xx_archive_unpack_decoded_legacy(self, state, &xx_res_unpack_current_archive_record_b14_ops, pd);
}

void xx_res_free_archive_records_reading(Abstractformat *self, xx_archive_record_state *state)
{
    (void)self;
    xx_archive_record_state_free(state);
}
