#include "../../xx_archive_reader_common.h"
#include "../../xx_archive_unpack_helpers.h"
#include "../../xx_archive_reader_templates.h"
#include "../../xx_archive_record_helpers.h"
#include "../../xx_archive_name_policy.h"
#include "../../xx_format_io_helpers.h"
/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * CMS XEDIT PACK / COPYFILE PACK containers.
 *
 *   0x00  0x00 0x01           fixed
 *   0x02  0x40                EBCDIC blank
 *   0x03  0xc6 or 0xe5        EBCDIC 'F' or 'V', the record format
 *   0x04  four bytes          not interpreted by the reference
 *   0x08  the packed stream, running to end-of-file
 *
 * There is ONE member, no member table, no name, no timestamp and no CRC.
 * The packed size is simply the file size minus eight.
 *
 * The codec is a plain run/literal byte coder - no dictionary, no bit
 * packing. Every count is biased by one, the 16-bit counts are BIG endian
 * (mainframe order), and 0xFF ends the stream. The output stays in EBCDIC;
 * the reference applies no code-page translation, so neither does this.
 *
 * THE CONTAINER NEVER STORES THE PLAINTEXT LENGTH. parse measures it with
 * xx_xeditpack_scan_memory(), which runs the very same walk as the decoder
 * with the output discarded, so the two can never disagree about where a
 * damaged stream ends.
 *
 * A TRUNCATED STREAM IS NOT AN ERROR in this format: a literal copy that runs
 * past the end still emits the bytes that ARE present and only then ends the
 * walk, while a run opcode with incomplete operands emits nothing. That is
 * why measuring and decoding must come from one implementation - a reader
 * that measured with its own walk would produce a length the decoder cannot
 * reach, and every damaged member would fail extraction.
 */

#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/formats/archive/xeditpack/xx_xeditpack.h"
#include "../../common/xx_format_options.h"

#include "xxfclib/algo/store/xx_store.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/strings/xx_string.h"
#include "xxfclib/algo/xeditpack/xx_xeditpack.h"

#include <stdio.h>

#define XX_XEDITPACK_COPY_CHUNK (64 * 1024)

typedef struct xx_xeditpack_member_s {
    char *name;
    int64_t header_offset;
    int64_t header_size;
    int64_t data_offset;
    int64_t compressed_size;
    int64_t uncompressed_size;
    uint32_t method;
    uint64_t timestamp;
    bool is_folder;
} xx_xeditpack_member;

typedef struct xx_xeditpack_stream_s {
    xx_xeditpack_member *items;
    size_t count;
    size_t index;
    int64_t archive_size;
} xx_xeditpack_stream;

static void xx_xeditpack_vtable_destroy(Abstractformat *self);

/* ------------------------------------------------------------- helpers -- */

static bool xx_xeditpack_read_at(Abstractformat *self, int64_t offset, uint8_t *buffer, size_t size)
{
    return xx_format_read_exact_abs(self ? self->device : NULL, offset, buffer, size, SIZE_MAX);
}

static bool xx_xeditpack_range_within(int64_t total, int64_t offset, int64_t size)
{
    return offset >= 0 && size >= 0 && offset <= total && size <= total - offset;
}

/* Refuse anything that would escape the extraction directory. */
static bool xx_xeditpack_path_safe(const char *name)
{
    return xx_archive_name_policy_ok(name, XX_NAME_LEGACY_SLASH_PARENT);
}

static void xx_xeditpack_stream_free(void *pointer)
{
    XX_ARCHIVE_STREAM_FREE_BODY(xx_xeditpack_stream)
}

/* Append a member, taking ownership of @p name. */
static bool xx_xeditpack_add(xx_xeditpack_stream *stream, const xx_xeditpack_member *member)
{
    xx_xeditpack_member *grown = (xx_xeditpack_member *)xx_mem_realloc(stream->items, sizeof(*grown) * (stream->count + 1U));

    if (!grown) return false;
    stream->items = grown;
    stream->items[stream->count++] = *member;
    return true;
}

