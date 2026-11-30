#include "../../xx_archive_reader_common.h"
#include "../../xx_archive_unpack_helpers.h"
#include "../../xx_archive_reader_templates.h"
#include "../../xx_archive_record_helpers.h"
#include "../../xx_archive_name_policy.h"
#include "../../xx_format_io_helpers.h"
/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * KRML resource archives (game data, usually named *.eng / *.rus).
 *
 * Header (6 bytes, little-endian):
 *   0x00  char[4]   "KRML" magic
 *   0x04  uint16    number of directory records (1..65535)
 *
 * Directory: <count> records of 21 bytes each, starting at 0x06.
 *   +0x00 char[13]  member name, NUL-padded; the last byte is always forced
 *                   to NUL, so 12 characters is the real ceiling
 *   +0x0d int32     absolute file offset of the member data
 *   +0x11 int32     member size in bytes
 *
 * Member data follows the directory; every member is stored (no compression)
 * and the format carries no timestamp, no checksum and no folder flag.
 */

#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/formats/game/krml/xx_krml.h"
#include "../../common/xx_format_options.h"

#include "xxfclib/algo/store/xx_store.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/strings/xx_string.h"

#include <stdio.h>
#include "xxfclib/data/xx_data.h"

#define XX_KRML_COPY_CHUNK (64 * 1024)

typedef struct xx_krml_member_s {
    char *name;
    int64_t header_offset;
    int64_t header_size;
    int64_t data_offset;
    int64_t compressed_size;
    int64_t uncompressed_size;
    uint32_t method;
    uint64_t timestamp;
    bool is_folder;
} xx_krml_member;

typedef struct xx_krml_stream_s {
    xx_krml_member *items;
    size_t count;
    size_t index;
    int64_t archive_size;
} xx_krml_stream;

static void xx_krml_vtable_destroy(Abstractformat *self);

/* ------------------------------------------------------------- helpers -- */

static bool xx_krml_read_at(Abstractformat *self, int64_t offset, uint8_t *buffer, size_t size)
{
    return xx_format_read_exact_abs(self ? self->device : NULL, offset, buffer, size, SIZE_MAX);
}

static bool xx_krml_range_within(int64_t total, int64_t offset, int64_t size)
{
    return offset >= 0 && size >= 0 && offset <= total && size <= total - offset;
}

/* Refuse anything that would escape the extraction directory. */
static bool xx_krml_path_safe(const char *name)
{
    return xx_archive_name_policy_ok(name, XX_NAME_LEGACY_SLASH_PARENT);
}

static void xx_krml_stream_free(void *pointer)
{
    XX_ARCHIVE_STREAM_FREE_BODY(xx_krml_stream)
}

/* Append a member, taking ownership of @p name. */
static bool xx_krml_add(xx_krml_stream *stream, const xx_krml_member *member)
{
    xx_krml_member *grown = (xx_krml_member *)xx_mem_realloc(stream->items, sizeof(*grown) * (stream->count + 1U));

    if (!grown) return false;
    stream->items = grown;
    stream->items[stream->count++] = *member;
    return true;
}

/* Every member is stored verbatim, so extraction is a bounded copy. */
static bool xx_krml_decode(Abstractformat *self, const xx_krml_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd)
{
    uint8_t *buffer;

    *out = NULL;
    *out_size = 0U;
    if (member->compressed_size < 0 || (uint64_t)member->compressed_size > (uint64_t)SIZE_MAX) {
        return false;
    }
    buffer = (uint8_t *)xx_mem_alloc(member->compressed_size != 0 ? (size_t)member->compressed_size : 1U);
    if (!buffer) return false;
    if (member->compressed_size != 0 && ((pd && xx_pd_is_stopped(pd)) || !xx_krml_read_at(self, member->data_offset, buffer, (size_t)member->compressed_size))) {
        xx_mem_free(buffer);
        return false;
    }
    *out = buffer;
    *out_size = (size_t)member->compressed_size;
    return true;
}

#define XX_KRML_MAX_MEMBERS 65535
#define XX_KRML_HEADER_SIZE 6
#define XX_KRML_RECORD_SIZE 21
#define XX_KRML_NAME_SIZE 13

/* The 32-bit offset/size fields are signed in the original reader: a value with
 * the top bit set is a malformed record, not a 2GB+ one. */
