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
 * AGIS archives (".AGS", ".IB&").  A direct port of XArchive's
 * games/xagis.cpp, cross-checked against the reference reader's AGIS handler (class jpa,
 * VMT 0054bd88).
 *
 *   there is no archive-level header; the file is a chain of members, each a
 *   31-byte header immediately followed by its payload:
 *     +0x00  4  char[4]  "AGIS"
 *     +0x04  1  u8       version, always 0x10
 *     +0x05  1  u8       method: 0 implode/binary, 1 implode/ASCII,
 *                        0xff stored
 *     +0x06  4  u32 LE   CRC32 of the plaintext
 *     +0x0a  4  u32 LE   uncompressed size
 *     +0x0e  4  u32 LE   TOTAL record size, header included
 *     +0x12  1  u8       name length, 1..12
 *     +0x13 12  char[12] name buffer
 *     +0x1f  n  bytes    payload
 *
 * Two details matter and both are load-bearing:
 *
 *   - the 12-byte name buffer is NOT NUL terminated and its tail holds stale
 *     bytes from a previously written name.  The length byte is the only
 *     authority; never scan for a terminator and never trim.
 *   - for a compressed member the payload is a complete PKWARE DCL stream
 *     including its own two-byte prelude, and the record's method byte is a
 *     verbatim copy of that stream's literal-mode byte.  Cross-checking the
 *     two, plus requiring a legal dictionary exponent of 4..6, is the
 *     strongest discriminator the format offers.
 *
 * The magic repeats on every record, not just the first, and the chain must
 * land exactly on end of file: a short tail is a reject, not an overlay.
 * Every declared record size is bounded against the real file before the
 * cursor advances.
 *
 * All 3 corpus samples in F:\ARC\ARC\AGIS parse and every member decodes to
 * its declared size with a matching CRC32.
 */

#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/formats/game/agis/xx_agis.h"
#include "../../common/xx_format_options.h"

#include "xxfclib/algo/store/xx_store.h"
#include "xxfclib/io/xx_io.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/strings/xx_string.h"
#include "xxfclib/algo/crc/xx_crc.h"
#include "xxfclib/algo/dcl/xx_dcl.h"

#include <stdio.h>
#include "xxfclib/data/xx_data.h"

#ifdef AGIS
#define XX_AGIS_FILE_TYPE XX_FILE_TYPE_AGIS
#else
#define XX_AGIS_FILE_TYPE XX_FILE_TYPE_UNKNOWN
#endif

#define XX_AGIS_HEADER_SIZE 31
#define XX_AGIS_VERSION_10 0x10U
#define XX_AGIS_METHOD_IMPLODE_BINARY 0x00U
#define XX_AGIS_METHOD_IMPLODE_ASCII 0x01U
#define XX_AGIS_METHOD_STORED 0xffU
#define XX_AGIS_NAME_BUFFER_SIZE 12U
#define XX_AGIS_MAX_MEMBERS 100000U
/* A compressed member's plain size is not bounded by the file, so it gets its
 * own ceiling; this is the reference implementation's. */
#define XX_AGIS_MAX_PLAIN 0x10000000
/* Only 1K/2K/4K windows are legal in a DCL stream; AGIS always writes 6. */
#define XX_AGIS_DCL_MIN_DICT 4U
#define XX_AGIS_DCL_MAX_DICT 6U

typedef struct xx_agis_member_s {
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
} xx_agis_member;

typedef struct xx_agis_stream_s {
    xx_agis_member *items;
    size_t count;
    size_t capacity;
    size_t index;
    int64_t archive_size;
} xx_agis_stream;

static void xx_agis_vtable_destroy(Abstractformat *self);

/* ------------------------------------------------------------- helpers -- */

static bool xx_agis_read_at(Abstractformat *self, int64_t offset, uint8_t *buffer, size_t size)
{
    return self && xx_format_read_exact_abs(self->device, offset, buffer, size, SIZE_MAX);
}

/* Refuse anything that would escape the extraction directory. */
static bool xx_agis_path_safe(const char *path)
{
    return xx_archive_name_policy_ok(path, XX_NAME_LEGACY_SLASH_COMPONENTS);
}

/* Build a filesystem-safe name from raw 8-bit bytes.  Backslashes become
 * path separators, everything a filesystem would object to becomes '_'. */
static char *xx_agis_make_name(const uint8_t *raw, size_t size, bool keep_path)
{
    return xx_archive_ascii_member_name(raw, size, keep_path);
}

static void xx_agis_stream_free(void *pointer)
{
    XX_ARCHIVE_STREAM_FREE_BODY(xx_agis_stream)
}

/* Grow the member vector one entry at a time.  The caller has already bounded
 * the member count against the real file size, so this cannot be driven to an
 * unbounded allocation by a small header. */
