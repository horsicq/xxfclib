/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Stylus dictionary containers.
 *
 *   0x00  'D' 'P' 0x1a 0x07     magic; the 0x1a/0x07 pair is part of it
 *   0x04  u16 LE container version, always 1
 *   0x06  u8  stream kind, always 3
 *   0x07  three bytes "SDC"     payload tag, compared CASE-INSENSITIVELY,
 *                               which is what the reference implementation
 *                               does; lowercase "sdc" occurs in the wild
 *   0x0a  two bytes             not interpreted by the reference
 *   0x0c  u32 LE CRC-32 of the plaintext (the standard 0xedb88320 variant);
 *                compared after decode
 *   0x10  the SDC stream, running to end-of-file
 *
 * There is ONE member, no member table, no name and no timestamp. The packed
 * size is simply the file size minus sixteen.
 *
 * THE CONTAINER NEVER STORES THE PLAINTEXT LENGTH. The only way to learn it
 * is to run the codec, so parse calls xx_stylus_scan_memory() over the whole
 * payload; the same core then decodes it, so the measurement and the decode
 * can never disagree.
 *
 * The codec is XOR-0xB5 obfuscated LZSS over a zero-filled 4 KiB ring with a
 * +18 match bias, and it has no end marker: the stream ends when the input
 * runs out.
 *
 * DIVERGENCE FROM THE REFERENCE, stated plainly: the reference publishes a
 * member with an UNKNOWN (-1) plaintext size when the payload exceeds its
 * 64 MiB measuring cap. This reader's member contract has no "unknown size"
 * value - every member carries a concrete uncompressed_size - so a payload
 * above the same 64 MiB cap is rejected outright rather than published with
 * an invented length.
 */

#include "../../xx_archive_reader_common.h"
#include "../../xx_archive_unpack_helpers.h"
#include "../../xx_archive_reader_templates.h"
#include "../../xx_archive_record_helpers.h"
#include "../../xx_archive_name_policy.h"
#include "../../xx_format_io_helpers.h"
#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/algo/crc/xx_crc.h"
#include "xxfclib/formats/document/stylus/xx_stylus.h"
#include "../../common/xx_format_options.h"

#include "xxfclib/algo/store/xx_store.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/strings/xx_string.h"
#include "xxfclib/algo/stylus/xx_stylus.h"

#include <stdio.h>
#include "xxfclib/data/xx_data.h"

#define XX_STYLUS_COPY_CHUNK (64 * 1024)

typedef struct xx_stylus_member_s {
    char *name;
    int64_t header_offset;
    int64_t header_size;
    int64_t data_offset;
    int64_t compressed_size;
    int64_t uncompressed_size;
    uint32_t method;
    uint32_t crc32; /* header +0x0c */
    uint64_t timestamp;
    bool is_folder;
} xx_stylus_member;

typedef struct xx_stylus_stream_s {
    xx_stylus_member *items;
    size_t count;
    size_t index;
    int64_t archive_size;
} xx_stylus_stream;

static void xx_stylus_vtable_destroy(Abstractformat *self);

/* ------------------------------------------------------------- helpers -- */

static bool xx_stylus_read_at(Abstractformat *self, int64_t offset, uint8_t *buffer, size_t size)
{
    return xx_format_read_exact_abs(self ? self->device : NULL, offset, buffer, size, SIZE_MAX);
}

static bool xx_stylus_range_within(int64_t total, int64_t offset, int64_t size)
{
    return offset >= 0 && size >= 0 && offset <= total && size <= total - offset;
}

/* Refuse anything that would escape the extraction directory. */
static bool xx_stylus_path_safe(const char *name)
{
    return xx_archive_name_policy_ok(name, XX_NAME_LEGACY_SLASH_PARENT);
}

static void xx_stylus_stream_free(void *pointer)
{
    XX_ARCHIVE_STREAM_FREE_BODY(xx_stylus_stream)
}

/* Append a member, taking ownership of @p name. */
static bool xx_stylus_add(xx_stylus_stream *stream, const xx_stylus_member *member)
{
    xx_stylus_member *grown = (xx_stylus_member *)xx_mem_realloc(stream->items, sizeof(*grown) * (stream->count + 1U));

    if (!grown) return false;
    stream->items = grown;
    stream->items[stream->count++] = *member;
    return true;
}

