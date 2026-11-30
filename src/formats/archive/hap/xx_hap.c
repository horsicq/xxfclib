#include "../../xx_archive_reader_common.h"
#include "../../xx_archive_unpack_helpers.h"
#include "../../xx_archive_reader_templates.h"
#include "../../xx_archive_record_helpers.h"
#include "../../xx_archive_name_policy.h"
#include "../../xx_format_io_helpers.h"
/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * HAP archives (*.hap).
 *
 * Archive header, 15 bytes at the base address:
 *
 *   0x00  91 33 48 46   the archive signature
 *   0x04  11 zero bytes
 *
 * All eleven trailing bytes are zero in every real archive, and the reference
 * detector checks every one of them: a four-byte signature alone is too thin
 * to identify a container that has no other global field.
 *
 * Members follow immediately, each a 40-byte header and then its payload.
 * There is no central directory and no terminator record -- the chain simply
 * runs to the end of the file:
 *
 *   0x00  8E 68 4A 57   the member signature
 *   0x04  i32 LE  compressed size, the payload length
 *   0x08  u32 LE  CRC of the plaintext
 *   0x10  u8      flags, always zero
 *   0x12  u16 LE  DOS time
 *   0x14  u16 LE  DOS date
 *   0x16  i32 LE  uncompressed size
 *   0x1A  13      name, NUL padded, space padded on the right
 *   0x27  u8      method, 0x15 = stored, 0x16 = PPM
 *
 * The next member header starts at payload end. A stored member is a verbatim
 * copy, so its two sizes must be equal; the reference extractor refuses it
 * otherwise.
 *
 * Method 0x16 is a five-order PPM model driven by a 16-bit Witten-Neal-Cleary
 * arithmetic decoder. The header states the plaintext length, so the decoder
 * is always given an exact output size and needs no end marker.
 *
 * The name field can hold bytes that are legal in the field but not in a file
 * name. They are escaped as %XX rather than folded to a single replacement
 * character: escaping is reversible and, unlike folding, cannot collapse two
 * distinct members onto one output path.
 */

#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/formats/archive/hap/xx_hap.h"
#include "../../common/xx_format_options.h"

#include "xxfclib/algo/store/xx_store.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/strings/xx_string.h"
#include "xxfclib/algo/hap/xx_hap.h"
#include <stdio.h>
#include "xxfclib/data/xx_data.h"

#define XX_HAP_COPY_CHUNK (64 * 1024)

typedef struct xx_hap_member_s {
    char *name;
    int64_t header_offset;
    int64_t header_size;
    int64_t data_offset;
    int64_t compressed_size;
    int64_t uncompressed_size;
    uint32_t method;
    uint64_t timestamp;
    bool is_folder;
} xx_hap_member;

typedef struct xx_hap_stream_s {
    xx_hap_member *items;
    size_t count;
    size_t index;
    int64_t archive_size;
} xx_hap_stream;

static void xx_hap_vtable_destroy(Abstractformat *self);

/* ------------------------------------------------------------- helpers -- */

static bool xx_hap_read_at(Abstractformat *self, int64_t offset, uint8_t *buffer, size_t size)
{
    return xx_format_read_exact_abs(self ? self->device : NULL, offset, buffer, size, SIZE_MAX);
}

static bool xx_hap_range_within(int64_t total, int64_t offset, int64_t size)
{
    return offset >= 0 && size >= 0 && offset <= total && size <= total - offset;
}

/* Refuse anything that would escape the extraction directory. */
static bool xx_hap_path_safe(const char *name)
{
    return xx_archive_name_policy_ok(name, XX_NAME_LEGACY_SLASH_PARENT);
}

static void xx_hap_stream_free(void *pointer)
{
    XX_ARCHIVE_STREAM_FREE_BODY(xx_hap_stream)
}

/* Append a member, taking ownership of @p name. */
static bool xx_hap_add(xx_hap_stream *stream, const xx_hap_member *member)
{
    xx_hap_member *grown = (xx_hap_member *)xx_mem_realloc(stream->items, sizeof(*grown) * (stream->count + 1U));

    if (!grown) return false;
    stream->items = grown;
    stream->items[stream->count++] = *member;
    return true;
}

#define XX_HAP_HEADER_SIZE 15
#define XX_HAP_ENTRY_SIZE 40
#define XX_HAP_NAME_OFFSET 26
#define XX_HAP_NAME_SIZE 13
#define XX_HAP_METHOD_STORED 0x15U
#define XX_HAP_METHOD_PPM 0x16U
#define XX_HAP_MAX_MEMBERS 1000000
#define XX_HAP_NAME_BUFFER 40
#define XX_HAP_MAX_DECODED (256 * 1024 * 1024)

