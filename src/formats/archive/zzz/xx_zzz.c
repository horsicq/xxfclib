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
 * ".ZZZ" archives.  Ported from XArchive's archives/xzzzarchive.cpp and
 * cross-checked against the reference reader's ZZZ handler (class lza, VMT 005efeb8).
 *
 *   there is no archive-level header; the file is a chain of members, each
 *   a 24-byte header immediately followed by its payload:
 *     +0x00  3  char[3]  "ZZZ"
 *     +0x03  4  u32 LE   compressed size
 *     +0x07  4  u32 LE   uncompressed size
 *     +0x0b 12  char[12] name, NUL padded
 *     +0x17  1  u8       reserved
 *     +0x18  n  bytes    payload: a PKWARE DCL Implode stream
 *
 * A bare "ZZZ" is only three bytes, so on its own it is far too weak.  The
 * discriminating half of the detector is the DCL prologue that must sit at
 * offset 0x18: literal mode 0 or 1 followed by a dictionary exponent of 4, 5
 * or 6.  Both halves are required before anything else is read.
 *
 * The chain ends when the next 24 bytes do not open with "ZZZ", which is how
 * these files carry their trailing slack.  Every declared compressed size is
 * bounded against the real file size before the cursor advances; unlike the
 * reference implementation this reader does NOT accept a member whose payload
 * runs past end of file -- a truncated archive is rejected rather than
 * silently clamped.
 *
 * Members decompress with the library's DCL decoder and are verified against
 * the header's own uncompressed size, which is the anchor the format gives.
 *
 * All 12 corpus samples in F:\ARC\ARC\ZZZ parse and every member decodes to
 * exactly its declared plain size.
 */

#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/formats/archive/zzz/xx_zzz.h"
#include "../../common/xx_format_options.h"

#include "xxfclib/algo/store/xx_store.h"
#include "xxfclib/io/xx_io.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/strings/xx_string.h"
#include "xxfclib/algo/dcl/xx_dcl.h"

#include <stdio.h>
#include "xxfclib/data/xx_data.h"

#ifdef ZZZ
#define XX_ZZZ_FILE_TYPE XX_FILE_TYPE_ZZZ
#else
#define XX_ZZZ_FILE_TYPE XX_FILE_TYPE_UNKNOWN
#endif

#define XX_ZZZ_METHOD_DCL_IMPLODE 10U
#define XX_ZZZ_HEADER_SIZE 0x18
#define XX_ZZZ_NAME_OFFSET 0x0b
#define XX_ZZZ_NAME_SIZE 12
#define XX_ZZZ_MAX_MEMBERS 100000U
/* The DCL prologue: literal mode 0/1 then a dictionary exponent of 4..6. */
#define XX_ZZZ_DCL_MIN_DICT 4U
#define XX_ZZZ_DCL_MAX_DICT 6U

typedef struct xx_zzz_member_s {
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
} xx_zzz_member;

typedef struct xx_zzz_stream_s {
    xx_zzz_member *items;
    size_t count;
    size_t capacity;
    size_t index;
    int64_t archive_size;
} xx_zzz_stream;

static void xx_zzz_vtable_destroy(Abstractformat *self);

/* ------------------------------------------------------------- helpers -- */

static bool xx_zzz_read_at(Abstractformat *self, int64_t offset, uint8_t *buffer, size_t size)
{
    return self && xx_format_read_exact_abs(self->device, offset, buffer, size, SIZE_MAX);
}

/* Refuse anything that would escape the extraction directory. */
static bool xx_zzz_path_safe(const char *path)
{
    return xx_archive_name_policy_ok(path, XX_NAME_LEGACY_SLASH_COMPONENTS);
}

/* Build a filesystem-safe name from raw 8-bit bytes.  Backslashes become
 * path separators, everything a filesystem would object to becomes '_'. */
static char *xx_zzz_make_name(const uint8_t *raw, size_t size, bool keep_path)
{
    return xx_archive_ascii_member_name(raw, size, keep_path);
}

static void xx_zzz_stream_free(void *pointer)
{
    XX_ARCHIVE_STREAM_FREE_BODY(xx_zzz_stream)
}

/* Grow the member vector one entry at a time.  The caller has already bounded
 * the member count against the real file size, so this cannot be driven to an
 * unbounded allocation by a small header. */
