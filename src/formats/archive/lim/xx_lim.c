/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * LIM archives.
 *
 *   header, 8 bytes at offset 0:
 *     0x00  4 bytes  magic, "LM" 0x1a 0x08
 *     0x04  u8       must be 0
 *     0x05  u8       unused
 *     0x06  u16 LE   must be 0x0010
 *
 *   chunk head, 4 bytes, repeated to end of archive:
 *     0x00  u16 LE   tag, 0xd180 directory or 0xf123 file
 *     0x02  i16 LE   chunk size, must be at least 4; the walk does not use
 *                    it to advance - the body's own layout does
 *
 *   directory chunk body: a NUL-terminated name. It sets the path prefix
 *     applied to every file chunk that follows, until the next directory
 *     chunk replaces it.
 *
 *   file chunk body: a 0x15-byte record, then a NUL-terminated name, then
 *     the packed bytes.
 *
 *     record:
 *       0x00  2 bytes  unused
 *       0x02  u16 LE   DOS time
 *       0x04  u16 LE   DOS date
 *       0x06  u8       attributes; 0x10 marks a directory entry
 *       0x07  1 byte   unused
 *       0x08  u8       method, 0 stored or 1 LIM (Huffman + LZ77)
 *       0x09  i32 LE   original size
 *       0x0d  i32 LE   packed size
 *       0x11  u32 LE   CRC-32 (zlib) of the plaintext; compared after decode
 *
 * There is no member count and no central directory: the next chunk head
 * sits at data_offset + packed_size. The walk ends gracefully - as the
 * reference does - on the first chunk whose tag is neither of the two known
 * ones, which is how trailing slack is tolerated.
 */

#include "../../xx_archive_reader_common.h"
#include "../../xx_archive_unpack_helpers.h"
#include "../../xx_archive_reader_templates.h"
#include "../../xx_archive_record_helpers.h"
#include "../../xx_archive_name_policy.h"
#include "../../xx_format_io_helpers.h"
#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/algo/crc/xx_crc.h"
#include "xxfclib/formats/archive/lim/xx_lim.h"
#include "../../common/xx_format_options.h"

#include "xxfclib/algo/store/xx_store.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/strings/xx_string.h"
#include "xxfclib/algo/lim/xx_lim.h"

#include <stdio.h>
#include "xxfclib/data/xx_data.h"

#define XX_LIM_COPY_CHUNK (64 * 1024)

typedef struct xx_lim_member_s {
    char *name;
    int64_t header_offset;
    int64_t header_size;
    int64_t data_offset;
    int64_t compressed_size;
    int64_t uncompressed_size;
    uint32_t method;
    uint32_t crc32; /* file record +0x11 */
    uint64_t timestamp;
    bool is_folder;
} xx_lim_member;

typedef struct xx_lim_stream_s {
    xx_lim_member *items;
    size_t count;
    size_t index;
    int64_t archive_size;
} xx_lim_stream;

static void xx_lim_vtable_destroy(Abstractformat *self);

/* ------------------------------------------------------------- helpers -- */

static bool xx_lim_read_at(Abstractformat *self, int64_t offset, uint8_t *buffer, size_t size)
{
    return xx_format_read_exact_abs(self ? self->device : NULL, offset, buffer, size, SIZE_MAX);
}

static bool xx_lim_range_within(int64_t total, int64_t offset, int64_t size)
{
    return offset >= 0 && size >= 0 && offset <= total && size <= total - offset;
}

/* Refuse anything that would escape the extraction directory. */
static bool xx_lim_path_safe(const char *name)
{
    return xx_archive_name_policy_ok(name, XX_NAME_LEGACY_SLASH_PARENT);
}

static void xx_lim_stream_free(void *pointer)
{
    XX_ARCHIVE_STREAM_FREE_BODY(xx_lim_stream)
}

/* Append a member, taking ownership of @p name. */
static bool xx_lim_add(xx_lim_stream *stream, const xx_lim_member *member)
{
    xx_lim_member *grown = (xx_lim_member *)xx_mem_realloc(stream->items, sizeof(*grown) * (stream->count + 1U));

    if (!grown) return false;
    stream->items = grown;
    stream->items[stream->count++] = *member;
    return true;
}

