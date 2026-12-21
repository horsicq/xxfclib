/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Stork install archives (*.stk, *.hd!).
 *
 * There is no file header: the archive is nothing but member records laid
 * end to end, each record followed by its own compressed stream.
 *
 *   member record, 0x12 bytes:
 *     0x00  u8      name length, 1..12
 *     0x01  char[12] name field; only the first `name length` bytes are
 *                   meaningful, the rest is whatever was in the producer's
 *                   buffer and must be ignored
 *     0x0d  i32 LE  compressed size of the stream that follows
 *     0x11  '$'     record terminator, present in every record
 *     0x12  the compressed stream, `compressed size` bytes
 *
 * The streams are PKWARE DCL implode, header included. The record carries
 * NO uncompressed size, so this reader measures each stream with
 * xx_dcl_scan_memory and stores what that reports. A member whose stream
 * cannot be measured is still listed - Stork sets do contain damaged
 * members - but it is marked with a method this reader's decode refuses, so
 * it can never be extracted as anything.
 *
 * The format has no magic of its own. What makes claiming it safe is three
 * things together: the first member is always the Stork runtime's own
 * association table, so the file opens with the byte 0x0a followed by
 * "@ASSOC.SAV"; that first stream must actually explode, which is a real
 * trial decode rather than a byte comparison; and the record chain must tile
 * the file exactly, landing on EOF with no slack and no overshoot.
 */

#include "../../xx_archive_reader_common.h"
#include "../../xx_extract_names.h"
#include "../../xx_archive_unpack_helpers.h"
#include "../../xx_archive_reader_templates.h"
#include "../../xx_archive_record_helpers.h"
#include "../../xx_archive_name_policy.h"
#include "../../xx_format_io_helpers.h"
#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/formats/installer/stork/xx_stork.h"
#include "../../common/xx_format_options.h"

#include "xxfclib/algo/store/xx_store.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/strings/xx_string.h"
#include "xxfclib/algo/dcl/xx_dcl.h"

#include <stdio.h>
#include "xxfclib/data/xx_data.h"

#define XX_STORK_COPY_CHUNK (64 * 1024)

typedef struct xx_stork_member_s {
    char *name;
    int64_t header_offset;
    int64_t header_size;
    int64_t data_offset;
    int64_t compressed_size;
    int64_t uncompressed_size;
    uint32_t method;
    uint64_t timestamp;
    bool is_folder;
} xx_stork_member;

typedef struct xx_stork_stream_s {
    xx_stork_member *items;
    size_t count;
    size_t index;
    int64_t archive_size;
} xx_stork_stream;

static void xx_stork_vtable_destroy(Abstractformat *self);

/* ------------------------------------------------------------- helpers -- */

static bool xx_stork_read_at(Abstractformat *self, int64_t offset, uint8_t *buffer, size_t size)
{
    return xx_format_read_exact_abs(self ? self->device : NULL, offset, buffer, size, SIZE_MAX);
}

static bool xx_stork_range_within(int64_t total, int64_t offset, int64_t size)
{
    return offset >= 0 && size >= 0 && offset <= total && size <= total - offset;
}

/* Refuse anything that would escape the extraction directory. */
static bool xx_stork_path_safe(const char *name)
{
    return xx_archive_name_policy_ok(name, XX_NAME_LEGACY_SLASH_PARENT);
}

static void xx_stork_stream_free(void *pointer)
{
    XX_ARCHIVE_STREAM_FREE_BODY(xx_stork_stream)
}

/* Append a member, taking ownership of @p name. */
static bool xx_stork_add(xx_stork_stream *stream, const xx_stork_member *member)
{
    xx_stork_member *grown = (xx_stork_member *)xx_mem_realloc(stream->items, sizeof(*grown) * (stream->count + 1U));

    if (!grown) return false;
    stream->items = grown;
    stream->items[stream->count++] = *member;
    return true;
}

#define XX_STORK_RECORD_SIZE 0x12
#define XX_STORK_NAME_FIELD_SIZE 12
#define XX_STORK_TERMINATOR '$'
#define XX_STORK_ANCHOR_SIZE 11
#define XX_STORK_MIN_PAYLOAD_SIZE 3
#define XX_STORK_MAX_MEMBERS 100000
#define XX_STORK_MAX_OUTPUT (512 * 1024 * 1024)
#define XX_STORK_MAX_PACKED (256 * 1024 * 1024)
#define XX_STORK_MAX_DECODED (256 * 1024 * 1024)
#define XX_STORK_METHOD_UNKNOWN 0U
#define XX_STORK_METHOD_DCL 1U

