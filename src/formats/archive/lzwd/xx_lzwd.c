#include "../../xx_archive_reader_common.h"
#include "../../xx_archive_unpack_helpers.h"
#include "../../xx_archive_reader_templates.h"
#include "../../xx_archive_record_helpers.h"
#include "../../xx_archive_name_policy.h"
#include "../../xx_format_io_helpers.h"
/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * NewWave LZWD packed files, the single-file compressor of the HP NewWave
 * desktop. This is a wrapper around ONE payload, not a multi-member archive,
 * so the record list this reader publishes always holds exactly one entry.
 *
 *   header, 11 bytes at offset 0:
 *     0x00   4  u32 LE   plaintext length, read by the reference as a SIGNED
 *                        32-bit value and rejected when negative
 *     0x04   4  u32 LE   magic 0x575A4CFC (bytes FC 4C 5A 57)
 *     0x08   2  u16 LE   version, always 0x0001
 *     0x0a   1  u8       flags, always 0x00
 *     0x0b   n  payload  LZW code stream, running to end-of-file
 *
 * The first payload byte is part of detection, not of the header: the stream
 * opens with a nine-bit MSB-first CLEAR (0x100), whose top eight bits are
 * exactly 0x80, so a valid container always has 0x80 at offset 0x0b. The
 * reference's search signature is "........FC4C5A5701000080" for that
 * reason.
 *
 * THE ORIGINAL FILE NAME IS STORED NOWHERE. The reference reader borrows the
 * container's own file name; this reader has no access to that, so it
 * publishes a fixed placeholder instead.
 *
 * The codec looks like TIFF/PDF LZW - MSB-first, 9..12 bits, CLEAR 0x100,
 * END 0x101, first free code 0x102, early width change - but differs in one
 * rule that matters: at a full 4096-entry table it SELF-RESTARTS rather than
 * stalling and waiting for an explicit CLEAR. The CLEAR the encoder then
 * writes is read at nine bits and is a no-op. A decoder that stalls
 * desynchronises immediately, which is why this needs its own entry point
 * rather than the Aldus/PDF one.
 */

#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/formats/archive/lzwd/xx_lzwd.h"
#include "../../common/xx_format_options.h"

#include "xxfclib/algo/store/xx_store.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/strings/xx_string.h"
#include "xxfclib/algo/lzwvariants/xx_lzwvariants.h"

#include <stdio.h>
#include "xxfclib/data/xx_data.h"

#define XX_LZWD_COPY_CHUNK (64 * 1024)

typedef struct xx_lzwd_member_s {
    char *name;
    int64_t header_offset;
    int64_t header_size;
    int64_t data_offset;
    int64_t compressed_size;
    int64_t uncompressed_size;
    uint32_t method;
    uint64_t timestamp;
    bool is_folder;
} xx_lzwd_member;

typedef struct xx_lzwd_stream_s {
    xx_lzwd_member *items;
    size_t count;
    size_t index;
    int64_t archive_size;
} xx_lzwd_stream;

static void xx_lzwd_vtable_destroy(Abstractformat *self);

/* ------------------------------------------------------------- helpers -- */

static bool xx_lzwd_read_at(Abstractformat *self, int64_t offset, uint8_t *buffer, size_t size)
{
    return xx_format_read_exact_abs(self ? self->device : NULL, offset, buffer, size, SIZE_MAX);
}

static bool xx_lzwd_range_within(int64_t total, int64_t offset, int64_t size)
{
    return offset >= 0 && size >= 0 && offset <= total && size <= total - offset;
}

/* Refuse anything that would escape the extraction directory. */
static bool xx_lzwd_path_safe(const char *name)
{
    return xx_archive_name_policy_ok(name, XX_NAME_LEGACY_SLASH_PARENT);
}

static void xx_lzwd_stream_free(void *pointer)
{
    XX_ARCHIVE_STREAM_FREE_BODY(xx_lzwd_stream)
}

/* Append a member, taking ownership of @p name. */
static bool xx_lzwd_add(xx_lzwd_stream *stream, const xx_lzwd_member *member)
{
    xx_lzwd_member *grown = (xx_lzwd_member *)xx_mem_realloc(stream->items, sizeof(*grown) * (stream->count + 1U));

    if (!grown) return false;
    stream->items = grown;
    stream->items[stream->count++] = *member;
    return true;
}