#define XX_LIM_MAX_MEMBERS 100000
#define XX_LIM_MAX_NAME 4096
#define XX_LIM_NAME_BUFFER (XX_LIM_MAX_NAME * 3 + 1)
#define XX_LIM_ATTR_DIRECTORY 0x10U
#define XX_LIM_HEADER_SIZE 8
#define XX_LIM_CHUNK_HEAD_SIZE 4
#define XX_LIM_RECORD_SIZE 0x15
#define XX_LIM_TAG_DIRECTORY 0xd180U
#define XX_LIM_TAG_FILE 0xf123U
#define XX_LIM_METHOD_STORED 0U
#define XX_LIM_METHOD_PACKED 1U
#define XX_LIM_MAX_COMPRESSED ((int64_t)0x7fffffff)
#define XX_LIM_MAX_DECODED ((int64_t)0x10000000)

/* Forward declarations: the parse and the decode
 * call into each other's helpers. */
static bool xx_lim_read_name(Abstractformat *self, int64_t span, int64_t *offset, uint8_t *raw, size_t *out_length);
static size_t xx_lim_escape(const uint8_t *raw, size_t length, char *buffer);
static xx_lim_stream *xx_lim_parse(Abstractformat *self, xx_pd_struct *pd);
static bool xx_lim_decode(Abstractformat *self, const xx_lim_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd);

/* No member count is stored, so this is a runaway guard, not a format
 * limit; it matches the reference's own ceiling. */

/* Names are NUL terminated with no length field, so the walk needs its own
 * ceiling; this is the reference's. */
/* Worst case every name byte escapes to "%XX", plus a '/' joining the
 * directory prefix. */

/* Directory attribute bit in the record's attribute byte. */

/* Read a NUL-terminated name, advancing *offset past the terminator. The
 * terminator must actually be found inside the container: a name that runs
 * to EOF means the chunk chain has wandered off, and the reference treats
 * that as a hard failure rather than as the end of the walk. */
static bool xx_lim_read_name(Abstractformat *self, int64_t span, int64_t *offset, uint8_t *raw, size_t *out_length)
{
    size_t length = 0U;
    uint8_t byte;

    *out_length = 0U;
    for (;;) {
        if (*offset >= span) return false;
        if (!xx_lim_read_at(self, self->base_address + *offset, &byte, 1U)) {
            return false;
        }
        ++(*offset);
        if (byte == 0U) break;
        if (length >= (size_t)XX_LIM_MAX_NAME) return false;
        raw[length++] = byte;
    }
    *out_length = length;
    return true;
}

/* Escape a raw name into buffer. Backslash is LIM's path separator and
 * becomes '/'; anything else outside printable ASCII is escaped as %XX
 * rather than folded to '_', because escaping is reversible and cannot
 * collapse two distinct members onto one output file. */
static size_t xx_lim_escape(const uint8_t *raw, size_t length, char *buffer)
{
    static const char digits[] = "0123456789ABCDEF";
    size_t used = 0U;
    size_t index;
    uint8_t character;

    /* DOS tooling pads with spaces; they are not part of the name. */
    while (length > 0U && raw[length - 1U] == 0x20U) --length;

    for (index = 0U; index < length; ++index) {
        character = raw[index];
        if (character == (uint8_t)'\\') {
            buffer[used++] = '/';
        } else if (character > 0x20U && character < 0x7FU && character != '%' && character != ':' && character != '*' && character != '?' && character != '"' &&
                   character != '<' && character != '>' && character != '|') {
            buffer[used++] = (char)character;
        } else {
            buffer[used++] = '%';
            buffer[used++] = digits[(character >> 4) & 0x0F];
            buffer[used++] = digits[character & 0x0F];
        }
    }
    buffer[used] = '\0';
    return used;
}

