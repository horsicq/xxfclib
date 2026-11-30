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
 * Wintermute Engine DCP packages (".dcp"), versions 0x100 and 0x200.
 * Ported from XArchive's games/xwintermutedcp.cpp and cross-checked against
 * the reference reader's DCP handler (class zha, VMT 004c2458).
 *
 *   header, 128 bytes at offset 0 (132 for version 2):
 *     0x00   8  bytes    magic de ad c0 de "JUNK"
 *     0x08   4  u32 LE   version, 0x100 or 0x200
 *     ...
 *     0x7c   4  u32 LE   directory count
 *     0x80   4  u32 LE   directory offset (version 2 only; version 1 puts the
 *                        directory at 128)
 *
 *   the directory runs from that offset to end of file and is a byte stream,
 *   not a table.  It holds `directory count` groups, each:
 *     len byte + name bytes    directory name
 *     1 byte                   media / CD number, ignored
 *     4 bytes  u32 LE          file count in this directory
 *   then, per file:
 *     len byte + name bytes    file name; in version 2 every byte is XOR 0x44
 *     4 bytes  u32 LE          absolute payload offset
 *     4 bytes  u32 LE          uncompressed size
 *     4 bytes  u32 LE          compressed size, 0 when the member is stored
 *     4 (v1) / 12 (v2) bytes   timestamps and flags, ignored
 *
 * A non-zero compressed size means the payload is an RFC 1950 zlib stream;
 * zero means it is stored and the uncompressed size is also the stored size.
 *
 * Recognition is the 8-byte magic plus a version gate, and then the structural
 * requirement that the payload extents and the directory together account for
 * the file exactly -- the furthest payload end and the directory end must meet
 * end-of-file.  Every declared extent is bounded against the real file size
 * before it is recorded, and the directory blob itself is capped at 256 MB so
 * a bogus directory offset cannot ask for an unbounded read.
 *
 * All 7 corpus samples in F:\ARC\ARC\WINTERMUTE DCP parse (213 MB largest).
 */

#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/formats/game/wintermutedcp/xx_wintermutedcp.h"
#include "../../common/xx_format_options.h"

#include "xxfclib/algo/store/xx_store.h"
#include "xxfclib/io/xx_io.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/strings/xx_string.h"
#include "xxfclib/algo/deflate/xx_deflate.h"

#include <stdio.h>
#include "xxfclib/data/xx_data.h"

#ifdef WINTERMUTEDCP
#define XX_WINTERMUTEDCP_FILE_TYPE XX_FILE_TYPE_WINTERMUTEDCP
#else
#define XX_WINTERMUTEDCP_FILE_TYPE XX_FILE_TYPE_UNKNOWN
#endif

#define XX_WINTERMUTEDCP_METHOD_STORE 0U
#define XX_WINTERMUTEDCP_METHOD_ZLIB 8U
#define XX_WINTERMUTEDCP_HEADER_SIZE 128
#define XX_WINTERMUTEDCP_VERSION_1 0x100U
#define XX_WINTERMUTEDCP_VERSION_2 0x200U
#define XX_WINTERMUTEDCP_NAME_XOR 0x44U
#define XX_WINTERMUTEDCP_MAX_RECORDS 1000000U
/* The reference implementation's ceiling on the trailing directory blob. */
#define XX_WINTERMUTEDCP_MAX_DIRECTORY (256 * 1024 * 1024)
/* A compressed member's declared plain size is not bounded by the file, so it
 * gets its own ceiling rather than none at all. */
#define XX_WINTERMUTEDCP_MAX_PLAIN (1024ULL * 1024ULL * 1024ULL)

typedef struct xx_wintermutedcp_member_s {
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
} xx_wintermutedcp_member;

typedef struct xx_wintermutedcp_stream_s {
    xx_wintermutedcp_member *items;
    size_t count;
    size_t capacity;
    size_t index;
    int64_t archive_size;
} xx_wintermutedcp_stream;

static void xx_wintermutedcp_vtable_destroy(Abstractformat *self);

/* ------------------------------------------------------------- helpers -- */

