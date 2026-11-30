#include "../../xx_archive_reader_common.h"
#include "../../xx_archive_unpack_helpers.h"
#include "../../xx_archive_reader_templates.h"
#include "../../xx_archive_record_helpers.h"
#include "../../xx_archive_name_policy.h"
#include "../../xx_format_io_helpers.h"
/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * DPK4 archives.
 *
 *   header, 0x10 bytes:
 *     0x00  "DPK4", 4 bytes
 *     0x04  i32 LE total size - the length of the file itself
 *     0x08  i32 LE directory size, in bytes
 *     0x0c  i32 LE member count
 *
 *   directory at 0x10, `directory size` bytes, entries packed back to back.
 *   Entries are VARIABLE length: the record size covers the fixed part and
 *   the name, so the next entry starts `record size` bytes on rather than at
 *   a fixed stride.
 *
 *   entry, at least 0x10 bytes:
 *     0x00  i32 LE record size, >= 0x10, includes these 0x10 bytes
 *     0x04  i32 LE uncompressed size
 *     0x08  i32 LE compressed size
 *     0x0c  i32 LE data offset, from the start of the file
 *     0x10  name, (record size - 0x10) bytes, padded with NULs
 *
 * There is no method field. A member whose compressed size equals its
 * uncompressed size is stored; any other member is a zlib (RFC 1950) stream.
 * That is a derivation, not a stored value, so this reader synthesises a
 * method number: 0 for stored, 8 for zlib-wrapped Deflate, matching the
 * numbering every other container in the library uses.
 *
 * Member data lives after the directory and may be ordered freely, so the
 * archive ends at the furthest member end rather than at the last entry.
 *
 * The header's own total-size field is the format's only real self-check:
 * "DPK4" is four bytes and cheap to hit by accident, but four bytes that
 * also happen to spell the file's exact length are not.
 */

#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/formats/archive/dpk/xx_dpk.h"
#include "../../common/xx_format_options.h"

#include "xxfclib/algo/store/xx_store.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/strings/xx_string.h"
#include "xxfclib/algo/deflate/xx_deflate.h"

#include <stdio.h>
#include "xxfclib/data/xx_data.h"

#define XX_DPK_COPY_CHUNK (64 * 1024)

typedef struct xx_dpk_member_s {
    char *name;
    int64_t header_offset;
    int64_t header_size;
    int64_t data_offset;
    int64_t compressed_size;
    int64_t uncompressed_size;
    uint32_t method;
    uint64_t timestamp;
    bool is_folder;
} xx_dpk_member;

typedef struct xx_dpk_stream_s {
    xx_dpk_member *items;
    size_t count;
    size_t index;
    int64_t archive_size;
} xx_dpk_stream;

static void xx_dpk_vtable_destroy(Abstractformat *self);

/* ------------------------------------------------------------- helpers -- */

static bool xx_dpk_read_at(Abstractformat *self, int64_t offset, uint8_t *buffer, size_t size)
{
    return xx_format_read_exact_abs(self ? self->device : NULL, offset, buffer, size, SIZE_MAX);
}

static bool xx_dpk_range_within(int64_t total, int64_t offset, int64_t size)
{
    return offset >= 0 && size >= 0 && offset <= total && size <= total - offset;
}

/* Refuse anything that would escape the extraction directory. */
static bool xx_dpk_path_safe(const char *name)
{
    return xx_archive_name_policy_ok(name, XX_NAME_LEGACY_SLASH_PARENT);
}

static void xx_dpk_stream_free(void *pointer)
{
    XX_ARCHIVE_STREAM_FREE_BODY(xx_dpk_stream)
}

/* Append a member, taking ownership of @p name. */
static bool xx_dpk_add(xx_dpk_stream *stream, const xx_dpk_member *member)
{
    xx_dpk_member *grown = (xx_dpk_member *)xx_mem_realloc(stream->items, sizeof(*grown) * (stream->count + 1U));

    if (!grown) return false;
    stream->items = grown;
    stream->items[stream->count++] = *member;
    return true;
}

#define XX_DPK_HEADER_SIZE 0x10
#define XX_DPK_ENTRY_MIN_SIZE 0x10
#define XX_DPK_ENTRY_STRIDE 0x14
#define XX_DPK_MAX_MEMBERS 100000
#define XX_DPK_MAX_DIRECTORY_SIZE 0x1000000
#define XX_DPK_MAX_NAME_FIELD 0x400
#define XX_DPK_METHOD_STORE 0U
#define XX_DPK_METHOD_ZLIB 8U
#define XX_DPK_MAX_DECODED (256 * 1024 * 1024)

/* Forward declarations: the parse and the decode
 * call into each other's helpers. */