/* Forward declarations: the parse and the decode
 * call into each other's helpers. */
static int64_t xx_hap_i32(const uint8_t *data);
static char xx_hap_hex_digit(uint8_t value);
static char *xx_hap_make_name(const uint8_t *entry, size_t index);
static bool xx_hap_entry_is_valid(const uint8_t *entry);
static xx_hap_stream *xx_hap_parse(Abstractformat *self, xx_pd_struct *pd);
static bool xx_hap_decode(Abstractformat *self, const xx_hap_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd);

/* No real archive holds a million members; the bound only stops a corrupt
 * chain from spinning. */
/* 12 name bytes, each possibly escaped as %XX, plus the terminator. */

static const uint8_t xx_hap_archive_magic[4] = {0x91U, 0x33U, 0x48U, 0x46U};
static const uint8_t xx_hap_entry_magic[4] = {0x8EU, 0x68U, 0x4AU, 0x57U};

/* Both size fields are signed in the reference, which then refuses a negative
 * one; sign extending keeps that test meaningful. */
static int64_t xx_hap_i32(const uint8_t *data)
{
    return (int64_t)(int32_t)xx_data_get_u32(data, 4, 0, false);
}

static char xx_hap_hex_digit(uint8_t value)
{
    return (char)(value < 10U ? ('0' + value) : ('A' + (value - 10)));
}

/* Trim at the first NUL, then drop trailing spaces, then escape everything
 * that is not a safe path character. The escape is reversible, so two members
 * whose raw names differ cannot end up sharing an output path. */
static char *xx_hap_make_name(const uint8_t *entry, size_t index)
{
    char buffer[XX_HAP_NAME_BUFFER];
    const uint8_t *raw = entry + XX_HAP_NAME_OFFSET;
    size_t length = 0U;
    size_t position = 0U;
    size_t cursor;

    while (length < (size_t)XX_HAP_NAME_SIZE - 1U && raw[length] != 0U) {
        ++length;
    }
    while (length > 0U && raw[length - 1U] == ' ') --length;

    for (cursor = 0U; cursor < length; ++cursor) {
        uint8_t value = raw[cursor];
        bool safe = value > 0x20U && value < 0x7FU && value != '%' && value != '/' && value != '\\' && value != ':' && value != '*' && value != '?' && value != '"' &&
                    value != '<' && value != '>' && value != '|';
        if (safe) {
            buffer[position++] = (char)value;
        } else {
            buffer[position++] = '%';
            buffer[position++] = xx_hap_hex_digit((uint8_t)(value >> 4));
            buffer[position++] = xx_hap_hex_digit((uint8_t)(value & 0x0FU));
        }
    }
    buffer[position] = '\0';
    /* An all-space or all-NUL field is legal in the container and carries no
     * name at all; the ordinal keeps such members addressable and distinct. */
    if (position == 0U) {
        xx_rt_snprintf(buffer, sizeof(buffer), "record%u", (unsigned)index);
    }
    return xx_str_dup(buffer);
}

/* Exactly the checks the reference extractor makes on a member header, plus
 * the method byte. Because the chain has no terminator and no count, every
 * member header is re-validated from scratch: this per-member signature is
 * what keeps a wrong compressed size from walking the reader into garbage and
 * publishing it. */
static bool xx_hap_entry_is_valid(const uint8_t *entry)
{
    uint8_t method;

    if (xx_rt_memcmp(entry, xx_hap_entry_magic, sizeof(xx_hap_entry_magic)) != 0) {
        return false;
    }
    if (entry[16] != 0U) return false;
    if (xx_hap_i32(entry + 4) < 0) return false;
    if (xx_hap_i32(entry + 22) < 0) return false;
    method = entry[39];
    if (method != (uint8_t)XX_HAP_METHOD_STORED && method != (uint8_t)XX_HAP_METHOD_PPM) {
        return false;
    }
    return true;
}