static bool xx_agis_add(xx_agis_stream *stream, const xx_agis_member *member)
{
    if (!stream || !member) return false;
    if (stream->count == stream->capacity) {
        size_t wanted = stream->capacity ? stream->capacity * 2U : 16U;
        xx_agis_member *grown;
        if (wanted > SIZE_MAX / sizeof(*grown)) return false;
        grown = (xx_agis_member *)xx_mem_realloc(stream->items, wanted * sizeof(*grown));
        if (!grown) return false;
        stream->items = grown;
        stream->capacity = wanted;
    }
    stream->items[stream->count++] = *member;
    return true;
}

static bool xx_agis_method_known(uint8_t method)
{
    return method == XX_AGIS_METHOD_IMPLODE_BINARY || method == XX_AGIS_METHOD_IMPLODE_ASCII || method == XX_AGIS_METHOD_STORED;
}

/* --------------------------------------------------------------- parse -- */

static xx_agis_stream *xx_agis_parse(Abstractformat *self, xx_pd_struct *pd)
{
    xx_agis_stream *stream = NULL;
    int64_t total;
    int64_t span;
    int64_t cursor;

    if (!self || !self->device || self->base_address < 0) return NULL;
    if (pd && xx_pd_is_stopped(pd)) return NULL;
    total = xx_io_total_size(self->device);
    if (total < self->base_address) return NULL;
    span = total - self->base_address;
    /* A record without at least one payload byte cannot exist: even a stored
     * zero-length member would be rejected by the size cross-checks below. */
    if (span < XX_AGIS_HEADER_SIZE + 1) return NULL;

    stream = (xx_agis_stream *)xx_mem_alloc(sizeof(*stream));
    if (!stream) return NULL;
    xx_mem_zero(stream, sizeof(*stream));

    cursor = 0;
    while (cursor < span) {
        uint8_t header[XX_AGIS_HEADER_SIZE];
        xx_agis_member member;
        uint8_t method;
        uint32_t name_size;
        int64_t record_size;
        uint64_t plain;

        if (pd && xx_pd_is_stopped(pd)) goto fail;
        if (stream->count >= XX_AGIS_MAX_MEMBERS) goto fail;
        if (span - cursor < XX_AGIS_HEADER_SIZE) goto fail;
        if (!xx_agis_read_at(self, self->base_address + cursor, header, sizeof(header))) {
            goto fail;
        }
        /* The magic repeats on every record; that is what makes a truncated
         * or spliced chain fail closed instead of reading as members. */
        if (xx_rt_memcmp(header, "AGIS", 4U) != 0) goto fail;
        if (header[4] != XX_AGIS_VERSION_10) goto fail;
        method = header[5];
        if (!xx_agis_method_known(method)) goto fail;

        plain = (uint64_t)xx_data_get_u32(header + 10, 4, 0, false);
        record_size = (int64_t)xx_data_get_u32(header + 14, 4, 0, false);
        /* The record size covers its own header; bound it against what is
         * left of the file before the cursor is moved by it. */
        if (record_size < XX_AGIS_HEADER_SIZE + 1 || record_size > span - cursor || plain > XX_AGIS_MAX_PLAIN) {
            goto fail;
        }

        /* The name buffer is not NUL terminated and its tail is stale; the
         * length byte is the only authority. */
        name_size = header[18];
        if (name_size < 1U || name_size > XX_AGIS_NAME_BUFFER_SIZE) goto fail;
        {
            uint32_t index;
            for (index = 0U; index < name_size; ++index) {
                uint8_t c = header[19 + index];
                if (c < 0x20U || c > 0x7eU) goto fail;
            }
        }

        xx_mem_zero(&member, sizeof(member));
        member.header_offset = self->base_address + cursor;
        member.header_size = XX_AGIS_HEADER_SIZE;
        member.data_offset = self->base_address + cursor + XX_AGIS_HEADER_SIZE;
        member.packed_size = record_size - XX_AGIS_HEADER_SIZE;
        member.unpacked_size = plain;
        member.method = method;
        member.crc32 = xx_data_get_u32(header + 6, 4, 0, false);
        member.has_crc = true;

        if (method == XX_AGIS_METHOD_STORED) {
            /* The stored members are the structural anchor that keeps the
             * three-value method gate honest: both size fields must agree. */
            if ((uint64_t)member.packed_size != plain) goto fail;
        } else {
            uint8_t prelude[2];
            if (member.packed_size < 3) goto fail;
            if (!xx_agis_read_at(self, member.data_offset, prelude, sizeof(prelude))) {
                goto fail;
            }
            /* The method byte is a verbatim copy of the DCL stream's own
             * literal-mode byte; cross-checking them is this format's
             * strongest discriminator. */
            if (prelude[0] != method || prelude[1] < XX_AGIS_DCL_MIN_DICT || prelude[1] > XX_AGIS_DCL_MAX_DICT) {
                goto fail;
            }
        }

        member.name = xx_agis_make_name(header + 19, (size_t)name_size, true);
        if (!member.name) goto fail;
        if (!xx_agis_add(stream, &member)) {
            xx_str_free(member.name);
            goto fail;
        }
        cursor += record_size;
    }

    /* There is no terminator record: the chain ends by landing exactly on
     * EOF.  Accepting a short tail would turn any prefix match into a hit. */
    if (cursor != span || stream->count == 0U) goto fail;
    stream->archive_size = span;
    return stream;

fail:
    xx_agis_stream_free(stream);
    return NULL;
}