static xx_dpk_stream *xx_dpk_parse(Abstractformat *self, xx_pd_struct *pd);
static bool xx_dpk_decode(Abstractformat *self, const xx_dpk_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd);

/* Not a stride - entries are variable length. It is the average entry size
 * the count bound is measured against. */
/* The name is whatever the record size leaves over. Bounding the field keeps
 * a corrupt record size from asking for a multi-megabyte name; real DPK
 * records carry a path, not padding. */

static xx_dpk_stream *xx_dpk_parse(Abstractformat *self, xx_pd_struct *pd)
{
    static const uint8_t magic[4] = {'D', 'P', 'K', '4'};
    xx_dpk_stream *stream;
    uint8_t header[XX_DPK_HEADER_SIZE];
    uint8_t entry[XX_DPK_ENTRY_MIN_SIZE];
    uint8_t name_field[XX_DPK_MAX_NAME_FIELD];
    int64_t total;
    int64_t span;
    int64_t declared_size;
    int64_t directory_size;
    int64_t count;
    int64_t index;
    int64_t position;
    int64_t left;
    int64_t archive_end;

    if (!self || !self->device || self->base_address < 0) return NULL;
    total = xx_io_total_size(self->device);
    if (total < self->base_address) return NULL;
    span = total - self->base_address;
    if (span < XX_DPK_HEADER_SIZE) return NULL;
    if (!xx_dpk_read_at(self, self->base_address, header, sizeof(header))) {
        return NULL;
    }
    if (xx_rt_memcmp(header, magic, sizeof(magic)) != 0) return NULL;

    /* Signed on purpose throughout: a field with the top bit set is corrupt,
     * not a two-gigabyte quantity. */
    declared_size = (int64_t)(int32_t)xx_data_get_u32(header + 4, 4, 0, false);
    directory_size = (int64_t)(int32_t)xx_data_get_u32(header + 8, 4, 0, false);
    count = (int64_t)(int32_t)xx_data_get_u32(header + 0x0c, 4, 0, false);

    /* THE defence against a false positive: the header carries the length of
     * the file it sits in, so a stray "DPK4" only survives if the next four
     * bytes also spell the exact span. Loosening this to "<= span" or
     * dropping it turns this reader into a four-byte magic match. */
    if (declared_size != span) return NULL;
    if (directory_size <= 0 || directory_size > XX_DPK_MAX_DIRECTORY_SIZE) {
        return NULL;
    }
    if (count <= 0 || count > XX_DPK_MAX_MEMBERS) return NULL;
    /* Entries are variable length, so the directory cannot be indexed; this
     * bounds the count by what the directory could possibly hold. Written as
     * a division so nothing overflows. */
    if (count > directory_size / XX_DPK_ENTRY_STRIDE) return NULL;
    if (!xx_dpk_range_within(span, XX_DPK_HEADER_SIZE, directory_size)) {
        return NULL;
    }

    stream = (xx_dpk_stream *)xx_mem_alloc(sizeof(*stream));
    if (!stream) return NULL;
    xx_mem_zero(stream, sizeof(*stream));

    archive_end = XX_DPK_HEADER_SIZE + directory_size;
    position = 0;
    left = directory_size;

    for (index = 0; index < count; ++index) {
        xx_dpk_member member;
        char *name;
        int64_t entry_offset;
        int64_t record_size;
        int64_t uncompressed_size;
        int64_t compressed_size;
        int64_t data_offset;
        int64_t name_size;
        int64_t cursor;

        if (pd && xx_pd_is_stopped(pd)) goto fail;
        if (left < XX_DPK_ENTRY_MIN_SIZE) goto fail;

        entry_offset = XX_DPK_HEADER_SIZE + position;
        if (!xx_dpk_read_at(self, self->base_address + entry_offset, entry, sizeof(entry))) {
            goto fail;
        }

        record_size = (int64_t)(int32_t)xx_data_get_u32(entry, 4, 0, false);
        /* The record size is what advances the cursor; a record smaller than
         * the fixed part, or larger than the directory remainder, would walk
         * the loop off the directory (or never advance it at all). */
        if (record_size < XX_DPK_ENTRY_MIN_SIZE || record_size > left) {
            goto fail;
        }

        uncompressed_size = (int64_t)(int32_t)xx_data_get_u32(entry + 4, 4, 0, false);
        compressed_size = (int64_t)(int32_t)xx_data_get_u32(entry + 8, 4, 0, false);
        data_offset = (int64_t)(int32_t)xx_data_get_u32(entry + 0x0c, 4, 0, false);
        if (uncompressed_size < 0 || compressed_size < 0 || data_offset < 0) {
            goto fail;
        }
        /* A member extending past EOF is a rejection, not a truncated read. */
        if (!xx_dpk_range_within(span, data_offset, compressed_size)) {
            goto fail;
        }

        name_size = record_size - XX_DPK_ENTRY_MIN_SIZE;
        if (name_size > XX_DPK_MAX_NAME_FIELD) goto fail;
        if (name_size > 0) {
            if (!xx_dpk_read_at(self, self->base_address + entry_offset + XX_DPK_ENTRY_MIN_SIZE, name_field, (size_t)name_size)) {
                goto fail;
            }
            /* The field is NUL padded to the record size rather than NUL
             * terminated, so the name is what is left after the padding. */
            while (name_size > 0 && name_field[name_size - 1] == 0U) {
                --name_size;
            }
        }
        if (name_size <= 0) goto fail;
        for (cursor = 0; cursor < name_size; ++cursor) {
            /* DPK names are plain Latin-1 paths; a field that is not printable
             * ASCII is misparsed data rather than a name. */
            if (name_field[cursor] < 0x20U || name_field[cursor] > 0x7EU) {
                goto fail;
            }
        }
        name = (char *)xx_mem_alloc((size_t)name_size + 1U);
        if (!name) goto fail;
        for (cursor = 0; cursor < name_size; ++cursor) {
            name[cursor] = (char)name_field[cursor];
        }
        name[name_size] = '\0';
        if (!xx_dpk_path_safe(name)) {
            xx_str_free(name);
            goto fail;
        }

        xx_mem_zero(&member, sizeof(member));
        member.name = name;
        member.header_offset = self->base_address + entry_offset;
        member.header_size = record_size;
        member.data_offset = self->base_address + data_offset;
        member.compressed_size = compressed_size;
        member.uncompressed_size = uncompressed_size;
        /* No method field exists: equal sizes mean stored, anything else is
         * a zlib stream. Recorded as 0 / 8 so a listing shows the method the
         * decode switch will actually use. */
        member.method = (compressed_size == uncompressed_size) ? XX_DPK_METHOD_STORE : XX_DPK_METHOD_ZLIB;
        if (!xx_dpk_add(stream, &member)) {
            xx_str_free(name);
            goto fail;
        }

        /* Members need not follow the directory in order, so the archive ends
         * at the furthest extent seen, not at the last entry. */
        if (data_offset + compressed_size > archive_end) {
            archive_end = data_offset + compressed_size;
        }

        left -= record_size;
        position += record_size;
    }

    if (stream->count == 0U) goto fail;
    stream->archive_size = (archive_end < span) ? archive_end : span;
    return stream;

fail:
    xx_dpk_stream_free(stream);
    return NULL;
}

