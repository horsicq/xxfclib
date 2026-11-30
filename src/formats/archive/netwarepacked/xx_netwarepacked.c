#include "../../xx_archive_reader_common.h"
#include "../../xx_archive_unpack_helpers.h"
#include "../../xx_archive_reader_templates.h"
#include "../../xx_archive_record_helpers.h"
#include "../../xx_archive_name_policy.h"
#include "../../xx_format_io_helpers.h"
/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Novell "Packed File" containers (Personal NetWare / Novell DOS).
 *
 *   0x00  twelve bytes, the literal "Packed File " (trailing space included)
 *   0x0c  name, 12 bytes, FIXED WIDTH and NUL padded - a name that fills the
 *         field carries no terminator at all, so all twelve bytes have to be
 *         read
 *   0x18  u8  0x1A, the DOS end-of-file marker
 *   0x19  u8  format version, only 0x01 exists
 *   0x1a  u8  method, only 0x0A exists
 *   0x1b  u32 LE uncompressed size
 *   0x1f  the token stream, running to end-of-file
 *
 * One member, no member table, no CRC and no timestamp. The compressed size
 * is the file size minus 31.
 *
 * The codec is LSB-first: three self-describing Huffman trees (literals,
 * match lengths with a 0xFE escape to a 13-bit length, match-distance high
 * part) followed by the tokens. The declared size is the stream's only end
 * marker, which is why a member whose decode stops short must be reported as
 * a failure rather than as a short read.
 *
 * The name field is not always a name: some packers leave scratch bytes
 * there. A field that does not pass the name rules falls back to a
 * placeholder rather than being published as-is.
 */

#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/formats/archive/netwarepacked/xx_netwarepacked.h"
#include "../../common/xx_format_options.h"

#include "xxfclib/algo/store/xx_store.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/strings/xx_string.h"
#include "xxfclib/algo/netwarepack/xx_netwarepack.h"

#include <stdio.h>
#include "xxfclib/data/xx_data.h"

#define XX_NETWAREPACKED_COPY_CHUNK (64 * 1024)

typedef struct xx_netwarepacked_member_s {
    char *name;
    int64_t header_offset;
    int64_t header_size;
    int64_t data_offset;
    int64_t compressed_size;
    int64_t uncompressed_size;
    uint32_t method;
    uint64_t timestamp;
    bool is_folder;
} xx_netwarepacked_member;

typedef struct xx_netwarepacked_stream_s {
    xx_netwarepacked_member *items;
    size_t count;
    size_t index;
    int64_t archive_size;
} xx_netwarepacked_stream;

static void xx_netwarepacked_vtable_destroy(Abstractformat *self);

/* ------------------------------------------------------------- helpers -- */

static bool xx_netwarepacked_read_at(Abstractformat *self, int64_t offset, uint8_t *buffer, size_t size)
{
    return xx_format_read_exact_abs(self ? self->device : NULL, offset, buffer, size, SIZE_MAX);
}

static bool xx_netwarepacked_range_within(int64_t total, int64_t offset, int64_t size)
{
    return offset >= 0 && size >= 0 && offset <= total && size <= total - offset;
}

/* Refuse anything that would escape the extraction directory. */
static bool xx_netwarepacked_path_safe(const char *name)
{
    return xx_archive_name_policy_ok(name, XX_NAME_LEGACY_SLASH_PARENT);
}

static void xx_netwarepacked_stream_free(void *pointer)
{
    XX_ARCHIVE_STREAM_FREE_BODY(xx_netwarepacked_stream)
}

/* Append a member, taking ownership of @p name. */
static bool xx_netwarepacked_add(xx_netwarepacked_stream *stream, const xx_netwarepacked_member *member)
{
    xx_netwarepacked_member *grown = (xx_netwarepacked_member *)xx_mem_realloc(stream->items, sizeof(*grown) * (stream->count + 1U));

    if (!grown) return false;
    stream->items = grown;
    stream->items[stream->count++] = *member;
    return true;
}