/* Forward declarations: the parse and the decode
 * call into each other's helpers. */
static bool xx_stork_name_valid(const uint8_t *name, size_t length);
static xx_stork_stream *xx_stork_parse(Abstractformat *self, xx_pd_struct *pd);
static bool xx_stork_decode(Abstractformat *self, const xx_stork_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd);

/* The smallest stream is the two DCL prelude bytes plus one coded byte. */
/* Ceiling on what one member may expand to while being measured. */
/* And on what may be read in to measure it. */

/* Stork names are DOS 8.3 names. The reference extractor escapes anything the
 * host filesystem would reject as %XX rather than rejecting the record; this
 * reader refuses instead, because for a format with no magic beyond its first
 * eleven bytes the name being a plain printable name is part of what proves a
 * record is a record at all. */
static bool xx_stork_name_valid(const uint8_t *name, size_t length)
{
    size_t index;

    if (length == 0U || length > (size_t)XX_STORK_NAME_FIELD_SIZE) {
        return false;
    }
    for (index = 0U; index < length; ++index) {
        if (name[index] < 0x20U || name[index] > 0x7EU) return false;
        if (name[index] == '/' || name[index] == '\\' ||
            (!xx_extract_maps_names() && (name[index] == ':' || name[index] == '*' || name[index] == '?' || name[index] == '"' || name[index] == '<' || name[index] == '>' ||
                                        name[index] == '|'))) {
            return false;
        }
    }
    return true;
}

