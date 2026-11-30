#include "../../xx_archive_reader_common.h"
#include "../../xx_archive_unpack_helpers.h"
#include "../../xx_archive_reader_templates.h"
#include "../../xx_archive_record_helpers.h"
#include "../../xx_archive_name_policy.h"
#include "../../xx_format_io_helpers.h"
/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * CRUSH archives.
 *
 *   header, 0x1a bytes:
 *     +0x00  "CRUSH v1"
 *     +0x08  '.'
 *     +0x09  u8 minor version
 *     +0x0a  0x0a 0x1a 0x00
 *     +0x10  u16 LE number of directories (< 0x100)
 *     +0x12  u16 LE number of members (> 1)
 *     +0x14  u16 LE, must be zero
 *     +0x16  u32 LE offset of the entry table
 *
 *   entry table, one 0x18-byte entry per member:
 *     +0x00  u8 directory index, 0 for "no directory"
 *     +0x02  u16 LE DOS time
 *     +0x04  u16 LE DOS date
 *     +0x06  u32 LE stored size
 *     +0x0a  name, 12 bytes, NUL padded only when shorter
 *
 *   directory name pool: the entry table is immediately followed by one
 *   NUL-terminated path per directory, back to back. The end of the last one
 *   is the end of the archive proper.
 *
 * There are no per-member data offsets. The payload sits between the header
 * and the table, and each member starts where the previous one ended, so a
 * single wrong size does not corrupt one member -- it shifts every member
 * after it. That is why a member that does not fit is fatal rather than
 * skippable: there is nothing left to salvage behind it.
 *
 * The banner is what carries the format: eight signature bytes plus the four
 * fixed punctuation bytes ('.', LF, SUB, NUL) and the zero u16 at 0x14. The
 * SUB is the DOS "type the archive" guard and the NUL at 0x0c terminates the
 * banner as a C string; together they are the only thing standing between
 * this reader and any file that happens to begin with the word CRUSH.
 *
 * A directory index is stored one greater than the slot it names, so that
 * zero can mean "none"; reading it as a plain index puts every member one
 * directory too far down the pool.
 */

#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/formats/archive/cru/xx_cru.h"
#include "../../common/xx_format_options.h"

#include "xxfclib/algo/store/xx_store.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/strings/xx_string.h"

#include <stdio.h>
#include "xxfclib/data/xx_data.h"

#define XX_CRU_COPY_CHUNK (64 * 1024)

typedef struct xx_cru_member_s {
    char *name;
    int64_t header_offset;
    int64_t header_size;
    int64_t data_offset;
    int64_t compressed_size;
    int64_t uncompressed_size;
    uint32_t method;
    uint64_t timestamp;
    bool is_folder;
} xx_cru_member;

typedef struct xx_cru_stream_s {
    xx_cru_member *items;
    size_t count;
    size_t index;
    int64_t archive_size;
} xx_cru_stream;

static void xx_cru_vtable_destroy(Abstractformat *self);

/* ------------------------------------------------------------- helpers -- */

static bool xx_cru_read_at(Abstractformat *self, int64_t offset, uint8_t *buffer, size_t size)
{
    return xx_format_read_exact_abs(self ? self->device : NULL, offset, buffer, size, SIZE_MAX);
}

static bool xx_cru_range_within(int64_t total, int64_t offset, int64_t size)
{
    return offset >= 0 && size >= 0 && offset <= total && size <= total - offset;
}

/* Refuse anything that would escape the extraction directory. */
static bool xx_cru_path_safe(const char *name)
{
    return xx_archive_name_policy_ok(name, XX_NAME_LEGACY_SLASH_PARENT);
}

static void xx_cru_stream_free(void *pointer)
{
    XX_ARCHIVE_STREAM_FREE_BODY(xx_cru_stream)
}

/* Append a member, taking ownership of @p name. */
static bool xx_cru_add(xx_cru_stream *stream, const xx_cru_member *member)
{
    xx_cru_member *grown = (xx_cru_member *)xx_mem_realloc(stream->items, sizeof(*grown) * (stream->count + 1U));

    if (!grown) return false;
    stream->items = grown;
    stream->items[stream->count++] = *member;
    return true;
}

