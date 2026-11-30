#include "../../xx_archive_reader_common.h"
#include "../../xx_archive_unpack_helpers.h"
#include "../../xx_archive_reader_templates.h"
#include "../../xx_archive_record_helpers.h"
#include "../../xx_archive_name_policy.h"
#include "../../xx_format_io_helpers.h"
/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Delrina DT packed files, the single-file compressor used by the Delrina
 * installers (WinFax PRO, Delrina Communications Suite). This is a wrapper
 * around ONE payload, not a multi-member archive, so the record list this
 * reader publishes always holds exactly one entry.
 *
 *   header, 41 bytes (0x29) at offset 0:
 *     0x00   2  char     magic "DT"
 *     0x02   2  u16 LE   version, always 0x0002
 *     0x04   2  u16 LE   flags, always 0x0001
 *     0x06  23  junk     UNINITIALISED WRITER MEMORY - see below
 *     0x1d   4  u32 LE   rawSize, length of the plaintext
 *     0x21   4  junk     more uninitialised writer memory
 *     0x25   2  u16 LE   DOS date
 *     0x27   2  u16 LE   DOS time
 *     0x29   n  payload  PKWARE DCL Implode stream, its prelude included,
 *                        running to end-of-file
 *
 * Bytes 0x06..0x1C and 0x21..0x24 are NOT a name and NOT a checksum: across
 * the reference corpus they hold recognisable fragments of the packer's own
 * address space - DOS environment strings, 8086 code, error message text -
 * and two files with completely different contents can carry byte-identical
 * junk. Nothing in them may be validated or reported.
 *
 * THE ORIGINAL FILE NAME IS STORED NOWHERE. The packer replaces the file in
 * place on the install media, so the container's own name is the only name
 * there ever was; this reader has no access to it and publishes a fixed
 * placeholder instead.
 *
 * rawSize is redundant with the stream's own end-of-stream code, and that
 * redundancy is the format's ONLY integrity check - there is no CRC
 * anywhere - so parse trial-measures the stream with xx_dcl_scan_memory()
 * and requires the two to agree exactly. Six bytes of magic are far too weak
 * a gate on their own.
 */

#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/formats/archive/dtpacked/xx_dtpacked.h"
#include "../../common/xx_format_options.h"

#include "xxfclib/algo/store/xx_store.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/strings/xx_string.h"
#include "xxfclib/algo/dcl/xx_dcl.h"

#include <stdio.h>
#include "xxfclib/data/xx_data.h"

#define XX_DTPACKED_COPY_CHUNK (64 * 1024)

typedef struct xx_dtpacked_member_s {
    char *name;
    int64_t header_offset;
    int64_t header_size;
    int64_t data_offset;
    int64_t compressed_size;
    int64_t uncompressed_size;
    uint32_t method;
    uint64_t timestamp;
    bool is_folder;
} xx_dtpacked_member;

typedef struct xx_dtpacked_stream_s {
    xx_dtpacked_member *items;
    size_t count;
    size_t index;
    int64_t archive_size;
} xx_dtpacked_stream;

static void xx_dtpacked_vtable_destroy(Abstractformat *self);

/* ------------------------------------------------------------- helpers -- */

static bool xx_dtpacked_read_at(Abstractformat *self, int64_t offset, uint8_t *buffer, size_t size)
{
    return xx_format_read_exact_abs(self ? self->device : NULL, offset, buffer, size, SIZE_MAX);
}

static bool xx_dtpacked_range_within(int64_t total, int64_t offset, int64_t size)
{
    return offset >= 0 && size >= 0 && offset <= total && size <= total - offset;
}

/* Refuse anything that would escape the extraction directory. */
static bool xx_dtpacked_path_safe(const char *name)
{
    return xx_archive_name_policy_ok(name, XX_NAME_LEGACY_SLASH_PARENT);
}

static void xx_dtpacked_stream_free(void *pointer)
{
    XX_ARCHIVE_STREAM_FREE_BODY(xx_dtpacked_stream)
}

/* Append a member, taking ownership of @p name. */
static bool xx_dtpacked_add(xx_dtpacked_stream *stream, const xx_dtpacked_member *member)
{
    xx_dtpacked_member *grown = (xx_dtpacked_member *)xx_mem_realloc(stream->items, sizeof(*grown) * (stream->count + 1U));

    if (!grown) return false;
    stream->items = grown;
    stream->items[stream->count++] = *member;
    return true;
}

