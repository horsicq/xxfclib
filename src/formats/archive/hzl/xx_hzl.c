#include "../../xx_archive_reader_common.h"
#include "../../xx_archive_unpack_helpers.h"
#include "../../xx_archive_reader_templates.h"
#include "../../xx_archive_record_helpers.h"
#include "../../xx_archive_name_policy.h"
#include "../../xx_format_io_helpers.h"
/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * HZL single-file compressor output.
 *
 *   0x00  four bytes "!HZL"
 *   0x04  u32 LE uncompressed size (treated as signed: the container writes
 *         a 32-bit value and a negative one is a corrupt field, not a
 *         four-gigabyte member)
 *   0x08  u8  '.', always literally a dot
 *   0x09  three bytes, the original DOS extension, padded with spaces or
 *         NULs when it is shorter than three characters
 *   0x0c  the LZHUF stream, running to end-of-file
 *
 * There is one member, no member table, no CRC and no timestamp anywhere in
 * the container. The compressed size is simply the file size minus twelve.
 *
 * The original base name is not stored - only the extension is - so members
 * are published as a fixed base name with the stored extension appended.
 *
 * The codec is Yoshizaki/Okumura LZHUF in the sub-variant xx_hzl_decode_memory
 * implements (8 KiB ring prefilled with spaces, F = 60, N_CHAR = 314 with NO
 * stop code). Because the stream carries no terminator, the header's size
 * field is the only thing that ends the decode.
 */

#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/formats/archive/hzl/xx_hzl.h"
#include "../../common/xx_format_options.h"

#include "xxfclib/algo/store/xx_store.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/strings/xx_string.h"
#include "xxfclib/algo/hzl/xx_hzl.h"

#include <stdio.h>
#include "xxfclib/data/xx_data.h"

#define XX_HZL_COPY_CHUNK (64 * 1024)

typedef struct xx_hzl_member_s {
    char *name;
    int64_t header_offset;
    int64_t header_size;
    int64_t data_offset;
    int64_t compressed_size;
    int64_t uncompressed_size;
    uint32_t method;
    uint64_t timestamp;
    bool is_folder;
} xx_hzl_member;

typedef struct xx_hzl_stream_s {
    xx_hzl_member *items;
    size_t count;
    size_t index;
    int64_t archive_size;
} xx_hzl_stream;

static void xx_hzl_vtable_destroy(Abstractformat *self);

/* ------------------------------------------------------------- helpers -- */

static bool xx_hzl_read_at(Abstractformat *self, int64_t offset, uint8_t *buffer, size_t size)
{
    return xx_format_read_exact_abs(self ? self->device : NULL, offset, buffer, size, SIZE_MAX);
}

static bool xx_hzl_range_within(int64_t total, int64_t offset, int64_t size)
{
    return offset >= 0 && size >= 0 && offset <= total && size <= total - offset;
}

/* Refuse anything that would escape the extraction directory. */
static bool xx_hzl_path_safe(const char *name)
{
    return xx_archive_name_policy_ok(name, XX_NAME_LEGACY_SLASH_PARENT);
}

static void xx_hzl_stream_free(void *pointer)
{
    XX_ARCHIVE_STREAM_FREE_BODY(xx_hzl_stream)
}

/* Append a member, taking ownership of @p name. */
static bool xx_hzl_add(xx_hzl_stream *stream, const xx_hzl_member *member)
{
    xx_hzl_member *grown = (xx_hzl_member *)xx_mem_realloc(stream->items, sizeof(*grown) * (stream->count + 1U));

    if (!grown) return false;
    stream->items = grown;
    stream->items[stream->count++] = *member;
    return true;
}

#define XX_HZL_BASE_NAME "hzl_data"
#define XX_HZL_BASE_NAME_LENGTH 8
#define XX_HZL_HEADER_SIZE 12
#define XX_HZL_EXTENSION_SIZE 4
#define XX_HZL_MAX_MEMBERS 1
#define XX_HZL_MAX_UNCOMPRESSED ((int64_t)0x40000000)
#define XX_HZL_MAX_DECODED ((int64_t)256 * 1024 * 1024)
#define XX_HZL_METHOD_STORE 0U
#define XX_HZL_METHOD_LZHUF 1U

/* Forward declarations: the parse and the decode
 * call into each other's helpers. */
static bool xx_hzl_extension_char(uint8_t character);
static xx_hzl_stream *xx_hzl_parse(Abstractformat *self, xx_pd_struct *pd);
static bool xx_hzl_decode(Abstractformat *self, const xx_hzl_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd);

/* The base name is not stored anywhere in the container, only the
 * extension, so this placeholder is the only truthful thing to publish. */

/* A DOS extension character, or one of the two pad bytes that stand in for a
 * shorter extension. Keeping this set tight is half of what stops a chance
 * "!HZL" from being accepted. */
static bool xx_hzl_extension_char(uint8_t character)
{
    if (character >= 'A' && character <= 'Z') return true;
    if (character >= 'a' && character <= 'z') return true;
    if (character >= '0' && character <= '9') return true;
    if (character == '_' || character == '-' || character == '~') return true;
    return character == ' ' || character == 0U;
}

