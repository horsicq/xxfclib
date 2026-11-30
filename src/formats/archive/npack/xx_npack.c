#include "../../xx_archive_reader_common.h"
#include "../../xx_archive_unpack_helpers.h"
#include "../../xx_archive_reader_templates.h"
#include "../../xx_archive_record_helpers.h"
#include "../../xx_archive_name_policy.h"
#include "../../xx_format_io_helpers.h"
/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Symantec NPack containers.
 *
 *   header, 5 bytes at offset 0:
 *     0x00  5 bytes  magic, "MSTSM"
 *
 *   payload: everything from offset 5 to end of file; one Stac LZS block,
 *     an MSB-first bit stream over a 2048-byte zero-filled history window.
 *
 * That is the entire container. There is no member count, no name, no size
 * field, no timestamp and no method byte - five ASCII bytes and a bit
 * stream. Detection therefore cannot lean on the header at all: the only
 * real evidence is that the bit stream walks cleanly to its stop code and
 * that the stop code falls inside the last byte of the file.
 *
 * Because no plaintext length is stored, parse measures the block with
 * xx_npack_scan_memory() and publishes the measured value. That scan runs
 * the identical core routine as the decoder, so the measure and the later
 * decode can never disagree.
 *
 * The container keeps no name of its own: the installer encodes it by
 * replacing the last character of the original file name with '$', which is
 * why the canonical extension is "$". The single member is listed as
 * "npack_data", matching the reference extractor's fallback.
 */

#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/formats/archive/npack/xx_npack.h"
#include "../../common/xx_format_options.h"

#include "xxfclib/algo/store/xx_store.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/strings/xx_string.h"
#include "xxfclib/algo/npack/xx_npack.h"

#include <stdio.h>

#define XX_NPACK_COPY_CHUNK (64 * 1024)

typedef struct xx_npack_member_s {
    char *name;
    int64_t header_offset;
    int64_t header_size;
    int64_t data_offset;
    int64_t compressed_size;
    int64_t uncompressed_size;
    uint32_t method;
    uint64_t timestamp;
    bool is_folder;
} xx_npack_member;

typedef struct xx_npack_stream_s {
    xx_npack_member *items;
    size_t count;
    size_t index;
    int64_t archive_size;
} xx_npack_stream;

static void xx_npack_vtable_destroy(Abstractformat *self);

/* ------------------------------------------------------------- helpers -- */

static bool xx_npack_read_at(Abstractformat *self, int64_t offset, uint8_t *buffer, size_t size)
{
    return xx_format_read_exact_abs(self ? self->device : NULL, offset, buffer, size, SIZE_MAX);
}

static XXFC_MAYBE_UNUSED bool xx_npack_range_within(int64_t total, int64_t offset, int64_t size)
{
    return offset >= 0 && size >= 0 && offset <= total && size <= total - offset;
}

/* Refuse anything that would escape the extraction directory. */
static bool xx_npack_path_safe(const char *name)
{
    return xx_archive_name_policy_ok(name, XX_NAME_LEGACY_SLASH_PARENT);
}

static void xx_npack_stream_free(void *pointer)
{
    XX_ARCHIVE_STREAM_FREE_BODY(xx_npack_stream)
}

/* Append a member, taking ownership of @p name. */
static bool xx_npack_add(xx_npack_stream *stream, const xx_npack_member *member)
{
    xx_npack_member *grown = (xx_npack_member *)xx_mem_realloc(stream->items, sizeof(*grown) * (stream->count + 1U));

    if (!grown) return false;
    stream->items = grown;
    stream->items[stream->count++] = *member;
    return true;
}

#define XX_NPACK_MAX_MEMBERS 1
#define XX_NPACK_MIN_PAYLOAD 2
#define XX_NPACK_MAGIC_SIZE 5
#define XX_NPACK_METHOD_LZS 0U
#define XX_NPACK_MAX_COMPRESSED ((int64_t)0x4000000)
#define XX_NPACK_MAX_DECODED ((int64_t)0x10000000)

/* Forward declarations: the parse and the decode
 * call into each other's helpers. */
static xx_npack_stream *xx_npack_parse(Abstractformat *self, xx_pd_struct *pd);
static bool xx_npack_decode(Abstractformat *self, const xx_npack_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd);

/* The container holds exactly one block; the cap exists only so the shared
 * shape of these readers is preserved. */

/* The shortest legal block is a bare stop code, one byte. A two-byte floor
 * keeps a 7-byte "MSTSM" + junk blob from probing as a container: with one
 * payload byte far too many random values walk to a stop code immediately. */