#define XX_DTPACKED_MIN_PACKED_SIZE 3
#define XX_DTPACKED_DCL_MAX_LITERAL_MODE 1U
#define XX_DTPACKED_DCL_MIN_DICT_BITS 4U
#define XX_DTPACKED_DCL_MAX_DICT_BITS 6U
#define XX_DTPACKED_MAX_MEMBERS 1
#define XX_DTPACKED_MAX_RATIO 1024
#define XX_DTPACKED_RATIO_SLACK 4096
#define XX_DTPACKED_PLACEHOLDER_NAME "dt_data"
#define XX_DTPACKED_HEADER_SIZE 41
#define XX_DTPACKED_RAWSIZE_OFFSET 29
#define XX_DTPACKED_DOSDATE_OFFSET 37
#define XX_DTPACKED_DOSTIME_OFFSET 39
#define XX_DTPACKED_VERSION 0x0002U
#define XX_DTPACKED_FLAGS 0x0001U
#define XX_DTPACKED_METHOD_DCL 1U
#define XX_DTPACKED_MAX_DECODED ((int64_t)256 * 1024 * 1024)

/* Forward declarations: the parse and the decode
 * call into each other's helpers. */
static xx_dtpacked_stream *xx_dtpacked_parse(Abstractformat *self, xx_pd_struct *pd);
static bool xx_dtpacked_decode(Abstractformat *self, const xx_dtpacked_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd);

/* A DCL stream cannot be shorter than its two prelude bytes plus one byte
 * holding the start of the end-of-stream code. */
/* This container wraps exactly one payload. The cap exists because the
 * contract asks for one, not because a chain could ever grow. */
/* Decompression-bomb guard. DCL tops out near 259 plaintext bytes per
 * encoded byte and the reference corpus peaks at 68, so this leaves an order
 * of magnitude of headroom and still refuses a header claiming a gigabyte
 * behind a few hundred bytes of payload. */
/* The original name is stored nowhere and this reader cannot see the
 * container's own file name, so the single record gets a fixed placeholder.
 * It is deliberately extension-less: inventing one would be a claim about
 * content the container never makes. */

