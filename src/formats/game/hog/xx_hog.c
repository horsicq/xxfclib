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
 * Descent 1 / Descent 2 HOG archives (".hog").  Ported from XArchive's
 * games/xhog.cpp; the same layout is described by the Descent 1 source
 * release, where the container is called a "DHF" file.  It is a completely
 * different format from the Descent 3 "HOG2" container that xx_hog2.c reads:
 * different magic, different structure, no central table.  Keeping them apart
 * is the right split -- a single reader would have to branch on the magic
 * before it did anything at all, and would share no parsing code afterwards.
 *
 *   signature, 3 bytes at offset 0:
 *     0x00   3  char[3]  "DHF"
 *
 *   then a chain of members, back to back, until end of file.  Each member is
 *   a 17-byte header immediately followed by its payload:
 *     +0x00 13  char[13] file name, NUL padded, 8.3 in practice
 *     +0x0d  4  u32 LE   payload size
 *     +0x11  n  bytes    payload, stored verbatim
 *
 * There is no member count, no central directory and no terminator: the chain
 * ends by landing exactly on end-of-file.  That exactness is what makes a
 * 3-byte magic safe to use -- a file that merely starts with "DHF" will
 * almost never have a self-consistent chain that consumes it to the last
 * byte.  Every declared size is bounded against the real file size before the
 * cursor advances, so a corrupt length cannot drive an allocation or a wrap.
 *
 * All 5 corpus samples in F:\ARC\ARC\HOG parse, for 113 members total.
 */

#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/formats/game/hog/xx_hog.h"
#include "../../common/xx_format_options.h"

#include "xxfclib/algo/store/xx_store.h"
#include "xxfclib/io/xx_io.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/strings/xx_string.h"

#include <stdio.h>
#include "xxfclib/data/xx_data.h"

#ifdef HOG
#define XX_HOG_FILE_TYPE XX_FILE_TYPE_HOG
#else
#define XX_HOG_FILE_TYPE XX_FILE_TYPE_UNKNOWN
#endif

#define XX_HOG_METHOD_STORE 0U
#define XX_HOG_MAGIC_SIZE 3
#define XX_HOG_ENTRY_SIZE 17
#define XX_HOG_NAME_SIZE 13
/* A bound on pathological input only; the real limit is that every member
 * must fit in the file, which caps the count at file_size / 17. */
#define XX_HOG_MAX_MEMBERS 1000000U

typedef struct xx_hog_member_s {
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
} xx_hog_member;

typedef struct xx_hog_stream_s {
    xx_hog_member *items;
    size_t count;
    size_t capacity;
    size_t index;
    int64_t archive_size;
} xx_hog_stream;

static void xx_hog_vtable_destroy(Abstractformat *self);

/* ------------------------------------------------------------- helpers -- */

static bool xx_hog_read_at(Abstractformat *self, int64_t offset, uint8_t *buffer, size_t size)
{
    return self && xx_format_read_exact_abs(self->device, offset, buffer, size, SIZE_MAX);
}

/* Refuse anything that would escape the extraction directory. */
static bool xx_hog_path_safe(const char *path)
{
    return xx_archive_name_policy_ok(path, XX_NAME_LEGACY_SLASH_COMPONENTS);
}

/* Build a filesystem-safe name from raw 8-bit bytes.  Backslashes become
 * path separators, everything a filesystem would object to becomes '_'. */
static char *xx_hog_make_name(const uint8_t *raw, size_t size, bool keep_path)
{
    return xx_archive_ascii_member_name(raw, size, keep_path);
}

static void xx_hog_stream_free(void *pointer)
{
    XX_ARCHIVE_STREAM_FREE_BODY(xx_hog_stream)
}

/* Grow the member vector one entry at a time.  The caller has already bounded
 * the member count against the real file size, so this cannot be driven to an
 * unbounded allocation by a small header. */
static bool xx_hog_add(xx_hog_stream *stream, const xx_hog_member *member)
{
    if (!stream || !member) return false;
    if (stream->count == stream->capacity) {
        size_t wanted = stream->capacity ? stream->capacity * 2U : 16U;
        xx_hog_member *grown;
        if (wanted > SIZE_MAX / sizeof(*grown)) return false;
        grown = (xx_hog_member *)xx_mem_realloc(stream->items, wanted * sizeof(*grown));
        if (!grown) return false;
        stream->items = grown;
        stream->capacity = wanted;
    }
    stream->items[stream->count++] = *member;
    return true;
}

/* --------------------------------------------------------------- parse -- */