#define XX_NETWAREPACKED_FALLBACK_NAME "netware.bin"
#define XX_NETWAREPACKED_HEADER_SIZE 31
#define XX_NETWAREPACKED_NAME_OFFSET 12
#define XX_NETWAREPACKED_NAME_SIZE 12
#define XX_NETWAREPACKED_MAX_MEMBERS 1
#define XX_NETWAREPACKED_EOF_MARKER 0x1AU
#define XX_NETWAREPACKED_VERSION 0x01U
#define XX_NETWAREPACKED_METHOD_LZH 0x0AU
#define XX_NETWAREPACKED_MAX_UNCOMPRESSED ((int64_t)0x7FFFFFFF)
#define XX_NETWAREPACKED_MAX_INPUT ((int64_t)1024 * 1024 * 1024)
#define XX_NETWAREPACKED_MAX_DECODED ((int64_t)256 * 1024 * 1024)

/* Forward declarations: the parse and the decode
 * call into each other's helpers. */
static bool xx_netwarepacked_name_ok(const uint8_t *bytes, size_t length);
static xx_netwarepacked_stream *xx_netwarepacked_parse(Abstractformat *self, xx_pd_struct *pd);
static bool xx_netwarepacked_decode(Abstractformat *self, const xx_netwarepacked_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd);

/* Used when the name field holds packer scratch rather than a name. */

/* The name becomes an output file name, so every separator, traversal and
 * control character is rejected here rather than downstream. */
static bool xx_netwarepacked_name_ok(const uint8_t *bytes, size_t length)
{
    size_t index;

    if (length < 1U || length > (size_t)XX_NETWAREPACKED_NAME_SIZE) {
        return false;
    }
    if (length == 1U && bytes[0] == '.') return false;
    if (length == 2U && bytes[0] == '.' && bytes[1] == '.') return false;
    for (index = 0U; index < length; ++index) {
        uint8_t character = bytes[index];
        if (character < 0x20U || character >= 0x7FU) return false;
        if (character == '/' || character == '\\' || character == ':' || character == '*' || character == '?' || character == '"' || character == '<' ||
            character == '>' || character == '|') {
            return false;
        }
    }
    return true;
}