static bool xx_wintermutedcp_read_at(Abstractformat *self, int64_t offset, uint8_t *buffer, size_t size)
{
    return self && xx_format_read_exact_abs(self->device, offset, buffer, size, SIZE_MAX);
}

/* Refuse anything that would escape the extraction directory. */
static bool xx_wintermutedcp_path_safe(const char *path)
{
    return xx_archive_name_policy_ok(path, XX_NAME_LEGACY_SLASH_COMPONENTS);
}

/* Build a filesystem-safe name from raw 8-bit bytes.  Backslashes become
 * path separators, everything a filesystem would object to becomes '_'. */
static char *xx_wintermutedcp_make_name(const uint8_t *raw, size_t size, bool keep_path)
{
    return xx_archive_ascii_member_name(raw, size, keep_path);
}

static void xx_wintermutedcp_stream_free(void *pointer)
{
    XX_ARCHIVE_STREAM_FREE_BODY(xx_wintermutedcp_stream)
}

/* Grow the member vector one entry at a time.  The caller has already bounded
 * the member count against the real file size, so this cannot be driven to an
 * unbounded allocation by a small header. */
static bool xx_wintermutedcp_add(xx_wintermutedcp_stream *stream, const xx_wintermutedcp_member *member)
{
    if (!stream || !member) return false;
    if (stream->count == stream->capacity) {
        size_t wanted = stream->capacity ? stream->capacity * 2U : 16U;
        xx_wintermutedcp_member *grown;
        if (wanted > SIZE_MAX / sizeof(*grown)) return false;
        grown = (xx_wintermutedcp_member *)xx_mem_realloc(stream->items, wanted * sizeof(*grown));
        if (!grown) return false;
        stream->items = grown;
        stream->capacity = wanted;
    }
    stream->items[stream->count++] = *member;
    return true;
}

/* One length-prefixed byte string out of the directory blob.  Returns the
 * span; every read is bounded against the blob it came from. */
static bool xx_wintermutedcp_take_string(const uint8_t *blob, size_t blob_size, size_t *cursor, const uint8_t **out, size_t *out_size)
{
    size_t size;

    if (!blob || !cursor || *cursor >= blob_size) return false;
    size = blob[*cursor];
    ++*cursor;
    if (size > blob_size - *cursor) return false;
    *out = blob + *cursor;
    *cursor += size;
    /* Names are stored NUL padded; the padding is not part of the name. */
    while (size != 0U && (*out)[size - 1U] == 0x00U) --size;
    *out_size = size;
    return size != 0U;
}

/* A version 2 package obfuscates every file-name byte with 0x44.  The name is
 * decoded into a scratch buffer and then normalised like any other. */
static char *xx_wintermutedcp_decode_name(const uint8_t *raw, size_t size, bool obfuscated)
{
    uint8_t *plain;
    char *name;
    size_t index;

    if (!obfuscated) return xx_wintermutedcp_make_name(raw, size, true);
    plain = (uint8_t *)xx_mem_alloc(size != 0U ? size : 1U);
    if (!plain) return NULL;
    for (index = 0U; index < size; ++index) {
        plain[index] = (uint8_t)(raw[index] ^ XX_WINTERMUTEDCP_NAME_XOR);
    }
    while (size != 0U && plain[size - 1U] == 0x00U) --size;
    name = size != 0U ? xx_wintermutedcp_make_name(plain, size, true) : NULL;
    xx_mem_free(plain);
    return name;
}

/* Join a directory name and a file name into one archive path. */
static char *xx_wintermutedcp_join(const char *directory, const char *file)
{
    if (!file) return NULL;
    if (!directory || !directory[0] || (directory[0] == '_' && !directory[1])) {
        return xx_str_dup(file);
    }
    return xx_str_concat3(directory, "/", file);
}

/* --------------------------------------------------------------- parse -- */