#define XX_LZWD_MIN_PACKED_SIZE 2
#define XX_LZWD_MAX_MEMBERS 1
#define XX_LZWD_MAX_RATIO 4096
#define XX_LZWD_RATIO_SLACK 8192
#define XX_LZWD_PLACEHOLDER_NAME "lzwd_data"
#define XX_LZWD_HEADER_SIZE 11
#define XX_LZWD_PROBE_SIZE 12
#define XX_LZWD_MAGIC 0x575A4CFCU
#define XX_LZWD_MAGIC_OFFSET 4
#define XX_LZWD_VERSION_OFFSET 8
#define XX_LZWD_FLAGS_OFFSET 10
#define XX_LZWD_VERSION 0x0001U
#define XX_LZWD_FLAGS 0x00U
#define XX_LZWD_FIRST_STREAM_BYTE 0x80U
#define XX_LZWD_METHOD_LZW 1U
#define XX_LZWD_MAX_DECODED ((int64_t)256 * 1024 * 1024)

/* Forward declarations: the parse and the decode
 * call into each other's helpers. */
static xx_lzwd_stream *xx_lzwd_parse(Abstractformat *self, xx_pd_struct *pd);
static bool xx_lzwd_decode(Abstractformat *self, const xx_lzwd_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd);

/* The opening CLEAR alone spans nine bits, so a stream is never shorter than
 * two bytes. */
/* This container wraps exactly one payload. The cap exists because the
 * contract asks for one, not because a chain could ever grow. */
/* Decompression-bomb guard. A twelve-bit table tops out around four thousand
 * bytes per phrase, so 4096:1 leaves headroom while still refusing a header
 * claiming a gigabyte behind a dozen bytes of payload. */
/* The original name is stored nowhere and this reader cannot see the
 * container's own file name, so the single record gets a fixed placeholder.
 * It is deliberately extension-less: inventing one would be a claim about
 * content the container never makes. */