static xx_hzl_stream *xx_hzl_parse(Abstractformat *self, xx_pd_struct *pd)
{
    xx_hzl_stream *stream;
    xx_hzl_member member;
    uint8_t header[XX_HZL_HEADER_SIZE];
    char buffer[XX_HZL_BASE_NAME_LENGTH + XX_HZL_EXTENSION_SIZE + 1];
    char *name;
    int64_t total;
    int64_t span;
    int64_t compressed_size;
    int64_t uncompressed_size;
    size_t length;
    size_t index;
    uint32_t method;

    if (!self || !self->device || self->base_address < 0) return NULL;
    total = xx_io_total_size(self->device);
    if (total < self->base_address) return NULL;
    span = total - self->base_address;
    /* A header with no payload behind it describes nothing. */
    if (span <= XX_HZL_HEADER_SIZE) return NULL;
    if (pd && xx_pd_is_stopped(pd)) return NULL;
    if (!xx_hzl_read_at(self, self->base_address, header, sizeof(header))) {
        return NULL;
    }

    if (header[0] != '!' || header[1] != 'H' || header[2] != 'Z' || header[3] != 'L') {
        return NULL;
    }
    /* Four bytes of magic and nothing else would match far too often. The
     * literal dot at offset 8 is the format's only other invariant, and with
     * the three-character extension class behind it, it is what separates
     * "!HZL" from a random four-byte hit. Loosening either check costs the
     * format its entire false-positive defence - there is no checksum, no
     * member table and no terminator to fall back on. */
    if (header[8] != '.') return NULL;
    for (index = 9U; index < (size_t)XX_HZL_HEADER_SIZE; ++index) {
        if (!xx_hzl_extension_char(header[index])) return NULL;
    }

    /* Signed on purpose: the container writes a 32-bit value and a negative
     * one is a corrupt field. */
    uncompressed_size = (int64_t)(int32_t)xx_data_get_u32(header + 4, 4, 0, false);
    if (uncompressed_size < 0 || uncompressed_size > XX_HZL_MAX_UNCOMPRESSED) {
        return NULL;
    }
    compressed_size = span - XX_HZL_HEADER_SIZE;
    if (!xx_hzl_range_within(span, XX_HZL_HEADER_SIZE, compressed_size)) {
        return NULL;
    }

    if (uncompressed_size == 0) {
        /* A declared plaintext length of zero means the payload was stored,
         * not that the member is empty; the stream bytes are the member, so
         * the two sizes are made equal here rather than publishing a member
         * that claims to hold nothing. */
        method = XX_HZL_METHOD_STORE;
        uncompressed_size = compressed_size;
    } else {
        method = XX_HZL_METHOD_LZHUF;
    }

    /* base name + '.' + up to three extension characters. */
    for (index = 0U; index < (size_t)XX_HZL_BASE_NAME_LENGTH; ++index) {
        buffer[index] = XX_HZL_BASE_NAME[index];
    }
    length = (size_t)XX_HZL_BASE_NAME_LENGTH;
    for (index = 8U; index < (size_t)XX_HZL_HEADER_SIZE; ++index) {
        /* Both pad bytes end the extension; a bare dot is dropped with it. */
        if (header[index] == ' ' || header[index] == 0U) break;
        buffer[length++] = (char)header[index];
    }
    if (length == (size_t)XX_HZL_BASE_NAME_LENGTH + 1U) {
        /* Nothing followed the dot. */
        --length;
    }
    buffer[length] = '\0';

    stream = (xx_hzl_stream *)xx_mem_alloc(sizeof(*stream));
    if (!stream) return NULL;
    xx_mem_zero(stream, sizeof(*stream));

    name = xx_str_dup(buffer);
    if (!name) goto fail;
    if (!xx_hzl_path_safe(name)) {
        xx_str_free(name);
        goto fail;
    }

    xx_mem_zero(&member, sizeof(member));
    member.name = name;
    member.header_offset = self->base_address;
    member.header_size = XX_HZL_HEADER_SIZE;
    member.data_offset = self->base_address + XX_HZL_HEADER_SIZE;
    member.compressed_size = compressed_size;
    member.uncompressed_size = uncompressed_size;
    member.method = method;
    /* The container carries neither a timestamp nor a CRC. */
    member.timestamp = 0U;
    member.is_folder = false;

    if (!xx_hzl_add(stream, &member)) {
        xx_str_free(name);
        goto fail;
    }
    stream->archive_size = span;
    return stream;

fail:
    xx_hzl_stream_free(stream);
    return NULL;
}

/* Exactly one member; the cap exists only for shape. */

/* The container's own field is a signed 32-bit value; this is the reference
 * reader's sanity ceiling on it. */

/* The container has NO method field. These two numbers are derived from the
 * size field, exactly as the reference reader derives its handle method: a
 * declared plaintext length of zero means the payload was never compressed. */