/* Every member is stored verbatim, so extraction is a bounded copy. */
static bool xx_cru_decode(Abstractformat *self, const xx_cru_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd)
{
    uint8_t *buffer;

    *out = NULL;
    *out_size = 0U;
    if (member->compressed_size < 0 || (uint64_t)member->compressed_size > (uint64_t)SIZE_MAX) {
        return false;
    }
    buffer = (uint8_t *)xx_mem_alloc(member->compressed_size != 0 ? (size_t)member->compressed_size : 1U);
    if (!buffer) return false;
    if (member->compressed_size != 0 && ((pd && xx_pd_is_stopped(pd)) || !xx_cru_read_at(self, member->data_offset, buffer, (size_t)member->compressed_size))) {
        xx_mem_free(buffer);
        return false;
    }
    *out = buffer;
    *out_size = (size_t)member->compressed_size;
    return true;
}

#define XX_CRU_HEADER_SIZE 0x1A
#define XX_CRU_ENTRY_SIZE 0x18
#define XX_CRU_NAME_SIZE 12
#define XX_CRU_MAX_MEMBERS 100000
#define XX_CRU_MAX_DIRECTORIES 0x100
#define XX_CRU_MAX_PATH_SIZE 4096

static const uint8_t XX_CRU_SIGNATURE[8] = {'C', 'R', 'U', 'S', 'H', ' ', 'v', '1'};

