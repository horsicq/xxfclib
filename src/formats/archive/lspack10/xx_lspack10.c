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
 * LSPack 1.0 archives (".LSP"), the Clarion-era packer.  XArchive has no
 * module for this one.  The layout was recovered from the reference reader's "LSPack 10"
 * handler -- class zza, VMT 005fb008, recognition predicate
 * decompiled/functions/005f/005fba10.c, which tail-calls
 * decompiled/functions/005f/005fb080.c -- and then confirmed against the
 * corpus, where every member decodes to its declared size with a matching
 * CRC32.
 *
 *   there is no archive-level header; the file is a chain of members, each a
 *   40-byte header followed by three variable parts.  The header is ZIP's
 *   local file header with a different signature and ten extra bytes:
 *     0x00   4  bytes    magic 'F' 'L' 0x03 0x04
 *     0x04   2  u16 LE   version, 10
 *     0x06   2  u16 LE   flags
 *     0x08   2  u16 LE   method: 2 is raw Deflate
 *     0x0a   4  u32 LE   DOS packed date/time
 *     0x0e   4  u32 LE   CRC32 of the plaintext
 *     0x12   4  i32 LE   compressed size
 *     0x16   4  i32 LE   uncompressed size
 *     0x1a   2  u16 LE   zero
 *     0x1c   2  u16 LE   zero
 *     0x1e   2  u16 LE   zero
 *     0x20   4  u32 LE   zero
 *     0x24   2  u16 LE   file-name length, never zero
 *     0x26   2  u16 LE   directory-path length
 *   then the file name, then the backslash-separated directory path, then the
 *   compressed payload.
 *
 * The reference reader's predicate is exactly: the magic; both size fields non-negative; the
 * four reserved fields at 0x1a, 0x1c, 0x1e and 0x20 all zero; and a non-zero
 * name length.  This reader keeps all of that, applies it to EVERY member
 * rather than just the first, and additionally requires the chain to land
 * exactly on end of file -- that exactness is what makes a four-byte magic
 * safe here.
 *
 * Payloads are raw Deflate (method 2) and are verified against both the
 * header's uncompressed size and its CRC32.  Method 0 is accepted as stored,
 * where the two size fields must agree; every other method is rejected rather
 * than guessed at.
 *
 * All 5 corpus samples in F:\ARC\ARC\LSPACK 10 parse, for 19 members, and
 * every one of them decodes with a matching CRC32.
 */

#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/formats/archive/lspack10/xx_lspack10.h"
#include "../../common/xx_format_options.h"

#include "xxfclib/algo/store/xx_store.h"
#include "xxfclib/io/xx_io.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/strings/xx_string.h"
#include "xxfclib/algo/crc/xx_crc.h"
#include "xxfclib/algo/deflate/xx_deflate.h"

#include <stdio.h>
#include "xxfclib/data/xx_data.h"

#ifdef LSPACK10
#define XX_LSPACK10_FILE_TYPE XX_FILE_TYPE_LSPACK10
#else
#define XX_LSPACK10_FILE_TYPE XX_FILE_TYPE_UNKNOWN
#endif

#define XX_LSPACK10_METHOD_STORE 0U
#define XX_LSPACK10_METHOD_DEFLATE 2U
#define XX_LSPACK10_HEADER_SIZE 40
#define XX_LSPACK10_MAX_MEMBERS 1000000U
/* A compressed member's plain size is not bounded by the file, so it gets its
 * own ceiling rather than none at all. */
#define XX_LSPACK10_MAX_PLAIN (1024ULL * 1024ULL * 1024ULL)

typedef struct xx_lspack10_member_s {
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
} xx_lspack10_member;

typedef struct xx_lspack10_stream_s {
    xx_lspack10_member *items;
    size_t count;
    size_t capacity;
    size_t index;
    int64_t archive_size;
} xx_lspack10_stream;

static void xx_lspack10_vtable_destroy(Abstractformat *self);

/* ------------------------------------------------------------- helpers -- */

static bool xx_lspack10_read_at(Abstractformat *self, int64_t offset, uint8_t *buffer, size_t size)
{
    return self && xx_format_read_exact_abs(self->device, offset, buffer, size, SIZE_MAX);
}