static xx_lzwd_stream *xx_lzwd_parse(Abstractformat *self, xx_pd_struct *pd)
{
    xx_lzwd_stream *stream;
    xx_lzwd_member member;
    uint8_t probe[XX_LZWD_PROBE_SIZE];
    char *name;
    int64_t total;
    int64_t span;
    int64_t compressed_size;
    uint32_t raw_size;
    int64_t uncompressed_size;

    if (!self || !self->device || self->base_address < 0) return NULL;
    if (pd && xx_pd_is_stopped(pd)) return NULL;
    total = xx_io_total_size(self->device);
    if (total < self->base_address) return NULL;
    span = total - self->base_address;
    /* Strictly more than the probe: a container whose payload is only the
     * opening CLEAR byte carries no data. */
    if (span <= XX_LZWD_PROBE_SIZE) return NULL;
    if (!xx_lzwd_read_at(self, self->base_address, probe, sizeof(probe))) {
        return NULL;
    }

    /* THE FORMAT'S GATE, and the reason it is a strong one: four magic bytes
     * at 0x04, a pinned version word, a pinned flags byte and the fixed
     * first payload byte add up to 56 bits that must all agree. The last of
     * them, the 0x80, is the one a later reader will be tempted to drop as
     * "part of the data" - it is not: it is the top eight bits of the
     * nine-bit CLEAR that opens every stream, and dropping it costs a
     * quarter of the discrimination. */
    if (xx_data_get_u32(probe + XX_LZWD_MAGIC_OFFSET, 4, 0, false) != XX_LZWD_MAGIC) {
        return NULL;
    }
    if (xx_data_get_u16(probe + XX_LZWD_VERSION_OFFSET, 2, 0, false) != (uint16_t)XX_LZWD_VERSION) {
        return NULL;
    }
    if (probe[XX_LZWD_FLAGS_OFFSET] != (uint8_t)XX_LZWD_FLAGS) return NULL;
    if (probe[XX_LZWD_HEADER_SIZE] != (uint8_t)XX_LZWD_FIRST_STREAM_BYTE) {
        return NULL;
    }

    raw_size = xx_data_get_u32(probe, 4, 0, false);
    /* The reference reads the length as a signed int32 and refuses a
     * negative one, so the top bit being set is a rejection rather than a
     * two-gigabyte member. */
    if ((raw_size & 0x80000000U) != 0U) return NULL;
    uncompressed_size = (int64_t)raw_size;
    /* A zero plaintext length would make extraction write an empty file and
     * call it success, so it is a reject rather than an empty member. */
    if (uncompressed_size < 1) return NULL;
    if (uncompressed_size > XX_LZWD_MAX_DECODED) return NULL;

    /* The payload is everything behind the header: the container stores no
     * packed size, so end-of-file is the only boundary there is. Note the
     * payload starts at 0x0b, NOT at the end of the twelve-byte probe - the
     * twelfth byte is the stream's first byte and belongs to the member. */
    compressed_size = span - XX_LZWD_HEADER_SIZE;
    if (compressed_size < XX_LZWD_MIN_PACKED_SIZE) return NULL;
    if (compressed_size > XX_LZWD_MAX_DECODED) return NULL;
    if (uncompressed_size > (compressed_size * XX_LZWD_MAX_RATIO) + XX_LZWD_RATIO_SLACK) {
        return NULL;
    }
    if (!xx_lzwd_range_within(span, (int64_t)XX_LZWD_HEADER_SIZE, compressed_size)) {
        return NULL;
    }

    stream = (xx_lzwd_stream *)xx_mem_alloc(sizeof(*stream));
    if (!stream) return NULL;
    xx_mem_zero(stream, sizeof(*stream));

    name = xx_str_dup(XX_LZWD_PLACEHOLDER_NAME);
    if (!name) goto fail;
    if (!xx_lzwd_path_safe(name)) {
        xx_str_free(name);
        goto fail;
    }

    xx_mem_zero(&member, sizeof(member));
    member.name = name;
    member.header_offset = self->base_address;
    member.header_size = XX_LZWD_HEADER_SIZE;
    member.data_offset = self->base_address + XX_LZWD_HEADER_SIZE;
    member.compressed_size = compressed_size;
    member.uncompressed_size = uncompressed_size;
    member.method = XX_LZWD_METHOD_LZW;
    /* The header has no date or time field anywhere; reporting anything but
     * zero here would be an invention. */
    member.timestamp = 0U;
    /* The wrapper has no directory entries and never will: it holds one
     * file. */
    member.is_folder = false;

    if (!xx_lzwd_add(stream, &member)) {
        xx_str_free(name);
        goto fail;
    }
    if (stream->count != (size_t)XX_LZWD_MAX_MEMBERS) goto fail;
    stream->archive_size = span;
    return stream;

fail:
    xx_lzwd_stream_free(stream);
    return NULL;
}

/* The header plus the first stream byte: the reference probes twelve bytes
 * because the twelfth is a detection field even though it belongs to the
 * payload. */
/* Top eight bits of the nine-bit MSB-first CLEAR code that opens every
 * stream. */

/* The container carries no method field - the magic is the codec - so parse
 * stamps this one synthetic value and decode refuses anything else. Treating
 * an unrecognised value as stored would hand the caller garbage that looks
 * exactly like data. */

/* The plaintext length is attacker-controlled, so the allocation it drives
 * is capped. */

/* The single payload is a complete NewWave LZW stream. Unlike the K-BOOM
 * dialect the stream does carry an END code, but the header's length is
 * still the success test: the reference keeps an overrunning final phrase
 * and then fails its exact-size comparison, and the codec does the same. */