#define XX_XEDITPACK_HEADER_SIZE 8
#define XX_XEDITPACK_MIN_SIZE 9
#define XX_XEDITPACK_MAX_MEMBERS 1
#define XX_XEDITPACK_BLANK 0x40U
#define XX_XEDITPACK_FORMAT_FIXED 0xc6U
#define XX_XEDITPACK_FORMAT_VARIABLE 0xe5U
#define XX_XEDITPACK_MAX_DECODED ((int64_t)256 * 1024 * 1024)
#define XX_XEDITPACK_MEMBER_NAME "xeditpack_data"

/* Forward declarations: the parse and the decode
 * call into each other's helpers. */
static xx_xeditpack_stream *xx_xeditpack_parse(Abstractformat *self, xx_pd_struct *pd);
static bool xx_xeditpack_decode(Abstractformat *self, const xx_xeditpack_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd);

/* The header plus at least one opcode. */
/* Exactly one member; the cap exists only for shape. */

/* EBCDIC 'F' and 'V' - the record format, published unchanged as the
 * member's method because it is the only per-container field the format
 * carries. */

/* The walk's own ceiling, XX_XEDITPACK_MAX_OUTPUT (0x10000000), is what the
 * reference refuses a packed stream against; this is the allocation cap on
 * the measured result, and the smaller of the two always wins. */

/* The container stores no name at all - the reference takes one from the
 * device's file name - so this placeholder is the only truthful thing to
 * publish. */