static xx_wintermutedcp_stream *xx_wintermutedcp_parse(Abstractformat *self, xx_pd_struct *pd)
{
    xx_wintermutedcp_stream *stream = NULL;
    uint8_t head[XX_WINTERMUTEDCP_HEADER_SIZE + 4];
    uint8_t *blob = NULL;
    char *directory_name = NULL;
    int64_t total;
    int64_t span;
    int64_t directory_offset;
    int64_t directory_size;
    int64_t archive_end;
    uint32_t version;
    uint32_t directory_count;
    uint32_t directory_index;
    uint64_t seen = 0U;
    size_t cursor = 0U;
    size_t record_size;

    if (!self || !self->device || self->base_address < 0) return NULL;
    if (pd && xx_pd_is_stopped(pd)) return NULL;
    total = xx_io_total_size(self->device);
    if (total < self->base_address) return NULL;
    span = total - self->base_address;
    if (span < (int64_t)sizeof(head)) return NULL;
    if (!xx_wintermutedcp_read_at(self, self->base_address, head, sizeof(head))) {
        return NULL;
    }
    if (xx_rt_memcmp(head,
                     "\xde\xad\xc0\xde"
                     "JUNK",
                     8U) != 0)
        return NULL;

    version = xx_data_get_u32(head + 8, 4, 0, false);
    directory_count = xx_data_get_u32(head + 124, 4, 0, false);
    if ((version != XX_WINTERMUTEDCP_VERSION_1 && version != XX_WINTERMUTEDCP_VERSION_2) || directory_count == 0U || directory_count > XX_WINTERMUTEDCP_MAX_RECORDS) {
        return NULL;
    }
    record_size = version == XX_WINTERMUTEDCP_VERSION_2 ? 24U : 16U;

    directory_offset = XX_WINTERMUTEDCP_HEADER_SIZE;
    if (version == XX_WINTERMUTEDCP_VERSION_2) {
        directory_offset = (int64_t)xx_data_get_u32(head + 128, 4, 0, false);
    }
    if (directory_offset < XX_WINTERMUTEDCP_HEADER_SIZE || directory_offset >= span) {
        return NULL;
    }
    /* The directory blob is read whole, so it is capped before allocation. */
    directory_size = span - directory_offset;
    if (directory_size > XX_WINTERMUTEDCP_MAX_DIRECTORY) return NULL;
    blob = (uint8_t *)xx_mem_alloc((size_t)directory_size);
    if (!blob) return NULL;
    if (!xx_wintermutedcp_read_at(self, self->base_address + directory_offset, blob, (size_t)directory_size)) {
        goto fail;
    }

    stream = (xx_wintermutedcp_stream *)xx_mem_alloc(sizeof(*stream));
    if (!stream) goto fail;
    xx_mem_zero(stream, sizeof(*stream));
    archive_end = directory_offset;

    for (directory_index = 0U; directory_index < directory_count; ++directory_index) {
        const uint8_t *raw;
        size_t raw_size;
        uint32_t file_count;
        uint32_t file_index;

        if (pd && xx_pd_is_stopped(pd)) goto fail;
        if (!xx_wintermutedcp_take_string(blob, (size_t)directory_size, &cursor, &raw, &raw_size)) {
            goto fail;
        }
        /* One media byte plus the little-endian file count. */
        if ((size_t)directory_size - cursor < 5U) goto fail;
        file_count = xx_data_get_u32(blob + cursor + 1U, 4, 0, false);
        cursor += 5U;
        if (file_count > XX_WINTERMUTEDCP_MAX_RECORDS || seen + file_count > XX_WINTERMUTEDCP_MAX_RECORDS) {
            goto fail;
        }
        seen += file_count;

        xx_str_free(directory_name);
        directory_name = xx_wintermutedcp_make_name(raw, raw_size, true);
        if (!directory_name) goto fail;

        for (file_index = 0U; file_index < file_count; ++file_index) {
            const uint8_t *record;
            char *file_name;
            xx_wintermutedcp_member member;
            int64_t data_offset;
            uint64_t plain_size;
            uint64_t packed_size;
            uint64_t stored_size;

            if (pd && xx_pd_is_stopped(pd)) goto fail;
            if (!xx_wintermutedcp_take_string(blob, (size_t)directory_size, &cursor, &raw, &raw_size)) {
                goto fail;
            }
            if ((size_t)directory_size - cursor < record_size) goto fail;
            record = blob + cursor;
            data_offset = (int64_t)xx_data_get_u32(record, 4, 0, false);
            plain_size = (uint64_t)xx_data_get_u32(record + 4, 4, 0, false);
            packed_size = (uint64_t)xx_data_get_u32(record + 8, 4, 0, false);
            stored_size = packed_size != 0U ? packed_size : plain_size;

            xx_mem_zero(&member, sizeof(member));
            member.header_offset = self->base_address + directory_offset + (int64_t)cursor;
            member.header_size = (int64_t)record_size;
            cursor += record_size;

            /* Bound the payload against the real file before recording it,
             * and give the compressed plain size its own ceiling because the
             * file size does not bound it. */
            if (stored_size > (uint64_t)INT64_MAX || data_offset < 0 || data_offset > span || (int64_t)stored_size > span - data_offset ||
                plain_size > XX_WINTERMUTEDCP_MAX_PLAIN) {
                goto fail;
            }

            file_name = xx_wintermutedcp_decode_name(raw, raw_size, version == XX_WINTERMUTEDCP_VERSION_2);
            if (!file_name) goto fail;
            member.name = xx_wintermutedcp_join(directory_name, file_name);
            xx_str_free(file_name);
            if (!member.name) goto fail;

            member.data_offset = self->base_address + data_offset;
            member.packed_size = (int64_t)stored_size;
            member.unpacked_size = plain_size;
            member.method = packed_size != 0U ? XX_WINTERMUTEDCP_METHOD_ZLIB : XX_WINTERMUTEDCP_METHOD_STORE;
            if (!xx_wintermutedcp_add(stream, &member)) {
                xx_str_free(member.name);
                goto fail;
            }
            if (data_offset + (int64_t)stored_size > archive_end) {
                archive_end = data_offset + (int64_t)stored_size;
            }
        }
    }

    if (directory_offset + (int64_t)cursor > archive_end) {
        archive_end = directory_offset + (int64_t)cursor;
    }
    /* The payloads and the directory together must account for the file
     * exactly; that exactness is what rules out a spliced or truncated
     * package that still carries the right magic. */
    if (stream->count == 0U || archive_end != span) goto fail;

    xx_str_free(directory_name);
    xx_mem_free(blob);
    stream->archive_size = span;
    return stream;

fail:
    xx_str_free(directory_name);
    if (blob) xx_mem_free(blob);
    xx_wintermutedcp_stream_free(stream);
    return NULL;
}