/* Refuse anything that would escape the extraction directory. */
static bool xx_lspack10_path_safe(const char *path)
{
    return xx_archive_name_policy_ok(path, XX_NAME_LEGACY_SLASH_COMPONENTS);
}

/* Build a filesystem-safe name from raw 8-bit bytes.  Backslashes become
 * path separators, everything a filesystem would object to becomes '_'. */
static char *xx_lspack10_make_name(const uint8_t *raw, size_t size, bool keep_path)
{
    return xx_archive_ascii_member_name(raw, size, keep_path);
}

static void xx_lspack10_stream_free(void *pointer)
{
    XX_ARCHIVE_STREAM_FREE_BODY(xx_lspack10_stream)
}

/* Grow the member vector one entry at a time.  The caller has already bounded
 * the member count against the real file size, so this cannot be driven to an
 * unbounded allocation by a small header. */
static bool xx_lspack10_add(xx_lspack10_stream *stream, const xx_lspack10_member *member)
{
    if (!stream || !member) return false;
    if (stream->count == stream->capacity) {
        size_t wanted = stream->capacity ? stream->capacity * 2U : 16U;
        xx_lspack10_member *grown;
        if (wanted > SIZE_MAX / sizeof(*grown)) return false;
        grown = (xx_lspack10_member *)xx_mem_realloc(stream->items, wanted * sizeof(*grown));
        if (!grown) return false;
        stream->items = grown;
        stream->capacity = wanted;
    }
    stream->items[stream->count++] = *member;
    return true;
}

/* The header splits a member's path into a base name and a backslash
 * separated directory; the archive path is the two joined back together. */
static char *xx_lspack10_member_path(const uint8_t *name, size_t name_size, const uint8_t *path, size_t path_size)
{
    uint8_t *joined;
    char *result;

    if (name_size > SIZE_MAX - path_size) return NULL;
    joined = (uint8_t *)xx_mem_alloc(name_size + path_size + 1U);
    if (!joined) return NULL;
    if (path_size != 0U) xx_mem_copy(joined, path, path_size);
    if (name_size != 0U) xx_mem_copy(joined + path_size, name, name_size);
    result = xx_lspack10_make_name(joined, path_size + name_size, true);
    xx_mem_free(joined);
    return result;
}

/* --------------------------------------------------------------- parse -- */