/* Stored members are a bounded read; compressed ones are PKWARE DCL Implode
 * streams.  Either way the header's plain size and CRC32 are the anchors, and
 * a decode that misses them is an error rather than a result. */
static bool xx_agis_decode(Abstractformat *self, const xx_agis_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd)
{
    uint8_t *packed = NULL;
    uint8_t *plain = NULL;
    size_t written = 0U;

    *out = NULL;
    *out_size = 0U;
    if (!self || !member || member->packed_size <= 0) return false;
    if (pd && xx_pd_is_stopped(pd)) return false;
    if (member->unpacked_size > (uint64_t)SIZE_MAX || (uint64_t)member->packed_size > (uint64_t)SIZE_MAX) {
        return false;
    }
    packed = (uint8_t *)xx_mem_alloc((size_t)member->packed_size);
    if (!packed) return false;
    if (!xx_agis_read_at(self, member->data_offset, packed, (size_t)member->packed_size)) {
        xx_mem_free(packed);
        return false;
    }
    if (member->method == XX_AGIS_METHOD_STORED) {
        if ((uint64_t)member->packed_size != member->unpacked_size) {
            xx_mem_free(packed);
            return false;
        }
        plain = packed;
        written = (size_t)member->packed_size;
    } else {
        plain = (uint8_t *)xx_mem_alloc(member->unpacked_size != 0U ? (size_t)member->unpacked_size : 1U);
        if (!plain || !xx_dcl_decode_memory(packed, (size_t)member->packed_size, plain, (size_t)member->unpacked_size, &written) || written != member->unpacked_size) {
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

void xx_agis_init(xx_agis *archive, xx_io_device *device, int64_t base_address)
XX_ARCHIVE_INIT_BODY(archive, device, base_address, XX_ENDIAN_LITTLE, XX_AGIS_FILE_TYPE,
    "application/x-agis", "ags", xx_agis, archive->format.destroy = xx_agis_vtable_destroy;)

xx_agis *xx_agis_create(xx_io_device *device, int64_t base_address)
{
    xx_agis *archive = (xx_agis *)xx_mem_alloc(sizeof(*archive));

    if (!archive) return NULL;
    xx_agis_init(archive, device, base_address);
    return archive;
}

void xx_agis_destroy(xx_agis *archive)
XX_ARCHIVE_DESTROY_BODY(archive)

void xx_agis_free(xx_agis *archive)
{
    if (!archive) return;
    xx_agis_destroy(archive);
    xx_mem_free(archive);
}

static void xx_agis_vtable_destroy(Abstractformat *self)
{
    xx_agis_destroy((xx_agis *)self);
}

/* -------------------------------------------------------------- format -- */

bool xx_agis_check_is_valid(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_VALID_BODY(xx_agis_stream, xx_agis_parse, xx_agis_stream_free)
}

bool xx_agis_handle_base_info(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_HANDLE_BASE_BODY(xx_agis, xx_agis_stream, xx_agis_parse, xx_agis_stream_free)
}

int64_t xx_agis_get_format_size(Abstractformat *self, xx_pd_struct *pd)
{
    return xx_archive_size_cached(self, pd, 0, true);
}

uint64_t xx_agis_get_number_of_archive_records(Abstractformat *self, xx_pd_struct *pd)
{
    if (!self || (!self->base_info_handled && !xx_format_handle_base_info(self, pd))) {
        return 0U;
    }
    return self->is_valid ? ((xx_agis *)self)->number_of_records : 0U;
}

/* ------------------------------------------------------------- records -- */

static bool xx_agis_set_record(xx_archive_record *record, const xx_agis_member *member)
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

xx_archive_record_state *xx_agis_create_archive_records_reading(Abstractformat *self, const xx_list_s *options, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_CREATE_BODY(xx_agis_stream, xx_agis_parse, xx_agis_stream_free, xx_agis_set_record)
}

const xx_archive_record *xx_agis_get_current_archive_record(Abstractformat *self, xx_archive_record_state *state)
{
    return self && state && state->format == self && state->has_record ? &state->current_record : NULL;
}

bool xx_agis_archive_record_move_to_next(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_NEXT_BODY(xx_agis_stream, xx_agis_set_record)
}

XX_ARCHIVE_DEFINE_DECODED_UNPACK_ADAPTERS(xx_agis_unpack_current_archive_record_b14, xx_agis_stream, xx_agis_member, xx_agis_decode, xx_agis_path_safe)
bool xx_agis_unpack_current_archive_record(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    return xx_archive_unpack_decoded_legacy(self, state, &xx_agis_unpack_current_archive_record_b14_ops, pd);
}

void xx_agis_free_archive_records_reading(Abstractformat *self, xx_archive_record_state *state)
{
    (void)self;
    xx_archive_record_state_free(state);
}