static xx_dtpacked_stream *xx_dtpacked_parse(Abstractformat *self, xx_pd_struct *pd)
{
    xx_dtpacked_stream *stream;
    xx_dtpacked_member member;
    uint8_t header[XX_DTPACKED_HEADER_SIZE];
    uint8_t *payload;
    char *name;
    int64_t total;
    int64_t span;
    int64_t compressed_size;
    int64_t uncompressed_size;
    size_t consumed = 0U;
    size_t produced = 0U;
    bool measured;

    if (!self || !self->device || self->base_address < 0) return NULL;
    if (pd && xx_pd_is_stopped(pd)) return NULL;
    total = xx_io_total_size(self->device);
    if (total < self->base_address) return NULL;
    span = total - self->base_address;
    if (span < XX_DTPACKED_HEADER_SIZE + XX_DTPACKED_MIN_PACKED_SIZE) {
        return NULL;
    }
    if (!xx_dtpacked_read_at(self, self->base_address, header, sizeof(header))) {
        return NULL;
    }

    /* "DT" alone is two bytes of nothing, so the version and flag words are
     * pinned too. Even those six bytes are a weak gate; the trial decode
     * below is what actually keeps this reader off unrelated files. */
    if (header[0] != (uint8_t)'D' || header[1] != (uint8_t)'T') return NULL;
    if (xx_data_get_u16(header + 2, 2, 0, false) != (uint16_t)XX_DTPACKED_VERSION) {
        return NULL;
    }
    if (xx_data_get_u16(header + 4, 2, 0, false) != (uint16_t)XX_DTPACKED_FLAGS) {
        return NULL;
    }

    /* The payload is everything behind the header: the container stores no
     * packed size, so end-of-file is the only boundary there is. */
    compressed_size = span - XX_DTPACKED_HEADER_SIZE;
    if (compressed_size < XX_DTPACKED_MIN_PACKED_SIZE) return NULL;
    if (compressed_size > XX_DTPACKED_MAX_DECODED) return NULL;

    uncompressed_size = (int64_t)xx_data_get_u32(header + XX_DTPACKED_RAWSIZE_OFFSET, 4, 0, false);
    /* A zero plaintext length would make extraction write an empty file and
     * call it success, so it is a reject rather than an empty member. */
    if (uncompressed_size < 1) return NULL;
    if (uncompressed_size > XX_DTPACKED_MAX_DECODED) return NULL;
    if (uncompressed_size > (compressed_size * XX_DTPACKED_MAX_RATIO) + XX_DTPACKED_RATIO_SLACK) {
        return NULL;
    }
    if (!xx_dtpacked_range_within(span, (int64_t)XX_DTPACKED_HEADER_SIZE, compressed_size)) {
        return NULL;
    }

    payload = (uint8_t *)xx_mem_alloc((size_t)compressed_size);
    if (!payload) return NULL;
    if (!xx_dtpacked_read_at(self, self->base_address + XX_DTPACKED_HEADER_SIZE, payload, (size_t)compressed_size)) {
        xx_mem_free(payload);
        return NULL;
    }
    /* Cheap prelude check first, so a stray "DT" hit costs nothing. */
    if (payload[0] > XX_DTPACKED_DCL_MAX_LITERAL_MODE || payload[1] < XX_DTPACKED_DCL_MIN_DICT_BITS || payload[1] > XX_DTPACKED_DCL_MAX_DICT_BITS) {
        xx_mem_free(payload);
        return NULL;
    }
    if (pd && xx_pd_is_stopped(pd)) {
        xx_mem_free(payload);
        return NULL;
    }
    /* The declared length doubles as the decoder's ceiling, so a stream that
     * wants to produce more than the header promises stops right there. */
    measured = xx_dcl_scan_memory(payload, (size_t)compressed_size, (size_t)uncompressed_size, &consumed, &produced);
    xx_mem_free(payload);
    if (!measured) return NULL;
    /* VERIFIED over the reference corpus: the plaintext the stream produces
     * is exactly the length the header declares. With no checksum anywhere,
     * this equality is the entire gate, and the check a later reader will be
     * tempted to loosen into "close enough". */
    if ((int64_t)produced != uncompressed_size) return NULL;
    /* Almost every stream ends exactly at EOF; a few carry diskette padding
     * behind the end-of-stream code, so trailing slack is tolerated but
     * overrun is not. */
    if (consumed < (size_t)XX_DTPACKED_MIN_PACKED_SIZE || (int64_t)consumed > compressed_size) {
        return NULL;
    }

    stream = (xx_dtpacked_stream *)xx_mem_alloc(sizeof(*stream));
    if (!stream) return NULL;
    xx_mem_zero(stream, sizeof(*stream));

    name = xx_str_dup(XX_DTPACKED_PLACEHOLDER_NAME);
    if (!name) goto fail;
    if (!xx_dtpacked_path_safe(name)) {
        xx_str_free(name);
        goto fail;
    }

    xx_mem_zero(&member, sizeof(member));
    member.name = name;
    member.header_offset = self->base_address;
    member.header_size = XX_DTPACKED_HEADER_SIZE;
    member.data_offset = self->base_address + XX_DTPACKED_HEADER_SIZE;
    member.compressed_size = compressed_size;
    member.uncompressed_size = uncompressed_size;
    member.method = XX_DTPACKED_METHOD_DCL;
    /* Published as (date << 16) | time; the header stores the date word
     * first and the time word second, the reverse of the packed DOS order,
     * and swapping them yields plausible nonsense rather than an error. */
    member.timestamp =
        ((uint64_t)xx_data_get_u16(header + XX_DTPACKED_DOSDATE_OFFSET, 2, 0, false) << 16) | (uint64_t)xx_data_get_u16(header + XX_DTPACKED_DOSTIME_OFFSET, 2, 0, false);
    /* The wrapper has no directory entries and never will: it holds one
     * file. */
    member.is_folder = false;

    if (!xx_dtpacked_add(stream, &member)) {
        xx_str_free(name);
        goto fail;
    }
    if (stream->count != (size_t)XX_DTPACKED_MAX_MEMBERS) goto fail;
    stream->archive_size = span;
    return stream;

fail:
    xx_dtpacked_stream_free(stream);
    return NULL;
}

/* The container carries no method field - the payload is always a DCL
 * stream - so parse stamps this one synthetic value and decode refuses
 * anything else. Treating an unrecognised value as stored would hand the
 * caller garbage that looks exactly like data. */

/* rawSize is attacker-controlled, so the allocation it drives is capped. */

/* The single payload is a complete PKWARE DCL stream whose plaintext length
 * the header declares and parse has already reproduced with a trial scan. */