static xx_lspack10_stream *xx_lspack10_parse(Abstractformat *self, xx_pd_struct *pd)
{
    xx_lspack10_stream *stream = NULL;
    uint8_t *names = NULL;
    int64_t total;
    int64_t span;
    int64_t cursor;

    if (!self || !self->device || self->base_address < 0) return NULL;
    if (pd && xx_pd_is_stopped(pd)) return NULL;
    total = xx_io_total_size(self->device);
    if (total < self->base_address) return NULL;
    span = total - self->base_address;
    if (span < XX_LSPACK10_HEADER_SIZE + 1) return NULL;

    stream = (xx_lspack10_stream *)xx_mem_alloc(sizeof(*stream));
    if (!stream) return NULL;
    xx_mem_zero(stream, sizeof(*stream));

    cursor = 0;
    while (cursor < span) {
        uint8_t header[XX_LSPACK10_HEADER_SIZE];
        xx_lspack10_member member;
        uint32_t method;
        uint32_t name_size;
        uint32_t path_size;
        int64_t packed;
        int64_t plain;
        int64_t variable;

        if (pd && xx_pd_is_stopped(pd)) goto fail;
        if (stream->count >= XX_LSPACK10_MAX_MEMBERS) goto fail;
        if (span - cursor < XX_LSPACK10_HEADER_SIZE) goto fail;
        if (!xx_lspack10_read_at(self, self->base_address + cursor, header, sizeof(header))) {
            goto fail;
        }
        /* The magic repeats on every member, not just the first; that is what
         * makes a truncated or spliced chain fail closed. */
        if (header[0] != 'F' || header[1] != 'L' || header[2] != 0x03U || header[3] != 0x04U) {
            goto fail;
        }
        /* The reference reader's reserved-field gate, applied to every member. */
        if (xx_data_get_u16(header + 0x1a, 2, 0, false) != 0U || xx_data_get_u16(header + 0x1c, 2, 0, false) != 0U || xx_data_get_u16(header + 0x1e, 2, 0, false) != 0U ||
            xx_data_get_u32(header + 0x20, 4, 0, false) != 0U) {
            goto fail;
        }

        method = xx_data_get_u16(header + 8, 2, 0, false);
        packed = (int64_t)(int32_t)xx_data_get_u32(header + 0x12, 4, 0, false);
        plain = (int64_t)(int32_t)xx_data_get_u32(header + 0x16, 4, 0, false);
        name_size = xx_data_get_u16(header + 0x24, 2, 0, false);
        path_size = xx_data_get_u16(header + 0x26, 2, 0, false);
        if (packed < 0 || plain < 0 || name_size == 0U) goto fail;
        if (method != XX_LSPACK10_METHOD_STORE && method != XX_LSPACK10_METHOD_DEFLATE) {
            goto fail;
        }
        if (method == XX_LSPACK10_METHOD_STORE && packed != plain) goto fail;
        if ((uint64_t)plain > XX_LSPACK10_MAX_PLAIN) goto fail;

        /* The names and the payload are bounded against what is left of the
         * file before either is read or the cursor advances. */
        variable = (int64_t)name_size + (int64_t)path_size;
        if (variable > span - cursor - XX_LSPACK10_HEADER_SIZE) goto fail;
        if (packed > span - cursor - XX_LSPACK10_HEADER_SIZE - variable) {
            goto fail;
        }

        names = (uint8_t *)xx_mem_alloc((size_t)variable);
        if (!names) goto fail;
        if (!xx_lspack10_read_at(self, self->base_address + cursor + XX_LSPACK10_HEADER_SIZE, names, (size_t)variable)) {
            goto fail;
        }

        xx_mem_zero(&member, sizeof(member));
        member.name = xx_lspack10_member_path(names, (size_t)name_size, names + name_size, (size_t)path_size);
        xx_mem_free(names);
        names = NULL;
        if (!member.name) goto fail;
        member.header_offset = self->base_address + cursor;
        member.header_size = XX_LSPACK10_HEADER_SIZE + variable;
        member.data_offset = self->base_address + cursor + member.header_size;
        member.packed_size = packed;
        member.unpacked_size = (uint64_t)plain;
        member.method = method;
        member.crc32 = xx_data_get_u32(header + 0x0e, 4, 0, false);
        member.has_crc = true;
        if (!xx_lspack10_add(stream, &member)) {
            xx_str_free(member.name);
            goto fail;
        }
        cursor += member.header_size + packed;
    }

    /* There is no terminator: the chain ends by landing exactly on EOF. */
    if (cursor != span || stream->count == 0U) goto fail;
    stream->archive_size = span;
    return stream;

fail:
    if (names) xx_mem_free(names);
    xx_lspack10_stream_free(stream);
    return NULL;
}

/* Method 2 is raw Deflate; method 0 is stored.  Either way the header's
 * uncompressed size and CRC32 are the anchors, and a decode that misses
 * either is an error rather than a result to publish. */
static bool xx_lspack10_decode(Abstractformat *self, const xx_lspack10_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd)
{
    uint8_t *packed = NULL;
    uint8_t *plain = NULL;
    size_t written = 0U;

    *out = NULL;
    *out_size = 0U;
    if (!self || !member || member->packed_size < 0) return false;
    if (pd && xx_pd_is_stopped(pd)) return false;
    if (member->unpacked_size > (uint64_t)SIZE_MAX || (uint64_t)member->packed_size > (uint64_t)SIZE_MAX) {
        return false;
    }
    if (member->packed_size != 0) {
        packed = (uint8_t *)xx_mem_alloc((size_t)member->packed_size);
        if (!packed) return false;
        if (!xx_lspack10_read_at(self, member->data_offset, packed, (size_t)member->packed_size)) {
            xx_mem_free(packed);
            return false;
        }
    }
    if (member->method == XX_LSPACK10_METHOD_STORE) {
        if ((uint64_t)member->packed_size != member->unpacked_size) {
            xx_mem_free(packed);
            return false;
        }
        plain = packed;
        packed = NULL;
        written = (size_t)member->unpacked_size;
    } else {
        plain = (uint8_t *)xx_mem_alloc(member->unpacked_size != 0U ? (size_t)member->unpacked_size : 1U);
        if (!plain || !xx_deflate_decompress_memory(packed, (size_t)member->packed_size, plain, (size_t)member->unpacked_size, &written, false) ||
            written != member->unpacked_size) {
            xx_mem_free(packed);
            xx_mem_free(plain);
            return false;
        }
        xx_mem_free(packed);
    }
    if (member->has_crc && xx_crc32_calc(0U, plain, written) != member->crc32) {
        xx_mem_free(plain);
        return false;
    }
    *out = plain;
    *out_size = written;
    return true;
}