static xx_xeditpack_stream *xx_xeditpack_parse(Abstractformat *self, xx_pd_struct *pd)
{
    xx_xeditpack_stream *stream;
    xx_xeditpack_member member;
    uint8_t header[XX_XEDITPACK_HEADER_SIZE];
    uint8_t *packed;
    char *name;
    int64_t total;
    int64_t span;
    int64_t compressed_size;
    size_t produced = 0U;
    bool measured;

    if (!self || !self->device || self->base_address < 0) return NULL;
    total = xx_io_total_size(self->device);
    if (total < self->base_address) return NULL;
    span = total - self->base_address;
    /* A header with no opcode behind it describes nothing. */
    if (span < XX_XEDITPACK_MIN_SIZE) return NULL;
    if (pd && xx_pd_is_stopped(pd)) return NULL;
    if (!xx_xeditpack_read_at(self, self->base_address, header, sizeof(header))) {
        return NULL;
    }

    /* FOUR BYTES ARE THE WHOLE HEADER CHECK. 0x00 0x01 0x40 and one of two
     * record-format bytes is everything the format offers - no magic string,
     * no length, no checksum - and the remaining four header bytes are not
     * interpreted even by the reference. Anything loosened here (accepting
     * any byte at 0x03, say) turns this into a two-byte signature that any
     * file beginning 00 01 would answer to. The second line of defence is
     * the measurement below. */
    if (header[0] != 0x00U || header[1] != 0x01U || header[2] != (uint8_t)XX_XEDITPACK_BLANK) {
        return NULL;
    }
    if (header[3] != (uint8_t)XX_XEDITPACK_FORMAT_FIXED && header[3] != (uint8_t)XX_XEDITPACK_FORMAT_VARIABLE) {
        return NULL;
    }

    compressed_size = span - XX_XEDITPACK_HEADER_SIZE;
    if (!xx_xeditpack_range_within(span, XX_XEDITPACK_HEADER_SIZE, compressed_size)) {
        return NULL;
    }
    /* The reference refuses a packed stream larger than the walk's own
     * output ceiling before it reads it; the same limit is applied here so a
     * crafted file cannot make this reader buffer more than that. */
    if (compressed_size > (int64_t)XX_XEDITPACK_MAX_OUTPUT || compressed_size > XX_XEDITPACK_MAX_DECODED) {
        return NULL;
    }

    packed = (uint8_t *)xx_mem_alloc((size_t)compressed_size);
    if (!packed) return NULL;
    if (!xx_xeditpack_read_at(self, self->base_address + XX_XEDITPACK_HEADER_SIZE, packed, (size_t)compressed_size)) {
        xx_mem_free(packed);
        return NULL;
    }
    if (pd && xx_pd_is_stopped(pd)) {
        xx_mem_free(packed);
        return NULL;
    }
    /* The plaintext length is stored nowhere, so it has to be measured, and
     * the measurement doubles as the detector: four header bytes alone would
     * match too often, while a payload that does not walk as run/literal
     * opcodes is not an XEDIT PACK stream whatever the header says. The
     * reference's ceiling is passed unchanged so the walk stops where the
     * reference's walk stops. */
    measured = xx_xeditpack_scan_memory(packed, (size_t)compressed_size, XX_XEDITPACK_MAX_OUTPUT, NULL, &produced);
    xx_mem_free(packed);
    if (!measured) return NULL;
    /* The scan already refuses an empty result; this repeats it because a
     * zero-length member would be published with a size the decode path
     * treats as a failure. */
    if (produced == 0U || (int64_t)produced > XX_XEDITPACK_MAX_DECODED) {
        return NULL;
    }
    /* Deliberately NOT checked: that the scan consumed the whole payload. A
     * stream ends at its own 0xFF and trailing slack after it is normal in
     * this format, unlike in a stream that ends only at end of input. */

    stream = (xx_xeditpack_stream *)xx_mem_alloc(sizeof(*stream));
    if (!stream) return NULL;
    xx_mem_zero(stream, sizeof(*stream));

    name = xx_str_dup(XX_XEDITPACK_MEMBER_NAME);
    if (!name) goto fail;
    if (!xx_xeditpack_path_safe(name)) {
        xx_str_free(name);
        goto fail;
    }

    xx_mem_zero(&member, sizeof(member));
    member.name = name;
    member.header_offset = self->base_address;
    member.header_size = XX_XEDITPACK_HEADER_SIZE;
    member.data_offset = self->base_address + XX_XEDITPACK_HEADER_SIZE;
    member.compressed_size = compressed_size;
    member.uncompressed_size = (int64_t)produced;
    /* The container's own record-format byte, unchanged. */
    member.method = (uint32_t)header[3];
    /* Neither a timestamp nor a CRC exists anywhere in the container. */
    member.timestamp = 0U;
    member.is_folder = false;

    if (!xx_xeditpack_add(stream, &member)) {
        xx_str_free(name);
        goto fail;
    }
    stream->archive_size = span;
    return stream;

fail:
    xx_xeditpack_stream_free(stream);
    return NULL;
}