static bool xx_zzz_add(xx_zzz_stream *stream, const xx_zzz_member *member)
{
    if (!stream || !member) return false;
    if (stream->count == stream->capacity) {
        size_t wanted = stream->capacity ? stream->capacity * 2U : 16U;
        xx_zzz_member *grown;
        if (wanted > SIZE_MAX / sizeof(*grown)) return false;
        grown = (xx_zzz_member *)xx_mem_realloc(stream->items, wanted * sizeof(*grown));
        if (!grown) return false;
        stream->items = grown;
        stream->capacity = wanted;
    }
    stream->items[stream->count++] = *member;
    return true;
}

/* The discriminating half of the detector: a real member's payload opens on
 * a well-formed PKWARE DCL prologue. */
static bool xx_zzz_dcl_prologue_ok(const uint8_t *prologue)
{
    return prologue[0] <= 1U && prologue[1] >= XX_ZZZ_DCL_MIN_DICT && prologue[1] <= XX_ZZZ_DCL_MAX_DICT;
}

/* --------------------------------------------------------------- parse -- */

static xx_zzz_stream *xx_zzz_parse(Abstractformat *self, xx_pd_struct *pd)
{
    xx_zzz_stream *stream = NULL;
    uint8_t probe[XX_ZZZ_HEADER_SIZE + 2];
    int64_t total;
    int64_t span;
    int64_t cursor;

    if (!self || !self->device || self->base_address < 0) return NULL;
    if (pd && xx_pd_is_stopped(pd)) return NULL;
    total = xx_io_total_size(self->device);
    if (total < self->base_address) return NULL;
    span = total - self->base_address;
    if (span < XX_ZZZ_HEADER_SIZE + 2) return NULL;
    if (!xx_zzz_read_at(self, self->base_address, probe, sizeof(probe))) {
        return NULL;
    }
    /* Three bytes of magic are far too weak on their own, so the DCL prologue
     * at 0x18 is required before anything else is read. */
    if (xx_rt_memcmp(probe, "ZZZ", 3U) != 0 || !xx_zzz_dcl_prologue_ok(probe + XX_ZZZ_HEADER_SIZE)) {
        return NULL;
    }

    stream = (xx_zzz_stream *)xx_mem_alloc(sizeof(*stream));
    if (!stream) return NULL;
    xx_mem_zero(stream, sizeof(*stream));

    cursor = 0;
    while (span - cursor >= XX_ZZZ_HEADER_SIZE) {
        uint8_t header[XX_ZZZ_HEADER_SIZE];
        xx_zzz_member member;
        uint64_t packed;
        uint64_t plain;

        if (pd && xx_pd_is_stopped(pd)) goto fail;
        if (stream->count >= XX_ZZZ_MAX_MEMBERS) goto fail;
        if (!xx_zzz_read_at(self, self->base_address + cursor, header, sizeof(header))) {
            goto fail;
        }
        /* The chain ends where the magic stops; whatever follows is slack. */
        if (xx_rt_memcmp(header, "ZZZ", 3U) != 0) break;

        packed = (uint64_t)xx_data_get_u32(header + 3, 4, 0, false);
        plain = (uint64_t)xx_data_get_u32(header + 7, 4, 0, false);
        /* Both sizes are stored as signed 32-bit by the writer, and the
         * payload is bounded against the real file before the cursor moves.
         * A truncated member is a reject here, not something to clamp. */
        if (packed > (uint64_t)INT32_MAX || plain > (uint64_t)INT32_MAX || packed > (uint64_t)(span - cursor - XX_ZZZ_HEADER_SIZE)) {
            goto fail;
        }

        xx_mem_zero(&member, sizeof(member));
        member.name = xx_zzz_make_name(header + XX_ZZZ_NAME_OFFSET, XX_ZZZ_NAME_SIZE, false);
        if (!member.name) goto fail;
        member.header_offset = self->base_address + cursor;
        member.header_size = XX_ZZZ_HEADER_SIZE;
        member.data_offset = self->base_address + cursor + XX_ZZZ_HEADER_SIZE;
        member.packed_size = (int64_t)packed;
        member.unpacked_size = plain;
        member.method = XX_ZZZ_METHOD_DCL_IMPLODE;
        if (!xx_zzz_add(stream, &member)) {
            xx_str_free(member.name);
            goto fail;
        }
        cursor += XX_ZZZ_HEADER_SIZE + (int64_t)packed;
    }

    if (stream->count == 0U) goto fail;
    stream->archive_size = cursor;
    return stream;

fail:
    xx_zzz_stream_free(stream);
    return NULL;
}