static xx_hap_stream *xx_hap_parse(Abstractformat *self, xx_pd_struct *pd)
{
    xx_hap_stream *stream = NULL;
    char *name = NULL;
    uint8_t header[XX_HAP_HEADER_SIZE];
    uint8_t entry[XX_HAP_ENTRY_SIZE];
    int64_t total;
    int64_t span;
    int64_t position;
    int64_t compressed_size;
    int64_t uncompressed_size;
    size_t index;
    uint8_t method;

    if (!self || !self->device || self->base_address < 0) return NULL;
    total = xx_io_total_size(self->device);
    if (total < self->base_address) return NULL;
    span = total - self->base_address;
    if (span < XX_HAP_HEADER_SIZE + XX_HAP_ENTRY_SIZE) return NULL;
    if (!xx_hap_read_at(self, self->base_address, header, sizeof(header))) {
        return NULL;
    }
    if (xx_rt_memcmp(header, xx_hap_archive_magic, sizeof(xx_hap_archive_magic)) != 0) {
        return NULL;
    }
    /* The eleven bytes behind the signature are all zero in a real archive.
     * They are the other half of the detection: four signature bytes alone
     * match roughly one file in four billion, which over a corpus is not
     * rare enough. */
    for (index = 4U; index < (size_t)XX_HAP_HEADER_SIZE; ++index) {
        if (header[index] != 0U) return NULL;
    }

    stream = (xx_hap_stream *)xx_mem_alloc(sizeof(*stream));
    if (!stream) return NULL;
    xx_mem_zero(stream, sizeof(*stream));

    position = XX_HAP_HEADER_SIZE;
    while (position < span) {
        xx_hap_member member;

        if (pd && xx_pd_is_stopped(pd)) goto fail;
        if (stream->count >= (size_t)XX_HAP_MAX_MEMBERS) goto fail;
        if (!xx_hap_range_within(span, position, XX_HAP_ENTRY_SIZE)) goto fail;
        if (!xx_hap_read_at(self, self->base_address + position, entry, sizeof(entry))) {
            goto fail;
        }
        if (!xx_hap_entry_is_valid(entry)) goto fail;

        compressed_size = xx_hap_i32(entry + 4);
        uncompressed_size = xx_hap_i32(entry + 22);
        method = entry[39];
        if (!xx_hap_range_within(span, position + XX_HAP_ENTRY_SIZE, compressed_size)) {
            goto fail;
        }
        /* A stored member is a verbatim copy, so the two sizes must agree;
         * the reference extractor refuses it otherwise, and without this the
         * extraction path would have to invent which one to believe. */
        if (method == (uint8_t)XX_HAP_METHOD_STORED && compressed_size != uncompressed_size) {
            goto fail;
        }

        name = xx_hap_make_name(entry, stream->count);
        if (!name) goto fail;

        xx_mem_zero(&member, sizeof(member));
        member.name = name;
        member.header_offset = self->base_address + position;
        member.header_size = XX_HAP_ENTRY_SIZE;
        member.data_offset = self->base_address + position + XX_HAP_ENTRY_SIZE;
        member.compressed_size = compressed_size;
        member.uncompressed_size = uncompressed_size;
        /* The container's own method byte, unchanged. */
        member.method = (uint32_t)method;
        member.timestamp = ((uint64_t)xx_data_get_u16(entry + 20, 2, 0, false) << 16) | (uint64_t)xx_data_get_u16(entry + 18, 2, 0, false);
        member.is_folder = false;

        if (!xx_hap_add(stream, &member)) goto fail;
        name = NULL;

        position += XX_HAP_ENTRY_SIZE + compressed_size;
    }

    if (stream->count == 0U) goto fail;
    if (pd && xx_pd_is_stopped(pd)) goto fail;

    /* The chain defines the archive: whatever lies past the last payload is
     * not part of it. */
    stream->archive_size = position;
    return stream;

fail:
    xx_str_free(name);
    xx_hap_stream_free(stream);
    return NULL;
}

/* The header's plaintext length is attacker-controlled, so it is capped
 * before it becomes an allocation. */