static xx_stork_stream *xx_stork_parse(Abstractformat *self, xx_pd_struct *pd)
{
    /* The Stork runtime's own association table is the first member of every
     * archive: a name length of 0x0a followed by "@ASSOC.SAV". It is the only
     * fixed byte sequence the format has. */
    static const uint8_t anchor[XX_STORK_ANCHOR_SIZE] = {0x0a, '@', 'A', 'S', 'S', 'O', 'C', '.', 'S', 'A', 'V'};
    xx_stork_stream *stream = NULL;
    uint8_t record[XX_STORK_RECORD_SIZE];
    int64_t total;
    int64_t span;
    int64_t offset = 0;

    if (!self || !self->device || self->base_address < 0) return NULL;
    total = xx_io_total_size(self->device);
    if (total < self->base_address) return NULL;
    span = total - self->base_address;
    if (span < XX_STORK_RECORD_SIZE + XX_STORK_MIN_PAYLOAD_SIZE) return NULL;
    if (!xx_stork_read_at(self, self->base_address, record, (size_t)XX_STORK_ANCHOR_SIZE)) {
        return NULL;
    }
    if (xx_rt_memcmp(record, anchor, (size_t)XX_STORK_ANCHOR_SIZE) != 0) {
        return NULL;
    }

    stream = (xx_stork_stream *)xx_mem_alloc(sizeof(*stream));
    if (!stream) return NULL;
    xx_mem_zero(stream, sizeof(*stream));

    while (offset < span) {
        xx_stork_member member;
        uint8_t *packed;
        char *name;
        int64_t compressed_size;
        int64_t data_offset;
        size_t name_length;
        size_t produced = 0U;
        size_t cursor;
        bool measured;

        if (pd && xx_pd_is_stopped(pd)) goto fail;
        if (stream->count >= (size_t)XX_STORK_MAX_MEMBERS) goto fail;
        /* A partial record at the end means the chain does not tile the
         * file, which in a headerless format is the rejection. */
        if ((span - offset) < XX_STORK_RECORD_SIZE) goto fail;
        if (!xx_stork_read_at(self, self->base_address + offset, record, (size_t)XX_STORK_RECORD_SIZE)) {
            goto fail;
        }

        name_length = (size_t)record[0];
        if (!xx_stork_name_valid(record + 1, name_length)) goto fail;
        /* Every record ends with '$'. With no magic and no header, this byte
         * and the chain tiling the file are what keep an arbitrary file from
         * walking through as a member list. */
        if (record[0x11] != (uint8_t)XX_STORK_TERMINATOR) goto fail;

        compressed_size = (int64_t)(int32_t)xx_data_get_u32(record + 0x0d, 4, 0, false);
        data_offset = offset + XX_STORK_RECORD_SIZE;
        if (compressed_size < XX_STORK_MIN_PAYLOAD_SIZE) goto fail;
        if (compressed_size > XX_STORK_MAX_PACKED) goto fail;
        if (!xx_stork_range_within(span, data_offset, compressed_size)) {
            goto fail;
        }

        /* The record stores no uncompressed size, so the stream itself is
         * asked for one. For the first member this doubles as a trial decode:
         * a headerless format is only safe to claim once a real stream has
         * come out the other side. */
        packed = (uint8_t *)xx_mem_alloc((size_t)compressed_size);
        if (!packed) goto fail;
        if (!xx_stork_read_at(self, self->base_address + data_offset, packed, (size_t)compressed_size)) {
            xx_mem_free(packed);
            goto fail;
        }
        if (pd && xx_pd_is_stopped(pd)) {
            xx_mem_free(packed);
            goto fail;
        }
        measured = xx_dcl_scan_memory(packed, (size_t)compressed_size, (size_t)XX_STORK_MAX_OUTPUT, NULL, &produced);
        xx_mem_free(packed);
        if (pd && xx_pd_is_stopped(pd)) goto fail;
        if (!measured && stream->count == 0U) goto fail;
        /* Later members are allowed to be damaged: they are listed so the
         * archive's shape stays visible, but with a method decode refuses. */
        if (measured && produced == 0U) measured = false;

        name = (char *)xx_mem_alloc(name_length + 1U);
        if (!name) goto fail;
        for (cursor = 0U; cursor < name_length; ++cursor) {
            name[cursor] = (char)record[1 + cursor];
        }
        name[name_length] = '\0';
        /* The producer pads short names with spaces ("PKUNZIP.EXE "), so the
         * padding is trimmed before the name becomes a filename. */
        while (name_length > 0U && name[name_length - 1U] == ' ') {
            name[--name_length] = '\0';
        }
        if (name_length == 0U || !xx_stork_path_safe(name)) {
            xx_str_free(name);
            goto fail;
        }

        xx_mem_zero(&member, sizeof(member));
        member.name = name;
        member.header_offset = self->base_address + offset;
        member.header_size = XX_STORK_RECORD_SIZE;
        member.data_offset = self->base_address + data_offset;
        member.compressed_size = compressed_size;
        member.uncompressed_size = measured ? (int64_t)produced : 0;
        member.method = measured ? XX_STORK_METHOD_DCL : XX_STORK_METHOD_UNKNOWN;
        member.timestamp = 0U; /* the record carries no date or time */
        member.is_folder = false;
        if (!xx_stork_add(stream, &member)) {
            xx_str_free(name);
            goto fail;
        }

        offset = data_offset + compressed_size;
    }

    if (pd && xx_pd_is_stopped(pd)) goto fail;
    if (stream->count == 0U) goto fail;
    /* The chain has no terminator record; it must tile the file exactly. A
     * trailing byte, or a last member that overshoots, is a rejection. */
    if (offset != span) goto fail;

    stream->archive_size = span;
    return stream;

fail:
    xx_stork_stream_free(stream);
    return NULL;
}

/* Even a measured size is derived from attacker-controlled bytes, so the
 * allocation is capped rather than trusted. */

/* The container states no method. parse assigns DCL to a member whose stream
 * it managed to measure and UNKNOWN to one it could not; only the former can
 * be extracted. */