static int64_t xx_krml_i32(const uint8_t *data)
{
    uint32_t value = xx_data_get_u32(data, 4, 0, false);
    if (value & 0x80000000u) {
        return (int64_t)value - (int64_t)0x100000000LL;
    }
    return (int64_t)value;
}

/* Names live in a fixed 13-byte slot, so there is no length field to sanity
 * check; the character set is the only thing that distinguishes a real
 * directory from random bytes that happen to follow a 4-byte magic. */
static bool xx_krml_name_valid(const char *name)
{
    size_t index;
    size_t length;

    length = xx_rt_strlen(name);
    if (length == 0) {
        return false;
    }
    for (index = 0; index < length; index++) {
        uint8_t character = (uint8_t)name[index];
        if ((character < 0x20) || (character > 0x7e)) {
            return false;
        }
        /* Path separators and shell wildcards never occur in a real member
         * name and would make extraction an arbitrary-write primitive. */
        if ((character == '"') || (character == '*') || (character == '<') || (character == '>') || (character == '?') || (character == '|') || (character == ':') ||
            (character == '\\') || (character == '/')) {
            return false;
        }
    }
    return true;
}

static xx_krml_stream *xx_krml_parse(Abstractformat *self, xx_pd_struct *pd)
{
    xx_krml_stream *stream = NULL;
    uint8_t header[XX_KRML_HEADER_SIZE];
    uint8_t record[XX_KRML_RECORD_SIZE];
    char name[XX_KRML_NAME_SIZE];
    xx_krml_member member;
    int64_t total;
    int64_t span;
    int64_t directory_size;
    int64_t data_start;
    int64_t archive_size;
    int64_t record_offset;
    int64_t data_offset;
    int64_t size;
    int64_t end;
    int64_t index;
    int64_t count;
    size_t position;

    if (!self || !self->device || self->base_address < 0) return NULL;
    total = xx_io_total_size(self->device);
    if (total < self->base_address) return NULL;
    span = total - self->base_address;
    if (span < (XX_KRML_HEADER_SIZE + XX_KRML_RECORD_SIZE)) {
        return NULL;
    }
    if (!xx_krml_read_at(self, self->base_address, header, sizeof(header))) {
        return NULL;
    }
    if (xx_rt_memcmp(header, "KRML", 4) != 0) {
        return NULL;
    }
    count = (int64_t)xx_data_get_u16(header + 4, 2, 0, false);
    /* An empty directory is not a degenerate-but-valid archive here: the
     * original rejects it, and accepting it would make "KRML\0\0" a match. */
    if ((count <= 0) || (count > XX_KRML_MAX_MEMBERS)) {
        return NULL;
    }

    directory_size = count * XX_KRML_RECORD_SIZE;
    if (!xx_krml_range_within(span, XX_KRML_HEADER_SIZE, directory_size)) {
        return NULL;
    }
    data_start = XX_KRML_HEADER_SIZE + directory_size;
    archive_size = data_start;

    stream = (xx_krml_stream *)xx_mem_alloc(sizeof(xx_krml_stream));
    if (!stream) {
        return NULL;
    }
    xx_mem_zero(stream, sizeof(xx_krml_stream));

    for (index = 0; index < count; index++) {
        if (pd && xx_pd_is_stopped(pd)) {
            goto fail;
        }
        record_offset = XX_KRML_HEADER_SIZE + index * XX_KRML_RECORD_SIZE;
        if (!xx_krml_read_at(self, self->base_address + record_offset, record, sizeof(record))) {
            goto fail;
        }

        /* The stored name is NUL-padded, but the last slot byte is forced to
         * NUL by the writer, so a full 13-character name cannot exist. */
        for (position = 0; position < (XX_KRML_NAME_SIZE - 1); position++) {
            name[position] = (char)record[position];
        }
        name[XX_KRML_NAME_SIZE - 1] = 0;
        for (position = 0; position < XX_KRML_NAME_SIZE; position++) {
            if (name[position] == 0) {
                break;
            }
        }
        name[position] = 0;
        if (!xx_krml_name_valid(name)) {
            goto fail;
        }

        data_offset = xx_krml_i32(record + 13);
        size = xx_krml_i32(record + 17);
        if ((data_offset < 0) || (size < 0)) {
            goto fail;
        }

        /* This is the format's real signature. A 4-byte magic plus a 16-bit
         * count is far too weak on its own; requiring the FIRST record to point
         * exactly at the end of the directory ties the count, the record width
         * and the payload together, so a false positive would have to get all
         * three consistent by accident. Do not relax this to ">=". */
        if (index == 0) {
            if (data_offset != data_start) {
                goto fail;
            }
        } else if (data_offset < data_start) {
            goto fail;
        }
        if (!xx_krml_range_within(span, data_offset, size)) {
            goto fail;
        }

        end = data_offset + size;
        if (end > archive_size) {
            archive_size = end;
        }

        xx_mem_zero(&member, sizeof(member));
        member.name = xx_str_dup(name);
        if (!member.name) {
            goto fail;
        }
        member.header_offset = record_offset;
        member.header_size = XX_KRML_RECORD_SIZE;
        member.data_offset = data_offset;
        member.compressed_size = size;
        member.uncompressed_size = size;
        member.method = 0; /* stored: the directory has no method field */
        member.timestamp = 0;
        member.is_folder = false;
        if (!xx_krml_add(stream, &member)) {
            xx_str_free(member.name);
            goto fail;
        }
    }

    if (stream->count == 0) {
        goto fail;
    }
    stream->archive_size = archive_size;
    return stream;

fail:
    xx_krml_stream_free(stream);
    return NULL;
}