/* DPK records no method number, so parse derives one: a member whose two
 * sizes agree is stored, anything else is a zlib stream. */
/* A member's uncompressed size is attacker-controlled; refuse rather than
 * attempt an allocation the container merely claims to need. */

static bool xx_dpk_decode(Abstractformat *self, const xx_dpk_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd)
{
    uint8_t *packed = NULL;
    uint8_t *plain = NULL;
    size_t written = 0U;

    *out = NULL;
    *out_size = 0U;
    if (!self || !member) return false;
    if (member->compressed_size < 0 || member->uncompressed_size < 0) {
        return false;
    }
    if (member->uncompressed_size > (int64_t)XX_DPK_MAX_DECODED || member->compressed_size > (int64_t)XX_DPK_MAX_DECODED) {
        return false;
    }
    if ((uint64_t)member->uncompressed_size > (uint64_t)SIZE_MAX || (uint64_t)member->compressed_size > (uint64_t)SIZE_MAX) {
        return false;
    }
    if (pd && xx_pd_is_stopped(pd)) return false;

    if (member->method == XX_DPK_METHOD_STORE) {
        /* Stored means the two sizes agree; a member claiming STORE with
         * unequal sizes is malformed, not a short copy to be papered over. */
        if (member->compressed_size != member->uncompressed_size) return false;
        plain = (uint8_t *)xx_mem_alloc(member->uncompressed_size != 0 ? (size_t)member->uncompressed_size : 1U);
        if (!plain) return false;
        if (member->uncompressed_size != 0 && !xx_dpk_read_at(self, member->data_offset, plain, (size_t)member->uncompressed_size)) {
            xx_mem_free(plain);
            return false;
        }
        if (pd && xx_pd_is_stopped(pd)) {
            xx_mem_free(plain);
            return false;
        }
        *out = plain;
        *out_size = (size_t)member->uncompressed_size;
        return true;
    }

    /* Any method this reader does not implement fails here: treating an
     * unknown method as stored produces garbage that looks like data. */
    if (member->method != XX_DPK_METHOD_ZLIB) return false;

    /* A zlib stream is a 2-byte header plus at least one Deflate byte. */
    if (member->compressed_size < 3) return false;
    packed = (uint8_t *)xx_mem_alloc((size_t)member->compressed_size);
    if (!packed) return false;
    if (!xx_dpk_read_at(self, member->data_offset, packed, (size_t)member->compressed_size)) {
        xx_mem_free(packed);
        return false;
    }
    if (pd && xx_pd_is_stopped(pd)) {
        xx_mem_free(packed);
        return false;
    }
    if (!xx_zlib_stream_header_is_valid(packed, (size_t)member->compressed_size)) {
        xx_mem_free(packed);
        return false;
    }

    plain = (uint8_t *)xx_mem_alloc(member->uncompressed_size != 0 ? (size_t)member->uncompressed_size : 1U);
    if (!plain) {
        xx_mem_free(packed);
        return false;
    }
    if (!xx_zlib_stream_decode_memory(packed, (size_t)member->compressed_size, plain, (size_t)member->uncompressed_size, &written)) {
        xx_mem_free(plain);
        xx_mem_free(packed);
        return false;
    }
    xx_mem_free(packed);
    /* Exactly the promised length or nothing: a partially decoded member
     * reported as success is the one failure the caller cannot detect. */
    if (written != (size_t)member->uncompressed_size) {
        xx_mem_free(plain);
        return false;
    }
    *out = plain;
    *out_size = written;
    return true;
}