static xx_npack_stream *xx_npack_parse(Abstractformat *self, xx_pd_struct *pd)
{
    static const uint8_t magic[XX_NPACK_MAGIC_SIZE] = {(uint8_t)'M', (uint8_t)'S', (uint8_t)'T', (uint8_t)'S', (uint8_t)'M'};
    xx_npack_stream *stream = NULL;
    xx_npack_member member;
    uint8_t header[XX_NPACK_MAGIC_SIZE];
    uint8_t *payload = NULL;
    char *name = NULL;
    int64_t total;
    int64_t span;
    int64_t payload_size;
    size_t consumed = 0U;
    size_t produced = 0U;

    if (!self || !self->device || self->base_address < 0) return NULL;
    total = xx_io_total_size(self->device);
    if (total < self->base_address) return NULL;
    span = total - self->base_address;
    if (span < XX_NPACK_MAGIC_SIZE + XX_NPACK_MIN_PAYLOAD) return NULL;
    if (pd && xx_pd_is_stopped(pd)) return NULL;
    if (!xx_npack_read_at(self, self->base_address, header, sizeof(header))) {
        return NULL;
    }
    if (xx_rt_memcmp(header, magic, sizeof(magic)) != 0) return NULL;

    payload_size = span - XX_NPACK_MAGIC_SIZE;
    /* The block must be measured before a member can be published, and
     * measuring means buffering the payload. The reference falls back to a
     * prefix-only probe above 8 MiB, but that path yields no plaintext
     * length, and a member without one cannot be listed - so an oversized
     * container is refused outright rather than listed with a guessed size. */
    if (payload_size > XX_NPACK_MAX_COMPRESSED) return NULL;

    payload = (uint8_t *)xx_mem_alloc((size_t)payload_size);
    if (!payload) return NULL;
    if (!xx_npack_read_at(self, self->base_address + XX_NPACK_MAGIC_SIZE, payload, (size_t)payload_size)) {
        xx_mem_free(payload);
        return NULL;
    }
    if (pd && xx_pd_is_stopped(pd)) {
        xx_mem_free(payload);
        return NULL;
    }

    /* This walk is the whole of the format's identity. Five ASCII bytes match
     * far too much; what rejects a false positive is that the bit stream
     * parses to its stop code AND that the stop code lands inside the final
     * byte of the file. Both halves matter: dropping the stop-code
     * requirement accepts any prefix, and dropping the "consumed == payload"
     * requirement accepts any file that merely BEGINS with a valid block. */
    if (!xx_npack_scan_memory(payload, (size_t)payload_size, (size_t)XX_NPACK_MAX_DECODED, &consumed, &produced)) {
        xx_mem_free(payload);
        return NULL;
    }
    xx_mem_free(payload);
    payload = NULL;
    /* consumed is rounded up to a byte boundary, so equality here is exactly
     * "the block ends in the last byte of the container". */
    if ((int64_t)consumed != payload_size) return NULL;
    /* A block that decodes to nothing is a stop code and nothing else. */
    if (produced == 0U || (int64_t)produced > XX_NPACK_MAX_DECODED) {
        return NULL;
    }

    stream = (xx_npack_stream *)xx_mem_alloc(sizeof(*stream));
    if (!stream) return NULL;
    xx_mem_zero(stream, sizeof(*stream));

    /* The container stores no name at all. The reference extractor reuses the
     * container's own file name; that is not available here, so its fallback
     * name is used unconditionally. */
    name = xx_str_dup("npack_data");
    if (!name) goto fail;

    xx_mem_zero(&member, sizeof(member));
    member.name = name;
    member.header_offset = self->base_address;
    member.header_size = XX_NPACK_MAGIC_SIZE;
    member.data_offset = self->base_address + XX_NPACK_MAGIC_SIZE;
    member.compressed_size = payload_size;
    member.uncompressed_size = (int64_t)produced;
    member.method = XX_NPACK_METHOD_LZS;
    /* No timestamp anywhere in the container. */
    member.timestamp = 0U;
    member.is_folder = false;

    if (!xx_npack_add(stream, &member)) {
        xx_str_free(name);
        goto fail;
    }
    stream->archive_size = span;
    return stream;

fail:
    xx_npack_stream_free(stream);
    return NULL;
}

/* The container has no method field: the payload is always Stac LZS. Zero is
 * the only value parse publishes, and decode refuses anything else so that a
 * future method cannot be silently decoded as this one. */

/* The whole payload is buffered twice - once to measure, once to decode - so
 * the packed ceiling bounds a real allocation, not just a size field. The
 * largest known sample is 380 KB. */