#define XX_STYLUS_HEADER_SIZE 16
#define XX_STYLUS_CRC32_OFFSET 0x0c
#define XX_STYLUS_MAX_MEMBERS 1
#define XX_STYLUS_MAX_MEASURE_SIZE ((int64_t)0x4000000)
#define XX_STYLUS_MEMBER_NAME "stylus_data.sdc"
#define XX_STYLUS_KIND_SDC 3U
#define XX_STYLUS_MAX_DECODED ((int64_t)256 * 1024 * 1024)

/* Forward declarations: the parse and the decode
 * call into each other's helpers. */
static uint8_t xx_stylus_to_lower(uint8_t character);
static xx_stylus_stream *xx_stylus_parse(Abstractformat *self, xx_pd_struct *pd);
static bool xx_stylus_decode(Abstractformat *self, const xx_stylus_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd);

/* Exactly one member; the cap exists only for shape. */

/* The reference's measuring cap. Beyond it the reference publishes an unknown
 * plaintext size; this reader has no way to say "unknown", so the cap becomes
 * a rejection instead. See the DIVERGENCE note in the file comment. */

/* The base name is stored nowhere in the container - the reference takes it
 * from the device's file name - so this placeholder plus the format's own
 * extension is the only truthful thing to publish. */

static uint8_t xx_stylus_to_lower(uint8_t character)
{
    return (character >= 'A' && character <= 'Z') ? (uint8_t)(character + 0x20U) : character;
}