/* ---------------------------------------------------------- lifecycle --- */

void xx_dpk_init(xx_dpk *archive, xx_io_device *device, int64_t base_address)
XX_ARCHIVE_INIT_BODY(archive, device, base_address, XX_ENDIAN_LITTLE, XX_FILE_TYPE_DPK,
    "application/x-dpk", "dpk", xx_dpk, archive->format.destroy = xx_dpk_vtable_destroy;)

xx_dpk *xx_dpk_create(xx_io_device *device, int64_t base_address)
{
    xx_dpk *archive = (xx_dpk *)xx_mem_alloc(sizeof(*archive));

    if (!archive) return NULL;
    xx_dpk_init(archive, device, base_address);
    return archive;
}

void xx_dpk_destroy(xx_dpk *archive)
XX_ARCHIVE_DESTROY_BODY(archive)

void xx_dpk_free(xx_dpk *archive)
XX_ARCHIVE_FREE_BODY(archive, xx_dpk_destroy)

static void xx_dpk_vtable_destroy(Abstractformat *self)
{
    xx_dpk_destroy((xx_dpk *)self);
}

/* -------------------------------------------------------------- format -- */

bool xx_dpk_check_is_valid(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_VALID_BODY(xx_dpk_stream, xx_dpk_parse, xx_dpk_stream_free)
}

bool xx_dpk_handle_base_info(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_HANDLE_BASE_BODY(xx_dpk, xx_dpk_stream, xx_dpk_parse, xx_dpk_stream_free)
}

int64_t xx_dpk_get_format_size(Abstractformat *self, xx_pd_struct *pd)
{
    return xx_archive_size_cached(self, pd, 0, true);
}

uint64_t xx_dpk_get_number_of_archive_records(Abstractformat *self, xx_pd_struct *pd)
{
    if (!self || (!self->base_info_handled && !xx_format_handle_base_info(self, pd))) {
        return 0U;
    }
    return self->is_valid ? ((xx_dpk *)self)->number_of_records : 0U;
}

/* ------------------------------------------------------------- records -- */

static bool xx_dpk_set_record(xx_archive_record *record, const xx_dpk_member *member)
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

xx_archive_record_state *xx_dpk_create_archive_records_reading(Abstractformat *self, const xx_list_s *options, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_CREATE_BODY(xx_dpk_stream, xx_dpk_parse, xx_dpk_stream_free, xx_dpk_set_record)
}

const xx_archive_record *xx_dpk_get_current_archive_record(Abstractformat *self, xx_archive_record_state *state)
{
    return self && state && state->format == self && state->has_record ? &state->current_record : NULL;
}

bool xx_dpk_archive_record_move_to_next(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_NEXT_BODY(xx_dpk_stream, xx_dpk_set_record)
}

XX_ARCHIVE_DEFINE_DECODED_UNPACK_ADAPTERS(xx_dpk_unpack_current_archive_record_b14, xx_dpk_stream, xx_dpk_member, xx_dpk_decode, xx_dpk_path_safe)
bool xx_dpk_unpack_current_archive_record(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    return xx_archive_unpack_decoded_legacy(self, state, &xx_dpk_unpack_current_archive_record_b14_ops, pd);
}

void xx_dpk_free_archive_records_reading(Abstractformat *self, xx_archive_record_state *state)
{
    (void)self;
    xx_archive_record_state_free(state);
}