static bool xx_hap_decode(Abstractformat *self, const xx_hap_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd)
{
    uint8_t *packed = NULL;
    uint8_t *plain = NULL;
    size_t written = 0U;

    *out = NULL;
    *out_size = 0U;
    if (!member || (pd && xx_pd_is_stopped(pd))) return false;
    if (member->compressed_size < 0 || member->compressed_size > (int64_t)XX_HAP_MAX_DECODED) {
        return false;
    }
    if (member->uncompressed_size < 0 || member->uncompressed_size > (int64_t)XX_HAP_MAX_DECODED) {
        return false;
    }

    packed = (uint8_t *)xx_mem_alloc(member->compressed_size != 0 ? (size_t)member->compressed_size : 1U);
    if (!packed) return false;
    if (member->compressed_size != 0 && !xx_hap_read_at(self, member->data_offset, packed, (size_t)member->compressed_size)) {
        xx_mem_free(packed);
        return false;
    }
    if (pd && xx_pd_is_stopped(pd)) {
        xx_mem_free(packed);
        return false;
    }

    if (member->method == (uint32_t)XX_HAP_METHOD_STORED) {
        /* Parse already refused a stored member whose sizes disagree; this
         * repeats it because the alternative is handing the caller fewer
         * bytes than it was told to expect. */
        if (member->compressed_size != member->uncompressed_size) {
            xx_mem_free(packed);
            return false;
        }
        *out = packed;
        *out_size = (size_t)member->compressed_size;
        return true;
    }
    if (member->method != (uint32_t)XX_HAP_METHOD_PPM) {
        /* A method byte the format may define but this reader does not
         * implement. Copying the payload through as stored would hand back
         * PPM-coded bytes that the caller cannot recognise as wrong. */
        xx_mem_free(packed);
        return false;
    }

    plain = (uint8_t *)xx_mem_alloc(member->uncompressed_size != 0 ? (size_t)member->uncompressed_size : 1U);
    if (!plain) {
        xx_mem_free(packed);
        return false;
    }
    /* The order-5 PPM decoder produces exactly the declared length; a short
     * decode is corruption, never a partial success. */
    if (!xx_hap_decode_memory(packed, (size_t)member->compressed_size, plain, (size_t)member->uncompressed_size, &written) ||
        written != (size_t)member->uncompressed_size) {
        xx_mem_free(plain);
        xx_mem_free(packed);
        return false;
    }
    xx_mem_free(packed);
    *out = plain;
    *out_size = (size_t)member->uncompressed_size;
    return true;
}

/* ---------------------------------------------------------- lifecycle --- */

void xx_hap_init(xx_hap *archive, xx_io_device *device, int64_t base_address)
XX_ARCHIVE_INIT_BODY(archive, device, base_address, XX_ENDIAN_LITTLE, XX_FILE_TYPE_HAP,
    "application/x-hap", "hap", xx_hap, archive->format.destroy = xx_hap_vtable_destroy;)

xx_hap *xx_hap_create(xx_io_device *device, int64_t base_address)
{
    xx_hap *archive = (xx_hap *)xx_mem_alloc(sizeof(*archive));

    if (!archive) return NULL;
    xx_hap_init(archive, device, base_address);
    return archive;
}

void xx_hap_destroy(xx_hap *archive)
XX_ARCHIVE_DESTROY_BODY(archive)

void xx_hap_free(xx_hap *archive)
XX_ARCHIVE_FREE_BODY(archive, xx_hap_destroy)

static void xx_hap_vtable_destroy(Abstractformat *self)
{
    xx_hap_destroy((xx_hap *)self);
}

/* -------------------------------------------------------------- format -- */

bool xx_hap_check_is_valid(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_VALID_BODY(xx_hap_stream, xx_hap_parse, xx_hap_stream_free)
}

bool xx_hap_handle_base_info(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_HANDLE_BASE_BODY(xx_hap, xx_hap_stream, xx_hap_parse, xx_hap_stream_free)
}

int64_t xx_hap_get_format_size(Abstractformat *self, xx_pd_struct *pd)
{
    return xx_archive_size_cached(self, pd, 0, true);
}

uint64_t xx_hap_get_number_of_archive_records(Abstractformat *self, xx_pd_struct *pd)
{
    if (!self || (!self->base_info_handled && !xx_format_handle_base_info(self, pd))) {
        return 0U;
    }
    return self->is_valid ? ((xx_hap *)self)->number_of_records : 0U;
}

/* ------------------------------------------------------------- records -- */

static bool xx_hap_set_record(xx_archive_record *record, const xx_hap_member *member)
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

xx_archive_record_state *xx_hap_create_archive_records_reading(Abstractformat *self, const xx_list_s *options, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_CREATE_BODY(xx_hap_stream, xx_hap_parse, xx_hap_stream_free, xx_hap_set_record)
}

const xx_archive_record *xx_hap_get_current_archive_record(Abstractformat *self, xx_archive_record_state *state)
{
    return self && state && state->format == self && state->has_record ? &state->current_record : NULL;
}

bool xx_hap_archive_record_move_to_next(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_NEXT_BODY(xx_hap_stream, xx_hap_set_record)
}

XX_ARCHIVE_DEFINE_DECODED_UNPACK_ADAPTERS(xx_hap_unpack_current_archive_record_b14, xx_hap_stream, xx_hap_member, xx_hap_decode, xx_hap_path_safe)
bool xx_hap_unpack_current_archive_record(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    return xx_archive_unpack_decoded_legacy(self, state, &xx_hap_unpack_current_archive_record_b14_ops, pd);
}

void xx_hap_free_archive_records_reading(Abstractformat *self, xx_archive_record_state *state)
{
    (void)self;
    xx_archive_record_state_free(state);
}