static xx_stylus_stream *xx_stylus_parse(Abstractformat *self, xx_pd_struct *pd)
{
    xx_stylus_stream *stream;
    xx_stylus_member member;
    uint8_t header[XX_STYLUS_HEADER_SIZE];
    uint8_t *packed;
    char *name;
    int64_t total;
    int64_t span;
    int64_t compressed_size;
    size_t produced = 0U;
    size_t consumed = 0U;
    bool measured;

    if (!self || !self->device || self->base_address < 0) return NULL;
    total = xx_io_total_size(self->device);
    if (total < self->base_address) return NULL;
    span = total - self->base_address;
    /* A header with no payload behind it describes nothing. */
    if (span <= XX_STYLUS_HEADER_SIZE) return NULL;
    if (pd && xx_pd_is_stopped(pd)) return NULL;
    if (!xx_stylus_read_at(self, self->base_address, header, sizeof(header))) {
        return NULL;
    }

    /* Four bytes of magic. The 0x1a/0x07 pair is as much a part of it as the
     * two letters - "DP" alone is two bytes of ASCII and would match
     * constantly. */
    if (header[0] != 'D' || header[1] != 'P' || header[2] != 0x1aU || header[3] != 0x07U) {
        return NULL;
    }
    /* The version and the stream-kind byte are both fixed constants in this
     * format. Together with the payload tag they are what turns four bytes of
     * magic into a ten-byte invariant, and they are the checks a later reader
     * will be tempted to loosen as "probably just informational". There is no
     * member table, no length field and no terminator behind them - if these
     * go, the format has no false-positive defence left except the CRC, which
     * is compared at extraction only (xx_stylus_decode). */
    if (xx_data_get_u16(header + 4, 2, 0, false) != 1U) return NULL;
    if (header[6] != (uint8_t)XX_STYLUS_KIND_SDC) return NULL;
    /* Case-insensitive on purpose: the reference compares the tag that way
     * and lowercase "sdc" occurs in the wild. */
    if (xx_stylus_to_lower(header[7]) != 's' || xx_stylus_to_lower(header[8]) != 'd' || xx_stylus_to_lower(header[9]) != 'c') {
        return NULL;
    }

    compressed_size = span - XX_STYLUS_HEADER_SIZE;
    if (!xx_stylus_range_within(span, XX_STYLUS_HEADER_SIZE, compressed_size)) {
        return NULL;
    }
    /* See the DIVERGENCE note: measuring is mandatory here, so the
     * reference's measuring cap becomes this reader's size limit. */
    if (compressed_size > XX_STYLUS_MAX_MEASURE_SIZE) return NULL;

    packed = (uint8_t *)xx_mem_alloc((size_t)compressed_size);
    if (!packed) return NULL;
    if (!xx_stylus_read_at(self, self->base_address + XX_STYLUS_HEADER_SIZE, packed, (size_t)compressed_size)) {
        xx_mem_free(packed);
        return NULL;
    }
    if (pd && xx_pd_is_stopped(pd)) {
        xx_mem_free(packed);
        return NULL;
    }
    /* The plaintext length is stored nowhere, so it has to be measured. The
     * scan runs the very same core as the decode with the output discarded,
     * so a member that measures here is a member that decodes. A payload that
     * does NOT measure is not a Stylus stream, whatever the header says -
     * this is the format's second line of defence. */
    measured = xx_stylus_scan_memory(packed, (size_t)compressed_size, (size_t)XX_STYLUS_MAX_DECODED, &consumed, &produced);
    xx_mem_free(packed);
    if (!measured) return NULL;
    /* The format has no end marker: the stream ends when the input runs out,
     * so a scan that stopped early means trailing bytes that belong to no
     * stream. */
    if (consumed != (size_t)compressed_size) return NULL;
    if (produced == 0U || (int64_t)produced > XX_STYLUS_MAX_DECODED) {
        return NULL;
    }

    stream = (xx_stylus_stream *)xx_mem_alloc(sizeof(*stream));
    if (!stream) return NULL;
    xx_mem_zero(stream, sizeof(*stream));

    name = xx_str_dup(XX_STYLUS_MEMBER_NAME);
    if (!name) goto fail;
    if (!xx_stylus_path_safe(name)) {
        xx_str_free(name);
        goto fail;
    }

    xx_mem_zero(&member, sizeof(member));
    member.name = name;
    member.header_offset = self->base_address;
    member.header_size = XX_STYLUS_HEADER_SIZE;
    member.data_offset = self->base_address + XX_STYLUS_HEADER_SIZE;
    member.compressed_size = compressed_size;
    member.uncompressed_size = (int64_t)produced;
    member.method = XX_STYLUS_KIND_SDC;
    member.crc32 = xx_data_get_u32(header + XX_STYLUS_CRC32_OFFSET, 4, 0, false);
    /* The container carries a plaintext CRC-32 at +0x0c but no timestamp of
     * any kind; reporting anything but zero would be an invention. */
    member.timestamp = 0U;
    member.is_folder = false;

    if (!xx_stylus_add(stream, &member)) {
        xx_str_free(name);
        goto fail;
    }
    stream->archive_size = span;
    return stream;

fail:
    xx_stylus_stream_free(stream);
    return NULL;
}

/* The container's own stream-kind byte at +0x06. It is the closest thing the
 * format has to a method field, so it is published unchanged and decode
 * refuses anything else: silently treating an unknown kind as stored would
 * hand the caller XORed LZSS codes and call them a dictionary. */

/* Both the scan ceiling in parse and the allocation cap here, so the two can
 * never disagree about what is too large. */