/* Payloads are PKWARE DCL Implode streams.  The header's uncompressed size is
 * the anchor: a decode that does not land on it exactly is an error, not a
 * result to publish. */
static bool xx_zzz_decode(Abstractformat *self, const xx_zzz_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd)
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
    plain = (uint8_t *)xx_mem_alloc(member->unpacked_size != 0U ? (size_t)member->unpacked_size : 1U);
    if (!packed || !plain || !xx_zzz_read_at(self, member->data_offset, packed, (size_t)member->packed_size) ||
        !xx_dcl_decode_memory(packed, (size_t)member->packed_size, plain, (size_t)member->unpacked_size, &written) || written != member->unpacked_size) {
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

void xx_zzz_init(xx_zzz *archive, xx_io_device *device, int64_t base_address)
XX_ARCHIVE_INIT_BODY(archive, device, base_address, XX_ENDIAN_LITTLE, XX_ZZZ_FILE_TYPE,
    "application/x-zzz-archive", "zzz", xx_zzz, archive->format.destroy = xx_zzz_vtable_destroy;)

xx_zzz *xx_zzz_create(xx_io_device *device, int64_t base_address)
{
    xx_zzz *archive = (xx_zzz *)xx_mem_alloc(sizeof(*archive));

    if (!archive) return NULL;
    xx_zzz_init(archive, device, base_address);
    return archive;
}

void xx_zzz_destroy(xx_zzz *archive)
XX_ARCHIVE_DESTROY_BODY(archive)

void xx_zzz_free(xx_zzz *archive)
XX_ARCHIVE_FREE_BODY(archive, xx_zzz_destroy)

static void xx_zzz_vtable_destroy(Abstractformat *self)
{
    xx_zzz_destroy((xx_zzz *)self);
}

/* -------------------------------------------------------------- format -- */

bool xx_zzz_check_is_valid(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_VALID_BODY(xx_zzz_stream, xx_zzz_parse, xx_zzz_stream_free)
}

bool xx_zzz_handle_base_info(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_HANDLE_BASE_BODY(xx_zzz, xx_zzz_stream, xx_zzz_parse, xx_zzz_stream_free)
}

int64_t xx_zzz_get_format_size(Abstractformat *self, xx_pd_struct *pd)
{
    return xx_archive_size_cached(self, pd, 0, true);
}

uint64_t xx_zzz_get_number_of_archive_records(Abstractformat *self, xx_pd_struct *pd)
{
    if (!self || (!self->base_info_handled && !xx_format_handle_base_info(self, pd))) {
        return 0U;
    }
    return self->is_valid ? ((xx_zzz *)self)->number_of_records : 0U;
}

/* ------------------------------------------------------------- records -- */

static bool xx_zzz_set_record(xx_archive_record *record, const xx_zzz_member *member)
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

xx_archive_record_state *xx_zzz_create_archive_records_reading(Abstractformat *self, const xx_list_s *options, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_CREATE_BODY(xx_zzz_stream, xx_zzz_parse, xx_zzz_stream_free, xx_zzz_set_record)
}

const xx_archive_record *xx_zzz_get_current_archive_record(Abstractformat *self, xx_archive_record_state *state)
{
    return self && state && state->format == self && state->has_record ? &state->current_record : NULL;
}

bool xx_zzz_archive_record_move_to_next(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_NEXT_BODY(xx_zzz_stream, xx_zzz_set_record)
}

XX_ARCHIVE_DEFINE_DECODED_UNPACK_ADAPTERS(xx_zzz_unpack_current_archive_record_b14, xx_zzz_stream, xx_zzz_member, xx_zzz_decode, xx_zzz_path_safe)
bool xx_zzz_unpack_current_archive_record(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    return xx_archive_unpack_decoded_legacy(self, state, &xx_zzz_unpack_current_archive_record_b14_ops, pd);
}

void xx_zzz_free_archive_records_reading(Abstractformat *self, xx_archive_record_state *state)
{
    (void)self;
    xx_archive_record_state_free(state);
}