static bool xx_hzl_decode(Abstractformat *self, const xx_hzl_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd)
{
    uint8_t *input;
    uint8_t *output;
    size_t written = 0U;

    *out = NULL;
    *out_size = 0U;
    if (!self || !member) return false;
    if (pd && xx_pd_is_stopped(pd)) return false;
    if (member->compressed_size < 1 || member->compressed_size > XX_HZL_MAX_DECODED) {
        return false;
    }
    /* Only the two derived methods exist; anything else means the parse
     * published something this decode does not understand, and treating it
     * as stored would hand the caller garbage. */
    if (member->method != XX_HZL_METHOD_STORE && member->method != XX_HZL_METHOD_LZHUF) {
        return false;
    }
    if (member->uncompressed_size < 1 || member->uncompressed_size > XX_HZL_MAX_DECODED) {
        return false;
    }

    input = (uint8_t *)xx_mem_alloc((size_t)member->compressed_size);
    if (!input) return false;
    if (!xx_hzl_read_at(self, member->data_offset, input, (size_t)member->compressed_size)) {
        xx_mem_free(input);
        return false;
    }
    if (pd && xx_pd_is_stopped(pd)) {
        xx_mem_free(input);
        return false;
    }

    if (member->method == XX_HZL_METHOD_STORE) {
        if (member->compressed_size != member->uncompressed_size) {
            xx_mem_free(input);
            return false;
        }
        *out = input;
        *out_size = (size_t)member->compressed_size;
        return true;
    }

    output = (uint8_t *)xx_mem_alloc((size_t)member->uncompressed_size);
    if (!output) {
        xx_mem_free(input);
        return false;
    }
    /* The stream has no terminator, so output_size IS the stop condition:
     * xx_hzl_decode_memory succeeds only when it produced exactly that many
     * bytes, which is what keeps a truncated stream from being reported as a
     * short but successful member. */
    if (!xx_hzl_decode_memory(input, (size_t)member->compressed_size, output, (size_t)member->uncompressed_size, &written) ||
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

void xx_hzl_init(xx_hzl *archive, xx_io_device *device, int64_t base_address)
XX_ARCHIVE_INIT_BODY(archive, device, base_address, XX_ENDIAN_LITTLE, XX_FILE_TYPE_HZL,
    "application/x-hzl", "hzl", xx_hzl, archive->format.destroy = xx_hzl_vtable_destroy;)

xx_hzl *xx_hzl_create(xx_io_device *device, int64_t base_address)
{
    xx_hzl *archive = (xx_hzl *)xx_mem_alloc(sizeof(*archive));

    if (!archive) return NULL;
    xx_hzl_init(archive, device, base_address);
    return archive;
}

void xx_hzl_destroy(xx_hzl *archive)
XX_ARCHIVE_DESTROY_BODY(archive)

void xx_hzl_free(xx_hzl *archive)
XX_ARCHIVE_FREE_BODY(archive, xx_hzl_destroy)

static void xx_hzl_vtable_destroy(Abstractformat *self)
{
    xx_hzl_destroy((xx_hzl *)self);
}

/* -------------------------------------------------------------- format -- */

bool xx_hzl_check_is_valid(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_VALID_BODY(xx_hzl_stream, xx_hzl_parse, xx_hzl_stream_free)
}

bool xx_hzl_handle_base_info(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_HANDLE_BASE_BODY(xx_hzl, xx_hzl_stream, xx_hzl_parse, xx_hzl_stream_free)
}

int64_t xx_hzl_get_format_size(Abstractformat *self, xx_pd_struct *pd)
{
    return xx_archive_size_cached(self, pd, 0, true);
}

uint64_t xx_hzl_get_number_of_archive_records(Abstractformat *self, xx_pd_struct *pd)
{
    if (!self || (!self->base_info_handled && !xx_format_handle_base_info(self, pd))) {
        return 0U;
    }
    return self->is_valid ? ((xx_hzl *)self)->number_of_records : 0U;
}

/* ------------------------------------------------------------- records -- */

static bool xx_hzl_set_record(xx_archive_record *record, const xx_hzl_member *member)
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

xx_archive_record_state *xx_hzl_create_archive_records_reading(Abstractformat *self, const xx_list_s *options, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_CREATE_BODY(xx_hzl_stream, xx_hzl_parse, xx_hzl_stream_free, xx_hzl_set_record)
}

const xx_archive_record *xx_hzl_get_current_archive_record(Abstractformat *self, xx_archive_record_state *state)
{
    return self && state && state->format == self && state->has_record ? &state->current_record : NULL;
}

bool xx_hzl_archive_record_move_to_next(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_NEXT_BODY(xx_hzl_stream, xx_hzl_set_record)
}

XX_ARCHIVE_DEFINE_DECODED_UNPACK_ADAPTERS(xx_hzl_unpack_current_archive_record_b14, xx_hzl_stream, xx_hzl_member, xx_hzl_decode, xx_hzl_path_safe)
bool xx_hzl_unpack_current_archive_record(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    return xx_archive_unpack_decoded_legacy(self, state, &xx_hzl_unpack_current_archive_record_b14_ops, pd);
}

void xx_hzl_free_archive_records_reading(Abstractformat *self, xx_archive_record_state *state)
{
    (void)self;
    xx_archive_record_state_free(state);
}