static xx_lim_stream *xx_lim_parse(Abstractformat *self, xx_pd_struct *pd)
{
    static const uint8_t magic[4] = {(uint8_t)'L', (uint8_t)'M', 0x1a, 0x08};
    xx_lim_stream *stream = NULL;
    uint8_t header[XX_LIM_HEADER_SIZE];
    uint8_t chunk[XX_LIM_CHUNK_HEAD_SIZE];
    uint8_t record[XX_LIM_RECORD_SIZE];
    uint8_t *raw = NULL;
    char *escaped = NULL;
    char *directory = NULL;
    int64_t total;
    int64_t span;
    int64_t offset;
    int64_t count = 0;

    if (!self || !self->device || self->base_address < 0) return NULL;
    total = xx_io_total_size(self->device);
    if (total < self->base_address) return NULL;
    span = total - self->base_address;
    if (span < XX_LIM_HEADER_SIZE + XX_LIM_CHUNK_HEAD_SIZE) return NULL;
    if (pd && xx_pd_is_stopped(pd)) return NULL;
    if (!xx_lim_read_at(self, self->base_address, header, sizeof(header))) {
        return NULL;
    }
    /* Four magic bytes, two of them non-printable control codes, plus two
     * more fixed header fields. Together these are the format's whole
     * false-positive defence, since the chunk walk below is deliberately
     * tolerant; checking only "LM" would match a great deal of text. */
    if (xx_rt_memcmp(header, magic, sizeof(magic)) != 0) return NULL;
    if (header[4] != 0U) return NULL;
    if (xx_data_get_u16(header + 6, 2, 0, false) != 0x0010U) return NULL;

    raw = (uint8_t *)xx_mem_alloc((size_t)XX_LIM_MAX_NAME);
    if (!raw) return NULL;
    escaped = (char *)xx_mem_alloc((size_t)XX_LIM_NAME_BUFFER);
    if (!escaped) {
        xx_mem_free(raw);
        return NULL;
    }
    stream = (xx_lim_stream *)xx_mem_alloc(sizeof(*stream));
    if (!stream) goto fail;
    xx_mem_zero(stream, sizeof(*stream));

    offset = XX_LIM_HEADER_SIZE;
    while (XX_LIM_CHUNK_HEAD_SIZE <= span - offset) {
        xx_lim_member member;
        char *name;
        size_t name_length;
        size_t escaped_length;
        uint16_t tag;
        int16_t chunk_size;
        uint8_t attributes;
        int64_t record_offset;
        int64_t compressed_size;
        int64_t uncompressed_size;

        if (pd && xx_pd_is_stopped(pd)) goto fail;
        if (count >= XX_LIM_MAX_MEMBERS) break;
        if (!xx_lim_read_at(self, self->base_address + offset, chunk, sizeof(chunk))) {
            goto fail;
        }
        tag = xx_data_get_u16(chunk, 2, 0, false);
        /* Signed: the field is an i16 and a negative chunk size is the mark
         * of a chain that has left the archive. */
        chunk_size = (int16_t)xx_data_get_u16(chunk + 2, 2, 0, false);
        if (chunk_size < XX_LIM_CHUNK_HEAD_SIZE) break;
        offset += XX_LIM_CHUNK_HEAD_SIZE;

        if (tag == XX_LIM_TAG_DIRECTORY) {
            if (!xx_lim_read_name(self, span, &offset, raw, &name_length)) {
                goto fail;
            }
            xx_lim_escape(raw, name_length, escaped);
            xx_str_free(directory);
            directory = NULL;
            /* An empty directory chunk clears the prefix rather than
             * inserting a leading '/'. */
            if (escaped[0] != '\0') {
                directory = xx_str_dup(escaped);
                if (!directory) goto fail;
            }
            continue;
        }
        /* Any other tag is the end of the archive, not an error: this is how
         * the reference tolerates trailing slack. */
        if (tag != XX_LIM_TAG_FILE) break;

        record_offset = offset;
        if (!xx_lim_range_within(span, offset, XX_LIM_RECORD_SIZE)) break;
        if (!xx_lim_read_at(self, self->base_address + offset, record, sizeof(record))) {
            goto fail;
        }
        offset += XX_LIM_RECORD_SIZE;
        if (!xx_lim_read_name(self, span, &offset, raw, &name_length)) {
            goto fail;
        }

        attributes = record[6];
        /* Signed on purpose: a size with the top bit set is a corrupt field,
         * not a two-gigabyte member. */
        uncompressed_size = (int64_t)(int32_t)xx_data_get_u32(record + 9, 4, 0, false);
        compressed_size = (int64_t)(int32_t)xx_data_get_u32(record + 13, 4, 0, false);
        if (uncompressed_size < 0 || compressed_size < 0) break;
        if (uncompressed_size > XX_LIM_MAX_DECODED || compressed_size > XX_LIM_MAX_COMPRESSED) {
            break;
        }
        /* A payload running past EOF ends the walk. The reference instead
         * clamps the last member's size to what is left; publishing a member
         * whose extent is not in the file would report a truncated archive
         * as a complete one. */
        if (!xx_lim_range_within(span, offset, compressed_size)) break;

        escaped_length = xx_lim_escape(raw, name_length, escaped);
        if (escaped_length == 0U) {
            /* A nameless entry still names a real member; a positional
             * stand-in beats dropping it. */
            if (xx_rt_snprintf(escaped, (size_t)XX_LIM_NAME_BUFFER, "record%u", (unsigned)count) <= 0) {
                goto fail;
            }
        }
        if (directory) {
            name = xx_str_concat3(directory, "/", escaped);
        } else {
            name = xx_str_dup(escaped);
        }
        if (!name) goto fail;
        if (!xx_lim_path_safe(name)) {
            xx_str_free(name);
            goto fail;
        }

        xx_mem_zero(&member, sizeof(member));
        member.name = name;
        member.header_offset = self->base_address + record_offset;
        /* The name field is part of the header, not of the data. */
        member.header_size = offset - record_offset;
        member.data_offset = self->base_address + offset;
        member.compressed_size = compressed_size;
        member.uncompressed_size = uncompressed_size;
        member.method = (uint32_t)record[8];
        member.crc32 = xx_data_get_u32(record + 0x11, 4, 0, false);
        /* DOS date/time; the record stores time first, date second. */
        member.timestamp = ((uint64_t)xx_data_get_u16(record + 4, 2, 0, false) << 16) | (uint64_t)xx_data_get_u16(record + 2, 2, 0, false);
        /* A directory ENTRY is a file chunk with the DOS directory
         * attribute, not the 0xd180 chunk - that one only sets the prefix. */
        member.is_folder = (attributes & XX_LIM_ATTR_DIRECTORY) != 0U;

        if (!xx_lim_add(stream, &member)) {
            xx_str_free(name);
            goto fail;
        }
        ++count;
        offset += compressed_size;
    }

    /* A header with no file chunk behind it is not an archive. */
    if (stream->count == 0U) goto fail;
    stream->archive_size = offset <= span ? offset : span;
    xx_str_free(directory);
    xx_mem_free(escaped);
    xx_mem_free(raw);
    return stream;

fail:
    xx_str_free(directory);
    xx_mem_free(escaped);
    xx_mem_free(raw);
    xx_lim_stream_free(stream);
    return NULL;
}