/* ---------------------------------------------------------- lifecycle --- */

void xx_lspack10_init(xx_lspack10 *archive, xx_io_device *device, int64_t base_address)
XX_ARCHIVE_INIT_BODY(archive, device, base_address, XX_ENDIAN_LITTLE, XX_LSPACK10_FILE_TYPE,
    "application/x-lspack", "lsp", xx_lspack10, archive->format.destroy = xx_lspack10_vtable_destroy;)

xx_lspack10 *xx_lspack10_create(xx_io_device *device, int64_t base_address)
{
    xx_lspack10 *archive = (xx_lspack10 *)xx_mem_alloc(sizeof(*archive));

    if (!archive) return NULL;
    xx_lspack10_init(archive, device, base_address);
    return archive;
}

void xx_lspack10_destroy(xx_lspack10 *archive)
XX_ARCHIVE_DESTROY_BODY(archive)

void xx_lspack10_free(xx_lspack10 *archive)
XX_ARCHIVE_FREE_BODY(archive, xx_lspack10_destroy)

static void xx_lspack10_vtable_destroy(Abstractformat *self)
{
    xx_lspack10_destroy((xx_lspack10 *)self);
}

/* -------------------------------------------------------------- format -- */

bool xx_lspack10_check_is_valid(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_VALID_BODY(xx_lspack10_stream, xx_lspack10_parse, xx_lspack10_stream_free)
}

bool xx_lspack10_handle_base_info(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_HANDLE_BASE_BODY(xx_lspack10, xx_lspack10_stream, xx_lspack10_parse, xx_lspack10_stream_free)
}

int64_t xx_lspack10_get_format_size(Abstractformat *self, xx_pd_struct *pd)
{
    return xx_archive_size_cached(self, pd, 0, true);
}

uint64_t xx_lspack10_get_number_of_archive_records(Abstractformat *self, xx_pd_struct *pd)
{
    if (!self || (!self->base_info_handled && !xx_format_handle_base_info(self, pd))) {
        return 0U;
    }
    return self->is_valid ? ((xx_lspack10 *)self)->number_of_records : 0U;
}

/* ------------------------------------------------------------- records -- */

static bool xx_lspack10_set_record(xx_archive_record *record, const xx_lspack10_member *member)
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

xx_archive_record_state *xx_lspack10_create_archive_records_reading(Abstractformat *self, const xx_list_s *options, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_CREATE_BODY(xx_lspack10_stream, xx_lspack10_parse, xx_lspack10_stream_free, xx_lspack10_set_record)
}

const xx_archive_record *xx_lspack10_get_current_archive_record(Abstractformat *self, xx_archive_record_state *state)
{
    return self && state && state->format == self && state->has_record ? &state->current_record : NULL;
}

bool xx_lspack10_archive_record_move_to_next(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_NEXT_BODY(xx_lspack10_stream, xx_lspack10_set_record)
}

XX_ARCHIVE_DEFINE_DECODED_UNPACK_ADAPTERS(xx_lspack10_unpack_current_archive_record_b14, xx_lspack10_stream, xx_lspack10_member, xx_lspack10_decode, xx_lspack10_path_safe)
bool xx_lspack10_unpack_current_archive_record(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    return xx_archive_unpack_decoded_legacy(self, state, &xx_lspack10_unpack_current_archive_record_b14_ops, pd);
}

void xx_lspack10_free_archive_records_reading(Abstractformat *self, xx_archive_record_state *state)
{
    (void)self;
    xx_archive_record_state_free(state);
}