static bool xx_dtpacked_decode(Abstractformat *self, const xx_dtpacked_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd)
{
    uint8_t *input;
    uint8_t *output;
    size_t written = 0U;

    *out = NULL;
    *out_size = 0U;
    if (!self || !member) return false;
    if (pd && xx_pd_is_stopped(pd)) return false;
    if (member->method != XX_DTPACKED_METHOD_DCL) return false;
    if (member->compressed_size < 1 || member->uncompressed_size < 1) {
        return false;
    }
    if (member->compressed_size > XX_DTPACKED_MAX_DECODED || member->uncompressed_size > XX_DTPACKED_MAX_DECODED) {
        return false;
    }

    input = (uint8_t *)xx_mem_alloc((size_t)member->compressed_size);
    if (!input) return false;
    if (!xx_dtpacked_read_at(self, member->data_offset, input, (size_t)member->compressed_size)) {
        xx_mem_free(input);
        return false;
    }
    if (pd && xx_pd_is_stopped(pd)) {
        xx_mem_free(input);
        return false;
    }

    output = (uint8_t *)xx_mem_alloc((size_t)member->uncompressed_size);
    if (!output) {
        xx_mem_free(input);
        return false;
    }
    /* Exactly the declared plaintext length, or nothing. The format has no
     * checksum, so this equality is the whole of extraction's correctness
     * check, and a short decode reported as success is the one failure the
     * caller cannot detect. */
    if (!xx_dcl_decode_memory(input, (size_t)member->compressed_size, output, (size_t)member->uncompressed_size, &written) ||
        written != (size_t)member->uncompressed_size) {
        xx_mem_free(output);
        xx_mem_free(input);
        return false;
    }
    xx_mem_free(input);
    *out = output;
    *out_size = (size_t)member->uncompressed_size;
    return true;
}

/* ---------------------------------------------------------- lifecycle --- */

void xx_dtpacked_init(xx_dtpacked *archive, xx_io_device *device, int64_t base_address)
XX_ARCHIVE_INIT_BODY(archive, device, base_address, XX_ENDIAN_LITTLE, XX_FILE_TYPE_DTPACKED,
    "application/x-delrina-dt", "dt", xx_dtpacked, archive->format.destroy = xx_dtpacked_vtable_destroy;)

xx_dtpacked *xx_dtpacked_create(xx_io_device *device, int64_t base_address)
{
    xx_dtpacked *archive = (xx_dtpacked *)xx_mem_alloc(sizeof(*archive));

    if (!archive) return NULL;
    xx_dtpacked_init(archive, device, base_address);
    return archive;
}

void xx_dtpacked_destroy(xx_dtpacked *archive)
XX_ARCHIVE_DESTROY_BODY(archive)

void xx_dtpacked_free(xx_dtpacked *archive)
XX_ARCHIVE_FREE_BODY(archive, xx_dtpacked_destroy)

static void xx_dtpacked_vtable_destroy(Abstractformat *self)
{
    xx_dtpacked_destroy((xx_dtpacked *)self);
}

/* -------------------------------------------------------------- format -- */

bool xx_dtpacked_check_is_valid(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_VALID_BODY(xx_dtpacked_stream, xx_dtpacked_parse, xx_dtpacked_stream_free)
}

bool xx_dtpacked_handle_base_info(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_HANDLE_BASE_BODY(xx_dtpacked, xx_dtpacked_stream, xx_dtpacked_parse, xx_dtpacked_stream_free)
}

int64_t xx_dtpacked_get_format_size(Abstractformat *self, xx_pd_struct *pd)
{
    return xx_archive_size_cached(self, pd, 0, true);
}

uint64_t xx_dtpacked_get_number_of_archive_records(Abstractformat *self, xx_pd_struct *pd)
{
    if (!self || (!self->base_info_handled && !xx_format_handle_base_info(self, pd))) {
        return 0U;
    }
    return self->is_valid ? ((xx_dtpacked *)self)->number_of_records : 0U;
}

/* ------------------------------------------------------------- records -- */

static bool xx_dtpacked_set_record(xx_archive_record *record, const xx_dtpacked_member *member)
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

xx_archive_record_state *xx_dtpacked_create_archive_records_reading(Abstractformat *self, const xx_list_s *options, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_CREATE_BODY(xx_dtpacked_stream, xx_dtpacked_parse, xx_dtpacked_stream_free, xx_dtpacked_set_record)
}

const xx_archive_record *xx_dtpacked_get_current_archive_record(Abstractformat *self, xx_archive_record_state *state)
{
    return self && state && state->format == self && state->has_record ? &state->current_record : NULL;
}

bool xx_dtpacked_archive_record_move_to_next(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_NEXT_BODY(xx_dtpacked_stream, xx_dtpacked_set_record)
}

XX_ARCHIVE_DEFINE_DECODED_UNPACK_ADAPTERS(xx_dtpacked_unpack_current_archive_record_b14, xx_dtpacked_stream, xx_dtpacked_member, xx_dtpacked_decode, xx_dtpacked_path_safe)
bool xx_dtpacked_unpack_current_archive_record(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    return xx_archive_unpack_decoded_legacy(self, state, &xx_dtpacked_unpack_current_archive_record_b14_ops, pd);
}

void xx_dtpacked_free_archive_records_reading(Abstractformat *self, xx_archive_record_state *state)
{
    (void)self;
    xx_archive_record_state_free(state);
}