/* Stored members are a bounded read; compressed ones are a zlib stream whose
 * plain length the directory records, so a short or long decode is an error
 * rather than something to guess around. */
static bool xx_wintermutedcp_decode(Abstractformat *self, const xx_wintermutedcp_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd)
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
    if (member->method == XX_WINTERMUTEDCP_METHOD_STORE) {
        if ((uint64_t)member->packed_size != member->unpacked_size) {
            return false;
        }
        if (member->packed_size == 0) return true;
        plain = (uint8_t *)xx_mem_alloc((size_t)member->packed_size);
        if (!plain) return false;
        if (!xx_wintermutedcp_read_at(self, member->data_offset, plain, (size_t)member->packed_size)) {
            xx_mem_free(plain);
            return false;
        }
        *out = plain;
        *out_size = (size_t)member->packed_size;
        return true;
    }
    if (member->packed_size == 0) return false;
    packed = (uint8_t *)xx_mem_alloc((size_t)member->packed_size);
    plain = (uint8_t *)xx_mem_alloc(member->unpacked_size != 0U ? (size_t)member->unpacked_size : 1U);
    if (!packed || !plain || !xx_wintermutedcp_read_at(self, member->data_offset, packed, (size_t)member->packed_size) ||
        !xx_zlib_stream_decode_memory(packed, (size_t)member->packed_size, plain, (size_t)member->unpacked_size, &written) || written != member->unpacked_size) {
        xx_mem_free(packed);
        xx_mem_free(plain);
        return false;
    }
    xx_mem_free(packed);
    *out = plain;
    *out_size = written;
    return true;
}