/* The container's own method numbers, stored unchanged so a listing shows
 * what the archive says. */

/* Sizes are stored as i32 and negatives are already refused, so these only
 * bound the allocation a corrupt field could ask for. */

/* Stored members and LIM method-1 members. A method the container can
 * express but this reader does not implement must fail here: treating it as
 * stored would write out compressed bytes that look like data. */
static bool xx_lim_decode_raw(Abstractformat *self, const xx_lim_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd)
{
    uint8_t *input;
    uint8_t *output;
    size_t written = 0U;

    *out = NULL;
    *out_size = 0U;
    if (!self || !member) return false;
    if (pd && xx_pd_is_stopped(pd)) return false;
    if (member->method != XX_LIM_METHOD_STORED && member->method != XX_LIM_METHOD_PACKED) {
        return false;
    }
    if (member->compressed_size < 0 || member->uncompressed_size < 0) {
        return false;
    }
    if (member->compressed_size > XX_LIM_MAX_COMPRESSED || member->uncompressed_size > XX_LIM_MAX_DECODED) {
        return false;
    }
    /* A stored member whose two sizes disagree is corrupt: nothing could
     * account for the difference. */
    if (member->method == XX_LIM_METHOD_STORED && member->compressed_size != member->uncompressed_size) {
        return false;
    }
    /* An empty member is legal; hand back a freeable zero-length buffer. */
    if (member->uncompressed_size == 0) {
        output = (uint8_t *)xx_mem_alloc(1U);
        if (!output) return false;
        *out = output;
        *out_size = 0U;
        return true;
    }
    if (member->compressed_size == 0) return false;

    input = (uint8_t *)xx_mem_alloc((size_t)member->compressed_size);
    if (!input) return false;
    if (!xx_lim_read_at(self, member->data_offset, input, (size_t)member->compressed_size)) {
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
    if (member->method == XX_LIM_METHOD_STORED) {
        xx_rt_memcpy(output, input, (size_t)member->uncompressed_size);
        written = (size_t)member->uncompressed_size;
    } else if (!xx_lim_decode_memory(input, (size_t)member->compressed_size, output, (size_t)member->uncompressed_size, &written)) {
        written = 0U;
    }
    /* Never report success with fewer bytes than the record claims. */
    if (written != (size_t)member->uncompressed_size) {
        xx_mem_free(output);
        xx_mem_free(input);
        return false;
    }
    xx_mem_free(input);
    *out = output;
    *out_size = (size_t)member->uncompressed_size;
    return true;
}

/* Decode, then compare the CRC-32 (zlib polynomial, start 0) the file record
 * stores at +0x11 over the plaintext. Measured: it matches on every file
 * member of every corpus archive, stored and LIM-compressed. Directory
 * entries (attribute 0x10) are never decoded and so never compared. */
static bool xx_lim_decode(Abstractformat *self, const xx_lim_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd)
{
    if (!xx_lim_decode_raw(self, member, out, out_size, pd)) return false;
    if (!member->is_folder && xx_crc32_calc(0U, *out, *out_size) != member->crc32) {
        xx_mem_free(*out);
        *out = NULL;
        *out_size = 0U;
        xx_pd_set_error(pd, XXFC_ERR_INVALID_ARG, "LIM member CRC-32 mismatch");
        return false;
    }
    return true;
}

/* ---------------------------------------------------------- lifecycle --- */

void xx_lim_init(xx_lim *archive, xx_io_device *device, int64_t base_address)
XX_ARCHIVE_INIT_BODY(archive, device, base_address, XX_ENDIAN_LITTLE, XX_FILE_TYPE_LIM,
    "application/x-lim", "lim", xx_lim, archive->format.destroy = xx_lim_vtable_destroy;)

xx_lim *xx_lim_create(xx_io_device *device, int64_t base_address)
XX_ARCHIVE_CREATE_EARLY_BODY(xx_lim, archive, xx_lim_init, device, base_address)

void xx_lim_destroy(xx_lim *archive)
XX_ARCHIVE_DESTROY_BODY(archive)

void xx_lim_free(xx_lim *archive)
XX_ARCHIVE_FREE_BODY(archive, xx_lim_destroy)

static void xx_lim_vtable_destroy(Abstractformat *self)
{
    xx_lim_destroy((xx_lim *)self);
}

/* -------------------------------------------------------------- format -- */

bool xx_lim_check_is_valid(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_VALID_BODY(xx_lim_stream, xx_lim_parse, xx_lim_stream_free)
}

bool xx_lim_handle_base_info(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_HANDLE_BASE_BODY(xx_lim, xx_lim_stream, xx_lim_parse, xx_lim_stream_free)
}

int64_t xx_lim_get_format_size(Abstractformat *self, xx_pd_struct *pd)
{
    return xx_archive_size_cached(self, pd, 0, true);
}

uint64_t xx_lim_get_number_of_archive_records(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_COUNT_CACHED_BODY(self, pd, ((xx_lim *)self)->number_of_records, true)
}

/* ------------------------------------------------------------- records -- */

static bool xx_lim_set_record(xx_archive_record *record, const xx_lim_member *member)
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

xx_archive_record_state *xx_lim_create_archive_records_reading(Abstractformat *self, const xx_list_s *options, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_CREATE_BODY(xx_lim_stream, xx_lim_parse, xx_lim_stream_free, xx_lim_set_record)
}

const xx_archive_record *xx_lim_get_current_archive_record(Abstractformat *self, xx_archive_record_state *state)
{
    return self && state && state->format == self && state->has_record ? &state->current_record : NULL;
}

bool xx_lim_archive_record_move_to_next(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_NEXT_BODY(xx_lim_stream, xx_lim_set_record)
}

XX_ARCHIVE_DEFINE_DECODED_UNPACK_ADAPTERS(xx_lim_unpack, xx_lim_stream, xx_lim_member, xx_lim_decode, xx_lim_path_safe)
bool xx_lim_unpack_current_archive_record(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    return xx_archive_unpack_decoded_legacy(self, state, &xx_lim_unpack_ops, pd);
}

void xx_lim_free_archive_records_reading(Abstractformat *self, xx_archive_record_state *state)
{
    (void)self;
    xx_archive_record_state_free(state);
}