static bool xx_stylus_decode_raw(Abstractformat *self, const xx_stylus_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd)
{
    uint8_t *input;
    uint8_t *output;
    size_t written = 0U;

    *out = NULL;
    *out_size = 0U;
    if (!self || !member) return false;
    if (pd && xx_pd_is_stopped(pd)) return false;
    if (member->method != XX_STYLUS_KIND_SDC) return false;
    if (member->compressed_size < 1 || member->compressed_size > XX_STYLUS_MAX_DECODED) {
        return false;
    }
    if (member->uncompressed_size < 1 || member->uncompressed_size > XX_STYLUS_MAX_DECODED) {
        return false;
    }

    input = (uint8_t *)xx_mem_alloc((size_t)member->compressed_size);
    if (!input) return false;
    if (!xx_stylus_read_at(self, member->data_offset, input, (size_t)member->compressed_size)) {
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
    /* The stream has no end marker, so the measured length IS the stop
     * condition: xx_stylus_decode_memory() succeeds only when it filled the
     * buffer exactly, which is what keeps a truncated payload from being
     * reported as a short but successful member. */
    if (!xx_stylus_decode_memory(input, (size_t)member->compressed_size, output, (size_t)member->uncompressed_size, &written) ||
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

/* Decode, then compare the header's CRC-32 at +0x0c (zlib, start 0) with the
 * plaintext. The codec has no end marker and no stored length, so this is
 * the only thing that can tell a damaged stream from an intact one.
 * Measured: 9 of 9 corpus files match. */
static bool xx_stylus_decode(Abstractformat *self, const xx_stylus_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd)
{
    if (!xx_stylus_decode_raw(self, member, out, out_size, pd)) return false;
    if (xx_crc32_calc(0U, *out, *out_size) != member->crc32) {
        xx_mem_free(*out);
        *out = NULL;
        *out_size = 0U;
        xx_pd_set_error(pd, XXFC_ERR_INVALID_ARG, "Stylus member CRC-32 mismatch");
        return false;
    }
    return true;
}

/* ---------------------------------------------------------- lifecycle --- */

void xx_stylus_init(xx_stylus *archive, xx_io_device *device, int64_t base_address)
XX_ARCHIVE_INIT_BODY(archive, device, base_address, XX_ENDIAN_LITTLE, XX_FILE_TYPE_STYLUS,
    "application/x-stylus-dictionary", "sdc", xx_stylus, archive->format.destroy = xx_stylus_vtable_destroy;)

xx_stylus *xx_stylus_create(xx_io_device *device, int64_t base_address)
XX_ARCHIVE_CREATE_EARLY_BODY(xx_stylus, archive, xx_stylus_init, device, base_address)

void xx_stylus_destroy(xx_stylus *archive)
XX_ARCHIVE_DESTROY_BODY(archive)

void xx_stylus_free(xx_stylus *archive)
{
    if (!archive) return;
    xx_stylus_destroy(archive);
    xx_mem_free(archive);
}

static void xx_stylus_vtable_destroy(Abstractformat *self)
{
    xx_stylus_destroy((xx_stylus *)self);
}

/* -------------------------------------------------------------- format -- */

bool xx_stylus_check_is_valid(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_VALID_BODY(xx_stylus_stream, xx_stylus_parse, xx_stylus_stream_free)
}

bool xx_stylus_handle_base_info(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_HANDLE_BASE_BODY(xx_stylus, xx_stylus_stream, xx_stylus_parse, xx_stylus_stream_free)
}

int64_t xx_stylus_get_format_size(Abstractformat *self, xx_pd_struct *pd)
{
    return xx_archive_size_cached(self, pd, 0, true);
}

uint64_t xx_stylus_get_number_of_archive_records(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_COUNT_CACHED_BODY(self, pd, ((xx_stylus *)self)->number_of_records, true)
}

/* ------------------------------------------------------------- records -- */

static bool xx_stylus_set_record(xx_archive_record *record, const xx_stylus_member *member)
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

xx_archive_record_state *xx_stylus_create_archive_records_reading(Abstractformat *self, const xx_list_s *options, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_CREATE_BODY(xx_stylus_stream, xx_stylus_parse, xx_stylus_stream_free, xx_stylus_set_record)
}

const xx_archive_record *xx_stylus_get_current_archive_record(Abstractformat *self, xx_archive_record_state *state)
{
    return self && state && state->format == self && state->has_record ? &state->current_record : NULL;
}

bool xx_stylus_archive_record_move_to_next(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_NEXT_BODY(xx_stylus_stream, xx_stylus_set_record)
}

XX_ARCHIVE_DEFINE_DECODED_UNPACK_ADAPTERS(xx_stylus_unpack, xx_stylus_stream, xx_stylus_member, xx_stylus_decode, xx_stylus_path_safe)
bool xx_stylus_unpack_current_archive_record(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    return xx_archive_unpack_decoded_legacy(self, state, &xx_stylus_unpack_ops, pd);
}

void xx_stylus_free_archive_records_reading(Abstractformat *self, xx_archive_record_state *state)
{
    (void)self;
    xx_archive_record_state_free(state);
}