static xx_cru_stream *xx_cru_parse(Abstractformat *self, xx_pd_struct *pd)
{
    xx_cru_stream *stream = NULL;
    uint8_t *table = NULL;
    char *directories[XX_CRU_MAX_DIRECTORIES];
    uint8_t header[XX_CRU_HEADER_SIZE];
    char path[XX_CRU_MAX_PATH_SIZE + 1];
    char full[XX_CRU_MAX_PATH_SIZE + XX_CRU_NAME_SIZE + 1];
    int64_t total;
    int64_t span;
    int64_t table_offset;
    int64_t table_size;
    int64_t offset;
    int64_t data_offset;
    int64_t archive_size;
    int directory_count;
    int member_count;
    int index;

    if (!self || !self->device || self->base_address < 0) return NULL;
    total = xx_io_total_size(self->device);
    if (total < self->base_address) return NULL;
    span = total - self->base_address;
    if (span < XX_CRU_HEADER_SIZE) return NULL;
    if (!xx_cru_read_at(self, self->base_address, header, sizeof(header))) {
        return NULL;
    }
    /* The banner is the whole of the format's identity: the eight signature
     * bytes alone match any file that opens with the word CRUSH, so the four
     * fixed bytes after it -- the '.' before the minor version, and the
     * LF/SUB/NUL that close the banner for DOS TYPE -- have to be checked
     * too. Loosen this and every text file starting "CRUSH v1" is an
     * archive. */
    if (xx_rt_memcmp(header, XX_CRU_SIGNATURE, sizeof(XX_CRU_SIGNATURE)) != 0 || header[8] != '.' || header[10] != 0x0AU || header[11] != 0x1AU || header[12] != 0U) {
        return NULL;
    }

    directory_count = (int)xx_data_get_u16(header + 0x10, 2, 0, false);
    member_count = (int)xx_data_get_u16(header + 0x12, 2, 0, false);
    /* Reserved, and observed zero in every writer: the second structural
     * guard behind the banner. */
    if (xx_data_get_u16(header + 0x14, 2, 0, false) != 0U) return NULL;
    if (directory_count >= XX_CRU_MAX_DIRECTORIES) return NULL;
    /* A single-member archive is not produced by this format, and rejecting
     * it costs nothing while removing a whole class of accidental match. */
    if (member_count <= 1 || member_count > XX_CRU_MAX_MEMBERS) return NULL;

    table_offset = (int64_t)(int32_t)xx_data_get_u32(header + 0x16, 4, 0, false);
    /* The table cannot start inside the header it is announced from. */
    if (table_offset < XX_CRU_HEADER_SIZE) return NULL;
    table_size = (int64_t)member_count * XX_CRU_ENTRY_SIZE;
    if (!xx_cru_range_within(span, table_offset, table_size)) return NULL;

    xx_mem_zero(directories, sizeof(directories));

    stream = (xx_cru_stream *)xx_mem_alloc(sizeof(*stream));
    if (!stream) return NULL;
    xx_mem_zero(stream, sizeof(*stream));

    table = (uint8_t *)xx_mem_alloc((size_t)table_size);
    if (!table) goto fail;
    if (!xx_cru_read_at(self, self->base_address + table_offset, table, (size_t)table_size)) {
        goto fail;
    }

    /* The directory paths follow the table with no count or length prefix of
     * their own; the only way to find the n-th is to walk the terminators. */
    offset = table_offset + table_size;
    for (index = 0; index < directory_count; ++index) {
        size_t length = 0U;
        size_t start = 0U;
        char *stored;

        if (pd && xx_pd_is_stopped(pd)) goto fail;
        for (;;) {
            uint8_t byte;

            if (offset >= span) goto fail;
            if (length >= XX_CRU_MAX_PATH_SIZE) goto fail;
            if (!xx_cru_read_at(self, self->base_address + offset, &byte, 1U)) {
                goto fail;
            }
            ++offset;
            if (byte == 0U) break;
            /* Stored paths are DOS 8.3 text; a control byte here means the
             * pool is not a pool and the walk is running through payload. */
            if (byte < 0x20U || byte > 0x7EU) goto fail;
            path[length++] = (char)byte;
        }
        path[length] = '\0';
        /* "X:\..." loses its drive and root separator. The reference drops
         * four characters flat rather than parsing the path, and a path of
         * exactly "X:\" therefore becomes empty. */
        if (length >= 3U && path[1] == ':') {
            start = (length >= 4U) ? 4U : length;
        }
        stored = xx_str_dup(path + start);
        if (!stored) goto fail;
        directories[index] = stored;
    }

    /* Everything up to the end of the name pool belongs to the archive; the
     * payload may still push this further down. */
    archive_size = offset;

    data_offset = XX_CRU_HEADER_SIZE;
    for (index = 0; index < member_count; ++index) {
        const uint8_t *entry = table + (int64_t)index * XX_CRU_ENTRY_SIZE;
        xx_cru_member member;
        int64_t size;
        int directory_index;
        size_t name_length = 0U;
        size_t prefix_length = 0U;
        size_t i;

        if (pd && xx_pd_is_stopped(pd)) goto fail;
        directory_index = (int)entry[0];
        size = (int64_t)(int32_t)xx_data_get_u32(entry + 6, 4, 0, false);
        if (size < 0) goto fail;
        /* Sizes are the only thing positioning the payload, so a member that
         * runs past the end invalidates every member after it as well. */
        if (!xx_cru_range_within(span, data_offset, size)) goto fail;

        while (name_length < XX_CRU_NAME_SIZE && entry[0x0A + name_length] != 0U) {
            ++name_length;
        }
        if (name_length == 0U) goto fail;
        for (i = 0U; i < name_length; ++i) {
            if (entry[0x0A + i] < 0x20U || entry[0x0A + i] > 0x7EU) goto fail;
        }

        /* Stored one greater than the slot, so that zero can mean "no
         * directory"; an index past the pool is treated as none, matching
         * the reference rather than rejecting the archive. */
        if (directory_index > 0 && (directory_index - 1) < directory_count) {
            const char *prefix = directories[directory_index - 1];
            prefix_length = xx_rt_strlen(prefix);
            for (i = 0U; i < prefix_length; ++i) full[i] = prefix[i];
        }
        /* The stored path already carries its own trailing separator. */
        for (i = 0U; i < name_length; ++i) {
            full[prefix_length + i] = (char)entry[0x0A + i];
        }
        full[prefix_length + name_length] = '\0';

        xx_mem_zero(&member, sizeof(member));
        member.name = xx_str_dup(full);
        if (!member.name) goto fail;
        member.header_offset = self->base_address + table_offset + (int64_t)index * XX_CRU_ENTRY_SIZE;
        member.header_size = XX_CRU_ENTRY_SIZE;
        member.data_offset = self->base_address + data_offset;
        member.compressed_size = size;
        member.uncompressed_size = size;
        member.timestamp = (uint64_t)xx_data_get_u16(entry + 2, 2, 0, false) | ((uint64_t)xx_data_get_u16(entry + 4, 2, 0, false) << 16);
        if (!xx_cru_add(stream, &member)) {
            xx_str_free(member.name);
            goto fail;
        }

        data_offset += size;
    }

    if (stream->count == 0U) goto fail;
    if (data_offset > archive_size) archive_size = data_offset;
    stream->archive_size = archive_size < span ? archive_size : span;

    xx_mem_free(table);
    for (index = 0; index < XX_CRU_MAX_DIRECTORIES; ++index) {
        xx_str_free(directories[index]);
    }
    return stream;

fail:
    xx_mem_free(table);
    for (index = 0; index < XX_CRU_MAX_DIRECTORIES; ++index) {
        xx_str_free(directories[index]);
    }
    xx_cru_stream_free(stream);
    return NULL;
}