/* ---------------------------------------------------------- lifecycle --- */

void xx_wintermutedcp_init(xx_wintermutedcp *archive, xx_io_device *device, int64_t base_address)
XX_ARCHIVE_INIT_BODY(archive, device, base_address, XX_ENDIAN_LITTLE, XX_WINTERMUTEDCP_FILE_TYPE,
    "application/x-wintermute-dcp", "dcp", xx_wintermutedcp, archive->format.destroy = xx_wintermutedcp_vtable_destroy;)

xx_wintermutedcp *xx_wintermutedcp_create(xx_io_device *device, int64_t base_address)
{
    xx_wintermutedcp *archive = (xx_wintermutedcp *)xx_mem_alloc(sizeof(*archive));

    if (!archive) return NULL;
    xx_wintermutedcp_init(archive, device, base_address);
    return archive;
}

void xx_wintermutedcp_destroy(xx_wintermutedcp *archive)
XX_ARCHIVE_DESTROY_BODY(archive)

void xx_wintermutedcp_free(xx_wintermutedcp *archive)
{
    if (!archive) return;
    xx_wintermutedcp_destroy(archive);
    xx_mem_free(archive);
}

static void xx_wintermutedcp_vtable_destroy(Abstractformat *self)
{
    xx_wintermutedcp_destroy((xx_wintermutedcp *)self);
}

/* -------------------------------------------------------------- format -- */

bool xx_wintermutedcp_check_is_valid(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_VALID_BODY(xx_wintermutedcp_stream, xx_wintermutedcp_parse, xx_wintermutedcp_stream_free)
}

bool xx_wintermutedcp_handle_base_info(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_HANDLE_BASE_BODY(xx_wintermutedcp, xx_wintermutedcp_stream, xx_wintermutedcp_parse, xx_wintermutedcp_stream_free)
}

int64_t xx_wintermutedcp_get_format_size(Abstractformat *self, xx_pd_struct *pd)
{
    return xx_archive_size_cached(self, pd, 0, true);
}

uint64_t xx_wintermutedcp_get_number_of_archive_records(Abstractformat *self, xx_pd_struct *pd)
{
    if (!self || (!self->base_info_handled && !xx_format_handle_base_info(self, pd))) {
        return 0U;
    }
    return self->is_valid ? ((xx_wintermutedcp *)self)->number_of_records : 0U;
}

/* ------------------------------------------------------------- records -- */

static bool xx_wintermutedcp_set_record(xx_archive_record *record, const xx_wintermutedcp_member *member)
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

xx_archive_record_state *xx_wintermutedcp_create_archive_records_reading(Abstractformat *self, const xx_list_s *options, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_CREATE_BODY(xx_wintermutedcp_stream, xx_wintermutedcp_parse, xx_wintermutedcp_stream_free, xx_wintermutedcp_set_record)
}

const xx_archive_record *xx_wintermutedcp_get_current_archive_record(Abstractformat *self, xx_archive_record_state *state)
{
    return self && state && state->format == self && state->has_record ? &state->current_record : NULL;
}

bool xx_wintermutedcp_archive_record_move_to_next(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_NEXT_BODY(xx_wintermutedcp_stream, xx_wintermutedcp_set_record)
}

XX_ARCHIVE_DEFINE_DECODED_UNPACK_ADAPTERS(xx_wintermutedcp_unpack_current_archive_record_b14, xx_wintermutedcp_stream, xx_wintermutedcp_member, xx_wintermutedcp_decode, xx_wintermutedcp_path_safe)
bool xx_wintermutedcp_unpack_current_archive_record(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    return xx_archive_unpack_decoded_legacy(self, state, &xx_wintermutedcp_unpack_current_archive_record_b14_ops, pd);
}

void xx_wintermutedcp_free_archive_records_reading(Abstractformat *self, xx_archive_record_state *state)
{
    (void)self;
    xx_archive_record_state_free(state);
}