/* ---------------------------------------------------------- lifecycle --- */

void xx_krml_init(xx_krml *archive, xx_io_device *device, int64_t base_address)
XX_ARCHIVE_INIT_BODY(archive, device, base_address, XX_ENDIAN_LITTLE, XX_FILE_TYPE_KRML,
    "application/x-krml", "eng", xx_krml, archive->format.destroy = xx_krml_vtable_destroy;)

xx_krml *xx_krml_create(xx_io_device *device, int64_t base_address)
{
    xx_krml *archive = (xx_krml *)xx_mem_alloc(sizeof(*archive));

    if (!archive) return NULL;
    xx_krml_init(archive, device, base_address);
    return archive;
}

void xx_krml_destroy(xx_krml *archive)
XX_ARCHIVE_DESTROY_BODY(archive)

void xx_krml_free(xx_krml *archive)
{
    if (!archive) return;
    xx_krml_destroy(archive);
    xx_mem_free(archive);
}

static void xx_krml_vtable_destroy(Abstractformat *self)
{
    xx_krml_destroy((xx_krml *)self);
}

/* -------------------------------------------------------------- format -- */

bool xx_krml_check_is_valid(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_VALID_BODY(xx_krml_stream, xx_krml_parse, xx_krml_stream_free)
}

bool xx_krml_handle_base_info(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_HANDLE_BASE_BODY(xx_krml, xx_krml_stream, xx_krml_parse, xx_krml_stream_free)
}

int64_t xx_krml_get_format_size(Abstractformat *self, xx_pd_struct *pd)
{
    return xx_archive_size_cached(self, pd, 0, true);
}

uint64_t xx_krml_get_number_of_archive_records(Abstractformat *self, xx_pd_struct *pd)
{
    if (!self || (!self->base_info_handled && !xx_format_handle_base_info(self, pd))) {
        return 0U;
    }
    return self->is_valid ? ((xx_krml *)self)->number_of_records : 0U;
}

/* ------------------------------------------------------------- records -- */

static bool xx_krml_set_record(xx_archive_record *record, const xx_krml_member *member)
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

xx_archive_record_state *xx_krml_create_archive_records_reading(Abstractformat *self, const xx_list_s *options, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_CREATE_BODY(xx_krml_stream, xx_krml_parse, xx_krml_stream_free, xx_krml_set_record)
}

const xx_archive_record *xx_krml_get_current_archive_record(Abstractformat *self, xx_archive_record_state *state)
{
    return self && state && state->format == self && state->has_record ? &state->current_record : NULL;
}

bool xx_krml_archive_record_move_to_next(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_NEXT_BODY(xx_krml_stream, xx_krml_set_record)
}

XX_ARCHIVE_DEFINE_DECODED_UNPACK_ADAPTERS(xx_krml_unpack_current_archive_record_b14, xx_krml_stream, xx_krml_member, xx_krml_decode, xx_krml_path_safe)
bool xx_krml_unpack_current_archive_record(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    return xx_archive_unpack_decoded_legacy(self, state, &xx_krml_unpack_current_archive_record_b14_ops, pd);
}

void xx_krml_free_archive_records_reading(Abstractformat *self, xx_archive_record_state *state)
{
    (void)self;
    xx_archive_record_state_free(state);
}