/* One LZS block covering the whole payload, whose decoded length parse
 * measured. The decoder is output-driven and additionally requires the block
 * to reach its stop code, so a stream that would decode short is reported as
 * a failure rather than as a partially filled buffer. */
static bool xx_npack_decode(Abstractformat *self, const xx_npack_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd)
{
    uint8_t *input;
    uint8_t *output;
    size_t written = 0U;

    *out = NULL;
    *out_size = 0U;
    if (!self || !member) return false;
    if (pd && xx_pd_is_stopped(pd)) return false;
    if (member->method != XX_NPACK_METHOD_LZS) return false;
    if (member->compressed_size < 1 || member->uncompressed_size < 1) {
        return false;
    }
    if (member->compressed_size > XX_NPACK_MAX_COMPRESSED || member->uncompressed_size > XX_NPACK_MAX_DECODED) {
        return false;
    }

    input = (uint8_t *)xx_mem_alloc((size_t)member->compressed_size);
    if (!input) return false;
    /* data_offset already points past the magic; the codec is documented to
     * take the payload only. */
    if (!xx_npack_read_at(self, member->data_offset, input, (size_t)member->compressed_size)) {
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
    if (!xx_npack_decode_memory(input, (size_t)member->compressed_size, output, (size_t)member->uncompressed_size, &written) ||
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

void xx_npack_init(xx_npack *archive, xx_io_device *device, int64_t base_address)
XX_ARCHIVE_INIT_BODY(archive, device, base_address, XX_ENDIAN_LITTLE, XX_FILE_TYPE_NPACK,
    "application/x-npack", "$", xx_npack, archive->format.destroy = xx_npack_vtable_destroy;)

xx_npack *xx_npack_create(xx_io_device *device, int64_t base_address)
{
    xx_npack *archive = (xx_npack *)xx_mem_alloc(sizeof(*archive));

    if (!archive) return NULL;
    xx_npack_init(archive, device, base_address);
    return archive;
}

void xx_npack_destroy(xx_npack *archive)
XX_ARCHIVE_DESTROY_BODY(archive)

void xx_npack_free(xx_npack *archive)
XX_ARCHIVE_FREE_BODY(archive, xx_npack_destroy)

static void xx_npack_vtable_destroy(Abstractformat *self)
{
    xx_npack_destroy((xx_npack *)self);
}

/* -------------------------------------------------------------- format -- */

bool xx_npack_check_is_valid(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_VALID_BODY(xx_npack_stream, xx_npack_parse, xx_npack_stream_free)
}

bool xx_npack_handle_base_info(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_HANDLE_BASE_BODY(xx_npack, xx_npack_stream, xx_npack_parse, xx_npack_stream_free)
}

int64_t xx_npack_get_format_size(Abstractformat *self, xx_pd_struct *pd)
{
    return xx_archive_size_cached(self, pd, 0, true);
}

uint64_t xx_npack_get_number_of_archive_records(Abstractformat *self, xx_pd_struct *pd)
{
    if (!self || (!self->base_info_handled && !xx_format_handle_base_info(self, pd))) {
        return 0U;
    }
    return self->is_valid ? ((xx_npack *)self)->number_of_records : 0U;
}

/* ------------------------------------------------------------- records -- */

static bool xx_npack_set_record(xx_archive_record *record, const xx_npack_member *member)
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

xx_archive_record_state *xx_npack_create_archive_records_reading(Abstractformat *self, const xx_list_s *options, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_CREATE_BODY(xx_npack_stream, xx_npack_parse, xx_npack_stream_free, xx_npack_set_record)
}

const xx_archive_record *xx_npack_get_current_archive_record(Abstractformat *self, xx_archive_record_state *state)
{
    return self && state && state->format == self && state->has_record ? &state->current_record : NULL;
}

bool xx_npack_archive_record_move_to_next(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_NEXT_BODY(xx_npack_stream, xx_npack_set_record)
}

XX_ARCHIVE_DEFINE_DECODED_UNPACK_ADAPTERS(xx_npack_unpack_current_archive_record_b14, xx_npack_stream, xx_npack_member, xx_npack_decode, xx_npack_path_safe)
bool xx_npack_unpack_current_archive_record(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    return xx_archive_unpack_decoded_legacy(self, state, &xx_npack_unpack_current_archive_record_b14_ops, pd);
}

void xx_npack_free_archive_records_reading(Abstractformat *self, xx_archive_record_state *state)
{
    (void)self;
    xx_archive_record_state_free(state);
}