static bool xx_stork_decode(Abstractformat *self, const xx_stork_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd)
{
    uint8_t *packed = NULL;
    uint8_t *plain = NULL;
    size_t written = 0U;

    *out = NULL;
    *out_size = 0U;
    if (!self || !member) return false;
    if (pd && xx_pd_is_stopped(pd)) return false;
    /* A member parse could not measure reaches here as UNKNOWN. Falling back
     * to a stored copy would hand the caller imploded bytes that look like
     * data, so it fails instead. */
    if (member->method != XX_STORK_METHOD_DCL) return false;
    if (member->compressed_size <= 0 || member->uncompressed_size <= 0 || member->uncompressed_size > XX_STORK_MAX_DECODED ||
        (uint64_t)member->compressed_size > (uint64_t)SIZE_MAX) {
        return false;
    }

    packed = (uint8_t *)xx_mem_alloc((size_t)member->compressed_size);
    if (!packed) return false;
    if (!xx_stork_read_at(self, member->data_offset, packed, (size_t)member->compressed_size)) {
        xx_mem_free(packed);
        return false;
    }
    if (pd && xx_pd_is_stopped(pd)) {
        xx_mem_free(packed);
        return false;
    }

    plain = (uint8_t *)xx_mem_alloc((size_t)member->uncompressed_size);
    if (!plain) {
        xx_mem_free(packed);
        return false;
    }
    if (!xx_dcl_decode_memory(packed, (size_t)member->compressed_size, plain, (size_t)member->uncompressed_size, &written)) {
        xx_mem_free(packed);
        xx_mem_free(plain);
        return false;
    }
    xx_mem_free(packed);

    /* The size parse measured is the only length the caller will be told, so
     * a decode that produces anything else is a failure, not a short write. */
    if (written != (size_t)member->uncompressed_size) {
        xx_mem_free(plain);
        return false;
    }
    *out = plain;
    *out_size = written;
    return true;
}

/* ---------------------------------------------------------- lifecycle --- */

void xx_stork_init(xx_stork *archive, xx_io_device *device, int64_t base_address)
XX_ARCHIVE_INIT_BODY(archive, device, base_address, XX_ENDIAN_LITTLE, XX_FILE_TYPE_STORK,
    "application/x-stork", "stk", xx_stork, archive->format.destroy = xx_stork_vtable_destroy;)

xx_stork *xx_stork_create(xx_io_device *device, int64_t base_address)
XX_ARCHIVE_CREATE_EARLY_BODY(xx_stork, archive, xx_stork_init, device, base_address)

void xx_stork_destroy(xx_stork *archive)
XX_ARCHIVE_DESTROY_BODY(archive)

void xx_stork_free(xx_stork *archive)
{
    if (!archive) return;
    xx_stork_destroy(archive);
    xx_mem_free(archive);
}

static void xx_stork_vtable_destroy(Abstractformat *self)
{
    xx_stork_destroy((xx_stork *)self);
}

/* -------------------------------------------------------------- format -- */

bool xx_stork_check_is_valid(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_VALID_BODY(xx_stork_stream, xx_stork_parse, xx_stork_stream_free)
}

bool xx_stork_handle_base_info(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_HANDLE_BASE_BODY(xx_stork, xx_stork_stream, xx_stork_parse, xx_stork_stream_free)
}

int64_t xx_stork_get_format_size(Abstractformat *self, xx_pd_struct *pd)
{
    return xx_archive_size_cached(self, pd, 0, true);
}

uint64_t xx_stork_get_number_of_archive_records(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_COUNT_CACHED_BODY(self, pd, ((xx_stork *)self)->number_of_records, true)
}

/* ------------------------------------------------------------- records -- */

static bool xx_stork_set_record(xx_archive_record *record, const xx_stork_member *member)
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

xx_archive_record_state *xx_stork_create_archive_records_reading(Abstractformat *self, const xx_list_s *options, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_CREATE_BODY(xx_stork_stream, xx_stork_parse, xx_stork_stream_free, xx_stork_set_record)
}

const xx_archive_record *xx_stork_get_current_archive_record(Abstractformat *self, xx_archive_record_state *state)
{
    return self && state && state->format == self && state->has_record ? &state->current_record : NULL;
}

bool xx_stork_archive_record_move_to_next(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_NEXT_BODY(xx_stork_stream, xx_stork_set_record)
}

/* The name as it is written. */
static bool xx_stork_name_writable(const char *name)
{
    return xx_stork_path_safe(name) && !xx_extract_name_refused(name);
}

XX_ARCHIVE_DEFINE_DECODED_UNPACK_ADAPTERS(xx_stork_unpack, xx_stork_stream, xx_stork_member, xx_stork_decode, xx_stork_name_writable)
bool xx_stork_unpack_current_archive_record(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    return xx_archive_unpack_decoded_legacy(self, state, &xx_stork_unpack_ops, pd);
}

void xx_stork_free_archive_records_reading(Abstractformat *self, xx_archive_record_state *state)
{
    (void)self;
    xx_archive_record_state_free(state);
}