static xx_netwarepacked_stream *xx_netwarepacked_parse(Abstractformat *self, xx_pd_struct *pd)
{
    static const char magic[XX_NETWAREPACKED_NAME_OFFSET] = {'P', 'a', 'c', 'k', 'e', 'd', ' ', 'F', 'i', 'l', 'e', ' '};
    xx_netwarepacked_stream *stream;
    xx_netwarepacked_member member;
    uint8_t header[XX_NETWAREPACKED_HEADER_SIZE];
    char buffer[XX_NETWAREPACKED_NAME_SIZE + 1];
    const uint8_t *field;
    char *name;
    int64_t total;
    int64_t span;
    int64_t compressed_size;
    int64_t uncompressed_size;
    size_t length;
    size_t index;
    uint8_t version;
    uint8_t method;

    if (!self || !self->device || self->base_address < 0) return NULL;
    total = xx_io_total_size(self->device);
    if (total < self->base_address) return NULL;
    span = total - self->base_address;
    /* A header with no stream behind it describes nothing. */
    if (span <= XX_NETWAREPACKED_HEADER_SIZE) return NULL;
    if (span > XX_NETWAREPACKED_MAX_INPUT) return NULL;
    if (pd && xx_pd_is_stopped(pd)) return NULL;
    if (!xx_netwarepacked_read_at(self, self->base_address, header, sizeof(header))) {
        return NULL;
    }

    for (index = 0U; index < (size_t)XX_NETWAREPACKED_NAME_OFFSET; ++index) {
        /* The trailing space is part of the tag; dropping it would match
         * "Packed Files" and similar prose. */
        if (header[index] != (uint8_t)magic[index]) return NULL;
    }
    /* Fifteen fixed bytes in total - the twelve-byte tag, the 0x1A marker and
     * the version/method pair - are this format's entire false-positive
     * defence. There is no checksum, no terminator and no member table, and
     * the codec exposes no bounded probe entry point, so each of these three
     * checks has to stay exactly as strict as it is: accepting a version or
     * method other than 01/0A would hand an arbitrary file to the decoder. */
    if (header[24] != XX_NETWAREPACKED_EOF_MARKER) return NULL;
    version = header[25];
    method = header[26];
    if (version != XX_NETWAREPACKED_VERSION || method != XX_NETWAREPACKED_METHOD_LZH) {
        return NULL;
    }

    uncompressed_size = (int64_t)xx_data_get_u32(header + 27, 4, 0, false);
    if (uncompressed_size > XX_NETWAREPACKED_MAX_UNCOMPRESSED) return NULL;
    compressed_size = span - XX_NETWAREPACKED_HEADER_SIZE;
    if (!xx_netwarepacked_range_within(span, XX_NETWAREPACKED_HEADER_SIZE, compressed_size)) {
        return NULL;
    }
    /* The declared size is the stream's only end marker, so a member that
     * claims nothing has no stream to decode. */
    if (uncompressed_size < 1) return NULL;

    /* Fixed-width and NUL padded: the name stops at the first NUL, and a
     * field that fills all twelve bytes has no terminator at all. Reading
     * eleven bytes would clip every such name. */
    field = header + XX_NETWAREPACKED_NAME_OFFSET;
    length = 0U;
    while (length < (size_t)XX_NETWAREPACKED_NAME_SIZE && field[length] != 0U) {
        ++length;
    }
    if (xx_netwarepacked_name_ok(field, length)) {
        for (index = 0U; index < length; ++index) {
            buffer[index] = (char)field[index];
        }
        buffer[length] = '\0';
    } else {
        /* Some packers leave scratch bytes in this field. That is not a
         * reason to reject the container, but it is a reason not to publish
         * the bytes as a file name. */
        const char *fallback = XX_NETWAREPACKED_FALLBACK_NAME;
        index = 0U;
        while (fallback[index] != '\0') {
            buffer[index] = fallback[index];
            ++index;
        }
        buffer[index] = '\0';
    }

    stream = (xx_netwarepacked_stream *)xx_mem_alloc(sizeof(*stream));
    if (!stream) return NULL;
    xx_mem_zero(stream, sizeof(*stream));

    name = xx_str_dup(buffer);
    if (!name) goto fail;
    if (!xx_netwarepacked_path_safe(name)) {
        xx_str_free(name);
        goto fail;
    }

    xx_mem_zero(&member, sizeof(member));
    member.name = name;
    member.header_offset = self->base_address;
    member.header_size = XX_NETWAREPACKED_HEADER_SIZE;
    member.data_offset = self->base_address + XX_NETWAREPACKED_HEADER_SIZE;
    member.compressed_size = compressed_size;
    member.uncompressed_size = uncompressed_size;
    /* The container's own method byte, unchanged. */
    member.method = (uint32_t)method;
    /* The container carries neither a timestamp nor a CRC. */
    member.timestamp = 0U;
    member.is_folder = false;

    if (!xx_netwarepacked_add(stream, &member)) {
        xx_str_free(name);
        goto fail;
    }
    stream->archive_size = span;
    return stream;

fail:
    xx_netwarepacked_stream_free(stream);
    return NULL;
}

/* Exactly one member; the cap exists only for shape. */

/* The producer writes the size as a signed 32-bit value, so 0x80000000 and
 * above never appear, and the codec cannot address more output than that. */