static xx_hog_stream *xx_hog_parse(Abstractformat *self, xx_pd_struct *pd)
{
    xx_hog_stream *stream = NULL;
    uint8_t magic[XX_HOG_MAGIC_SIZE];
    int64_t total;
    int64_t span;
    int64_t cursor;

    if (!self || !self->device || self->base_address < 0) return NULL;
    if (pd && xx_pd_is_stopped(pd)) return NULL;
    total = xx_io_total_size(self->device);
    if (total < self->base_address) return NULL;
    span = total - self->base_address;
    /* Signature plus at least one complete member header. */
    if (span < XX_HOG_MAGIC_SIZE + XX_HOG_ENTRY_SIZE) return NULL;
    if (!xx_hog_read_at(self, self->base_address, magic, sizeof(magic))) {
        return NULL;
    }
    if (xx_rt_memcmp(magic, "DHF", XX_HOG_MAGIC_SIZE) != 0) return NULL;

    stream = (xx_hog_stream *)xx_mem_alloc(sizeof(*stream));
    if (!stream) return NULL;
    xx_mem_zero(stream, sizeof(*stream));

    cursor = XX_HOG_MAGIC_SIZE;
    while (cursor < span) {
        uint8_t entry[XX_HOG_ENTRY_SIZE];
        xx_hog_member member;
        int64_t size;

        if (pd && xx_pd_is_stopped(pd)) goto fail;
        if (stream->count >= XX_HOG_MAX_MEMBERS) goto fail;
        /* Bound the header read against the real file before it happens. */
        if (span - cursor < XX_HOG_ENTRY_SIZE) goto fail;
        if (!xx_hog_read_at(self, self->base_address + cursor, entry, sizeof(entry))) {
            goto fail;
        }
        /* The declared payload size is bounded against what is left of the
         * file before it is used to advance the cursor, so it can neither
         * overflow nor point past the end. */
        size = (int64_t)xx_data_get_u32(entry + XX_HOG_NAME_SIZE, 4, 0, false);
        if (size < 0 || size > span - cursor - XX_HOG_ENTRY_SIZE) goto fail;

        xx_mem_zero(&member, sizeof(member));
        member.name = xx_hog_make_name(entry, XX_HOG_NAME_SIZE, false);
        if (!member.name) goto fail;
        member.header_offset = self->base_address + cursor;
        member.header_size = XX_HOG_ENTRY_SIZE;
        member.data_offset = self->base_address + cursor + XX_HOG_ENTRY_SIZE;
        member.packed_size = size;
        member.unpacked_size = (uint64_t)size;
        member.method = XX_HOG_METHOD_STORE;
        if (!xx_hog_add(stream, &member)) {
            xx_str_free(member.name);
            goto fail;
        }
        cursor += XX_HOG_ENTRY_SIZE + size;
    }

    /* No terminator record exists: the chain must land exactly on EOF.  A
     * short tail means the file was not described by this table. */
    if (cursor != span || stream->count == 0U) goto fail;
    stream->archive_size = span;
    return stream;

fail:
    xx_hog_stream_free(stream);
    return NULL;
}

/* Members are stored verbatim, so "decoding" is a bounded read; the length
 * comes from offsets parse already proved lie inside the file. */
static bool xx_hog_decode(Abstractformat *self, const xx_hog_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd)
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
        if (!xx_hog_read_at(self, member->data_offset, output, (size_t)member->packed_size)) {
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

void xx_hog_init(xx_hog *archive, xx_io_device *device, int64_t base_address)
XX_ARCHIVE_INIT_BODY(archive, device, base_address, XX_ENDIAN_LITTLE, XX_HOG_FILE_TYPE,
    "application/x-descent-hog", "hog", xx_hog, archive->format.destroy = xx_hog_vtable_destroy;)

xx_hog *xx_hog_create(xx_io_device *device, int64_t base_address)
{
    xx_hog *archive = (xx_hog *)xx_mem_alloc(sizeof(*archive));

    if (!archive) return NULL;
    xx_hog_init(archive, device, base_address);
    return archive;
}

void xx_hog_destroy(xx_hog *archive)
XX_ARCHIVE_DESTROY_BODY(archive)

void xx_hog_free(xx_hog *archive)
{
    if (!archive) return;
    xx_hog_destroy(archive);
    xx_mem_free(archive);
}

static void xx_hog_vtable_destroy(Abstractformat *self)
{
    xx_hog_destroy((xx_hog *)self);
}

/* -------------------------------------------------------------- format -- */

bool xx_hog_check_is_valid(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_VALID_BODY(xx_hog_stream, xx_hog_parse, xx_hog_stream_free)
}

bool xx_hog_handle_base_info(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_HANDLE_BASE_BODY(xx_hog, xx_hog_stream, xx_hog_parse, xx_hog_stream_free)
}

int64_t xx_hog_get_format_size(Abstractformat *self, xx_pd_struct *pd)
{
    return xx_archive_size_cached(self, pd, 0, true);
}

uint64_t xx_hog_get_number_of_archive_records(Abstractformat *self, xx_pd_struct *pd)
{
    if (!self || (!self->base_info_handled && !xx_format_handle_base_info(self, pd))) {
        return 0U;
    }
    return self->is_valid ? ((xx_hog *)self)->number_of_records : 0U;
}

/* ------------------------------------------------------------- records -- */

static bool xx_hog_set_record(xx_archive_record *record, const xx_hog_member *member)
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

xx_archive_record_state *xx_hog_create_archive_records_reading(Abstractformat *self, const xx_list_s *options, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_CREATE_BODY(xx_hog_stream, xx_hog_parse, xx_hog_stream_free, xx_hog_set_record)
}

const xx_archive_record *xx_hog_get_current_archive_record(Abstractformat *self, xx_archive_record_state *state)
{
    return self && state && state->format == self && state->has_record ? &state->current_record : NULL;
}

bool xx_hog_archive_record_move_to_next(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_NEXT_BODY(xx_hog_stream, xx_hog_set_record)
}

XX_ARCHIVE_DEFINE_DECODED_UNPACK_ADAPTERS(xx_hog_unpack_current_archive_record_b14, xx_hog_stream, xx_hog_member, xx_hog_decode, xx_hog_path_safe)
bool xx_hog_unpack_current_archive_record(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    return xx_archive_unpack_decoded_legacy(self, state, &xx_hog_unpack_current_archive_record_b14_ops, pd);
}

void xx_hog_free_archive_records_reading(Abstractformat *self, xx_archive_record_state *state)
{
    (void)self;
    xx_archive_record_state_free(state);
}