static bool xx_lzwd_decode(Abstractformat *self, const xx_lzwd_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd)
{
    uint8_t *input;
    uint8_t *output;
    size_t written = 0U;

    *out = NULL;
    *out_size = 0U;
    if (!self || !member) return false;
    if (pd && xx_pd_is_stopped(pd)) return false;
    if (member->method != XX_LZWD_METHOD_LZW) return false;
    if (member->compressed_size < 1 || member->uncompressed_size < 1) {
        return false;
    }
    if (member->compressed_size > XX_LZWD_MAX_DECODED || member->uncompressed_size > XX_LZWD_MAX_DECODED) {
        return false;
    }

    input = (uint8_t *)xx_mem_alloc((size_t)member->compressed_size);
    if (!input) return false;
    if (!xx_lzwd_read_at(self, member->data_offset, input, (size_t)member->compressed_size)) {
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
    /* Exactly the declared plaintext length, or nothing. The format carries
     * no checksum, so this equality is the whole of extraction's correctness
     * check, and a short decode reported as success is the one failure the
     * caller cannot detect. */
    if (!xx_lzwvariants_newwave_decode_memory(input, (size_t)member->compressed_size, output, (size_t)member->uncompressed_size, &written) ||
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

void xx_lzwd_init(xx_lzwd *archive, xx_io_device *device, int64_t base_address)
XX_ARCHIVE_INIT_BODY(archive, device, base_address, XX_ENDIAN_LITTLE, XX_FILE_TYPE_LZWD,
    "application/x-newwave-lzw", "lzw", xx_lzwd, archive->format.destroy = xx_lzwd_vtable_destroy;)

xx_lzwd *xx_lzwd_create(xx_io_device *device, int64_t base_address)
{
    xx_lzwd *archive = (xx_lzwd *)xx_mem_alloc(sizeof(*archive));

    if (!archive) return NULL;
    xx_lzwd_init(archive, device, base_address);
    return archive;
}

void xx_lzwd_destroy(xx_lzwd *archive)
XX_ARCHIVE_DESTROY_BODY(archive)

void xx_lzwd_free(xx_lzwd *archive)
XX_ARCHIVE_FREE_BODY(archive, xx_lzwd_destroy)

static void xx_lzwd_vtable_destroy(Abstractformat *self)
{
    xx_lzwd_destroy((xx_lzwd *)self);
}

/* -------------------------------------------------------------- format -- */

bool xx_lzwd_check_is_valid(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_VALID_BODY(xx_lzwd_stream, xx_lzwd_parse, xx_lzwd_stream_free)
}

bool xx_lzwd_handle_base_info(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_HANDLE_BASE_BODY(xx_lzwd, xx_lzwd_stream, xx_lzwd_parse, xx_lzwd_stream_free)
}

int64_t xx_lzwd_get_format_size(Abstractformat *self, xx_pd_struct *pd)
{
    return xx_archive_size_cached(self, pd, 0, true);
}

uint64_t xx_lzwd_get_number_of_archive_records(Abstractformat *self, xx_pd_struct *pd)
{
    if (!self || (!self->base_info_handled && !xx_format_handle_base_info(self, pd))) {
        return 0U;
    }
    return self->is_valid ? ((xx_lzwd *)self)->number_of_records : 0U;
}

/* ------------------------------------------------------------- records -- */

static bool xx_lzwd_set_record(xx_archive_record *record, const xx_lzwd_member *member)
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

xx_archive_record_state *xx_lzwd_create_archive_records_reading(Abstractformat *self, const xx_list_s *options, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_CREATE_BODY(xx_lzwd_stream, xx_lzwd_parse, xx_lzwd_stream_free, xx_lzwd_set_record)
}

const xx_archive_record *xx_lzwd_get_current_archive_record(Abstractformat *self, xx_archive_record_state *state)
{
    return self && state && state->format == self && state->has_record ? &state->current_record : NULL;
}

bool xx_lzwd_archive_record_move_to_next(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_NEXT_BODY(xx_lzwd_stream, xx_lzwd_set_record)
}

XX_ARCHIVE_DEFINE_DECODED_UNPACK_ADAPTERS(xx_lzwd_unpack_current_archive_record_b14, xx_lzwd_stream, xx_lzwd_member, xx_lzwd_decode, xx_lzwd_path_safe)
bool xx_lzwd_unpack_current_archive_record(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    return xx_archive_unpack_decoded_legacy(self, state, &xx_lzwd_unpack_current_archive_record_b14_ops, pd);
}

void xx_lzwd_free_archive_records_reading(Abstractformat *self, xx_archive_record_state *state)
{
    (void)self;
    xx_archive_record_state_free(state);
}