static bool xx_xeditpack_decode(Abstractformat *self, const xx_xeditpack_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd)
{
    uint8_t *input;
    uint8_t *output;
    size_t written = 0U;

    *out = NULL;
    *out_size = 0U;
    if (!self || !member) return false;
    if (pd && xx_pd_is_stopped(pd)) return false;
    /* The header's record-format byte is published as the method. Only the
     * two the format defines exist; anything else means the member did not
     * come from this parse, and copying it through as stored would hand the
     * caller opcodes and call them text. */
    if (member->method != XX_XEDITPACK_FORMAT_FIXED && member->method != XX_XEDITPACK_FORMAT_VARIABLE) {
        return false;
    }
    if (member->compressed_size < 1 || member->compressed_size > XX_XEDITPACK_MAX_DECODED) {
        return false;
    }
    if (member->uncompressed_size < 1 || member->uncompressed_size > XX_XEDITPACK_MAX_DECODED) {
        return false;
    }

    input = (uint8_t *)xx_mem_alloc((size_t)member->compressed_size);
    if (!input) return false;
    if (!xx_xeditpack_read_at(self, member->data_offset, input, (size_t)member->compressed_size)) {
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
    /* The measured length is both the capacity and the exact expected
     * output: the entry point fails rather than truncating when the stream
     * encodes more than the buffer holds, and the equality below rejects a
     * stream that produced less than parse measured. Between them, a member
     * can never be reported as decoded when it is short. */
    if (!xx_xeditpack_decode_memory(input, (size_t)member->compressed_size, output, (size_t)member->uncompressed_size, &written) ||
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

void xx_xeditpack_init(xx_xeditpack *archive, xx_io_device *device, int64_t base_address)
XX_ARCHIVE_INIT_BODY(archive, device, base_address, XX_ENDIAN_BIG, XX_FILE_TYPE_XEDITPACK,
    "application/x-xedit-pack", "pak", xx_xeditpack, archive->format.destroy = xx_xeditpack_vtable_destroy;)

xx_xeditpack *xx_xeditpack_create(xx_io_device *device, int64_t base_address)
{
    xx_xeditpack *archive = (xx_xeditpack *)xx_mem_alloc(sizeof(*archive));

    if (!archive) return NULL;
    xx_xeditpack_init(archive, device, base_address);
    return archive;
}

void xx_xeditpack_destroy(xx_xeditpack *archive)
XX_ARCHIVE_DESTROY_BODY(archive)

void xx_xeditpack_free(xx_xeditpack *archive)
XX_ARCHIVE_FREE_BODY(archive, xx_xeditpack_destroy)

static void xx_xeditpack_vtable_destroy(Abstractformat *self)
{
    xx_xeditpack_destroy((xx_xeditpack *)self);
}

/* -------------------------------------------------------------- format -- */

bool xx_xeditpack_check_is_valid(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_VALID_BODY(xx_xeditpack_stream, xx_xeditpack_parse, xx_xeditpack_stream_free)
}

bool xx_xeditpack_handle_base_info(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_HANDLE_BASE_BODY(xx_xeditpack, xx_xeditpack_stream, xx_xeditpack_parse, xx_xeditpack_stream_free)
}

int64_t xx_xeditpack_get_format_size(Abstractformat *self, xx_pd_struct *pd)
{
    return xx_archive_size_cached(self, pd, 0, true);
}

uint64_t xx_xeditpack_get_number_of_archive_records(Abstractformat *self, xx_pd_struct *pd)
{
    if (!self || (!self->base_info_handled && !xx_format_handle_base_info(self, pd))) {
        return 0U;
    }
    return self->is_valid ? ((xx_xeditpack *)self)->number_of_records : 0U;
}

/* ------------------------------------------------------------- records -- */

static bool xx_xeditpack_set_record(xx_archive_record *record, const xx_xeditpack_member *member)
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

xx_archive_record_state *xx_xeditpack_create_archive_records_reading(Abstractformat *self, const xx_list_s *options, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_CREATE_BODY(xx_xeditpack_stream, xx_xeditpack_parse, xx_xeditpack_stream_free, xx_xeditpack_set_record)
}

const xx_archive_record *xx_xeditpack_get_current_archive_record(Abstractformat *self, xx_archive_record_state *state)
{
    return self && state && state->format == self && state->has_record ? &state->current_record : NULL;
}

bool xx_xeditpack_archive_record_move_to_next(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_NEXT_BODY(xx_xeditpack_stream, xx_xeditpack_set_record)
}

XX_ARCHIVE_DEFINE_DECODED_UNPACK_ADAPTERS(xx_xeditpack_unpack_current_archive_record_b14, xx_xeditpack_stream, xx_xeditpack_member, xx_xeditpack_decode, xx_xeditpack_path_safe)
bool xx_xeditpack_unpack_current_archive_record(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    return xx_archive_unpack_decoded_legacy(self, state, &xx_xeditpack_unpack_current_archive_record_b14_ops, pd);
}

void xx_xeditpack_free_archive_records_reading(Abstractformat *self, xx_archive_record_state *state)
{
    (void)self;
    xx_archive_record_state_free(state);
}