static bool xx_netwarepacked_decode(Abstractformat *self, const xx_netwarepacked_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd)
{
    uint8_t *input;
    uint8_t *output;
    size_t written = 0U;

    *out = NULL;
    *out_size = 0U;
    if (!self || !member) return false;
    if (pd && xx_pd_is_stopped(pd)) return false;
    /* 01/0A is the only pair that exists. Anything else is a container this
     * decoder cannot read, and treating it as stored would publish garbage
     * at exit status zero. */
    if (member->method != (uint32_t)XX_NETWAREPACKED_METHOD_LZH) return false;
    if (member->compressed_size < 1 || member->compressed_size > XX_NETWAREPACKED_MAX_INPUT) {
        return false;
    }
    if (member->uncompressed_size < 1 || member->uncompressed_size > XX_NETWAREPACKED_MAX_DECODED) {
        return false;
    }

    input = (uint8_t *)xx_mem_alloc((size_t)member->compressed_size);
    if (!input) return false;
    if (!xx_netwarepacked_read_at(self, member->data_offset, input, (size_t)member->compressed_size)) {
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
    /* The declared size is the stream's only end marker, so
     * xx_netwarepack_decode_memory succeeds only when it produced exactly
     * that many bytes; checking `written` again here is what guarantees a
     * caller never receives a partially decoded member as a success. */
    if (!xx_netwarepack_decode_memory(input, (size_t)member->compressed_size, output, (size_t)member->uncompressed_size, &written) ||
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

void xx_netwarepacked_init(xx_netwarepacked *archive, xx_io_device *device, int64_t base_address)
XX_ARCHIVE_INIT_BODY(archive, device, base_address, XX_ENDIAN_LITTLE, XX_FILE_TYPE_NETWAREPACKED,
    "application/x-netware-packed", "bin", xx_netwarepacked, archive->format.destroy = xx_netwarepacked_vtable_destroy;)

xx_netwarepacked *xx_netwarepacked_create(xx_io_device *device, int64_t base_address)
{
    xx_netwarepacked *archive = (xx_netwarepacked *)xx_mem_alloc(sizeof(*archive));

    if (!archive) return NULL;
    xx_netwarepacked_init(archive, device, base_address);
    return archive;
}

void xx_netwarepacked_destroy(xx_netwarepacked *archive)
XX_ARCHIVE_DESTROY_BODY(archive)

void xx_netwarepacked_free(xx_netwarepacked *archive)
XX_ARCHIVE_FREE_BODY(archive, xx_netwarepacked_destroy)

static void xx_netwarepacked_vtable_destroy(Abstractformat *self)
{
    xx_netwarepacked_destroy((xx_netwarepacked *)self);
}

/* -------------------------------------------------------------- format -- */

bool xx_netwarepacked_check_is_valid(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_VALID_BODY(xx_netwarepacked_stream, xx_netwarepacked_parse, xx_netwarepacked_stream_free)
}

bool xx_netwarepacked_handle_base_info(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_HANDLE_BASE_BODY(xx_netwarepacked, xx_netwarepacked_stream, xx_netwarepacked_parse, xx_netwarepacked_stream_free)
}

int64_t xx_netwarepacked_get_format_size(Abstractformat *self, xx_pd_struct *pd)
{
    return xx_archive_size_cached(self, pd, 0, true);
}

uint64_t xx_netwarepacked_get_number_of_archive_records(Abstractformat *self, xx_pd_struct *pd)
{
    if (!self || (!self->base_info_handled && !xx_format_handle_base_info(self, pd))) {
        return 0U;
    }
    return self->is_valid ? ((xx_netwarepacked *)self)->number_of_records : 0U;
}

/* ------------------------------------------------------------- records -- */

static bool xx_netwarepacked_set_record(xx_archive_record *record, const xx_netwarepacked_member *member)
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

xx_archive_record_state *xx_netwarepacked_create_archive_records_reading(Abstractformat *self, const xx_list_s *options, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_CREATE_BODY(xx_netwarepacked_stream, xx_netwarepacked_parse, xx_netwarepacked_stream_free, xx_netwarepacked_set_record)
}

const xx_archive_record *xx_netwarepacked_get_current_archive_record(Abstractformat *self, xx_archive_record_state *state)
{
    return self && state && state->format == self && state->has_record ? &state->current_record : NULL;
}

bool xx_netwarepacked_archive_record_move_to_next(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_NEXT_BODY(xx_netwarepacked_stream, xx_netwarepacked_set_record)
}

XX_ARCHIVE_DEFINE_DECODED_UNPACK_ADAPTERS(xx_netwarepacked_unpack_current_archive_record_b14, xx_netwarepacked_stream, xx_netwarepacked_member, xx_netwarepacked_decode, xx_netwarepacked_path_safe)
bool xx_netwarepacked_unpack_current_archive_record(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    return xx_archive_unpack_decoded_legacy(self, state, &xx_netwarepacked_unpack_current_archive_record_b14_ops, pd);
}

void xx_netwarepacked_free_archive_records_reading(Abstractformat *self, xx_archive_record_state *state)
{
    (void)self;
    xx_archive_record_state_free(state);
}