/* ---------------------------------------------------------- lifecycle --- */

void xx_cru_init(xx_cru *archive, xx_io_device *device, int64_t base_address)
XX_ARCHIVE_INIT_BODY(archive, device, base_address, XX_ENDIAN_LITTLE, XX_FILE_TYPE_CRU,
    "application/x-crush", "cru", xx_cru, archive->format.destroy = xx_cru_vtable_destroy;)

xx_cru *xx_cru_create(xx_io_device *device, int64_t base_address)
{
    xx_cru *archive = (xx_cru *)xx_mem_alloc(sizeof(*archive));

    if (!archive) return NULL;
    xx_cru_init(archive, device, base_address);
    return archive;
}

void xx_cru_destroy(xx_cru *archive)
XX_ARCHIVE_DESTROY_BODY(archive)

void xx_cru_free(xx_cru *archive)
XX_ARCHIVE_FREE_BODY(archive, xx_cru_destroy)

static void xx_cru_vtable_destroy(Abstractformat *self)
{
    xx_cru_destroy((xx_cru *)self);
}

/* -------------------------------------------------------------- format -- */

bool xx_cru_check_is_valid(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_VALID_BODY(xx_cru_stream, xx_cru_parse, xx_cru_stream_free)
}

bool xx_cru_handle_base_info(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_HANDLE_BASE_BODY(xx_cru, xx_cru_stream, xx_cru_parse, xx_cru_stream_free)
}

int64_t xx_cru_get_format_size(Abstractformat *self, xx_pd_struct *pd)
{
    return xx_archive_size_cached(self, pd, 0, true);
}

uint64_t xx_cru_get_number_of_archive_records(Abstractformat *self, xx_pd_struct *pd)
{
    if (!self || (!self->base_info_handled && !xx_format_handle_base_info(self, pd))) {
        return 0U;
    }
    return self->is_valid ? ((xx_cru *)self)->number_of_records : 0U;
}

/* ------------------------------------------------------------- records -- */

static bool xx_cru_set_record(xx_archive_record *record, const xx_cru_member *member)
{
    const xx_archive_record_fields fields = {
        member->name,
        member->header_offset, member->header_size, member->data_offset,
        member->compressed_size,
        (uint64_t)member->uncompressed_size,
        member->method,
        member->timestamp, 0U, member->is_folder, false
    };
    return xx_archive_record_from_fields(record, &fields, XX_RECORD_TIMESTAMP | XX_RECORD_DOS_WORDS);
}

xx_archive_record_state *xx_cru_create_archive_records_reading(Abstractformat *self, const xx_list_s *options, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_CREATE_BODY(xx_cru_stream, xx_cru_parse, xx_cru_stream_free, xx_cru_set_record)
}

const xx_archive_record *xx_cru_get_current_archive_record(Abstractformat *self, xx_archive_record_state *state)
{
    return self && state && state->format == self && state->has_record ? &state->current_record : NULL;
}

bool xx_cru_archive_record_move_to_next(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_NEXT_BODY(xx_cru_stream, xx_cru_set_record)
}

XX_ARCHIVE_DEFINE_DECODED_UNPACK_ADAPTERS(xx_cru_unpack_current_archive_record_b14, xx_cru_stream, xx_cru_member, xx_cru_decode, xx_cru_path_safe)
bool xx_cru_unpack_current_archive_record(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    return xx_archive_unpack_decoded_legacy(self, state, &xx_cru_unpack_current_archive_record_b14_ops, pd);
}

void xx_cru_free_archive_records_reading(Abstractformat *self, xx_archive_record_state *state)
{
    (void)self;
    xx_archive_record_state_free(state);
}
