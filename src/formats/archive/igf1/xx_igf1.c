/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * IGF compressed files as shipped inside Win16/Win95 installers
 * (SETUP.EX_, *.DL_, *.HL_, *.IC_ and friends).
 *
 * The container holds exactly one member. There is no directory, no chain
 * and no terminator; everything is in the one header at offset 0:
 *
 *   0x00  u16 LE  magic 0xECDB
 *   0x02  u16 LE  version, 0x0200 in every known file
 *   0x06  u16 LE  group id
 *   0x0c  u32 LE  file id
 *   0x10  u32 LE  pack time, seconds since the Unix epoch
 *   0x14  u32 LE  file time, seconds since the Unix epoch (0 = absent)
 *   0x1c  i32 LE  uncompressed size
 *   0x20  u32 LE  CRC-32 register over the plain bytes (see below)
 *   0x24  i32 LE  compressed size
 *   0x28  u32 LE  the same over the packed bytes
 *   0x2c  u32 LE  data offset, absolute from the start of the container
 *   0x30  u32 LE  one's complement of the data offset
 *   0x34  i32 LE  compressed size, repeated
 *   0x38  the member name, NUL terminated, padded out to the data offset
 *
 * The two checksums use the polynomial of the ordinary CRC-32 (reflected,
 * 0xEDB88320), but the register starts at 0 and is not inverted at the end;
 * found by measurement, true for both fields of every known file. The packed
 * one is always verified, the plain one for coded members (the bytes of a
 * stored member are the packed ones). They are not published as a record CRC,
 * which means the ordinary CRC-32 to a caller.
 *
 * The header states no method number. A zero uncompressed size is how this
 * container spells "stored"; anything else is an LHA -lh4- stream, which is
 * the only codec the format ever uses. Those two derived values are what
 * land in member.method.
 *
 * A two-byte magic detects nothing on its own. What makes this safe is the
 * pair at 0x2c/0x30: the data offset and its exact one's complement, plus
 * the compressed size stated twice and having to agree. Those three
 * redundancies are the whole defence and must not be loosened.
 */

#include "../../xx_archive_reader_common.h"
#include "../../xx_archive_unpack_helpers.h"
#include "../../xx_archive_reader_templates.h"
#include "../../xx_archive_record_helpers.h"
#include "../../xx_archive_name_policy.h"
#include "../../xx_format_io_helpers.h"
#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/formats/archive/igf1/xx_igf1.h"
#include "../../common/xx_format_options.h"

#include "xxfclib/algo/crc/xx_crc.h"
#include "xxfclib/algo/store/xx_store.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/strings/xx_string.h"
#include "xxfclib/algo/lzh/xx_lzh.h"

#include <stdio.h>
#include "xxfclib/data/xx_data.h"

#define XX_IGF1_COPY_CHUNK (64 * 1024)

typedef struct xx_igf1_member_s {
    char *name;
    int64_t header_offset;
    int64_t header_size;
    int64_t data_offset;
    int64_t compressed_size;
    int64_t uncompressed_size;
    uint32_t method;
    uint32_t plain_checksum;
    uint32_t packed_checksum;
    uint64_t timestamp;
    bool is_folder;
} xx_igf1_member;

typedef struct xx_igf1_stream_s {
    xx_igf1_member *items;
    size_t count;
    size_t index;
    int64_t archive_size;
} xx_igf1_stream;

static void xx_igf1_vtable_destroy(Abstractformat *self);

/* ------------------------------------------------------------- helpers -- */

static bool xx_igf1_read_at(Abstractformat *self, int64_t offset, uint8_t *buffer, size_t size)
{
    return xx_format_read_exact_abs(self ? self->device : NULL, offset, buffer, size, SIZE_MAX);
}

static bool xx_igf1_range_within(int64_t total, int64_t offset, int64_t size)
{
    return offset >= 0 && size >= 0 && offset <= total && size <= total - offset;
}

/* Refuse anything that would escape the extraction directory. */
static bool xx_igf1_path_safe(const char *name)
{
    return xx_archive_name_policy_ok(name, XX_NAME_LEGACY_SLASH_PARENT);
}

static void xx_igf1_stream_free(void *pointer)
{
    XX_ARCHIVE_STREAM_FREE_BODY(xx_igf1_stream)
}

/* Append a member, taking ownership of @p name. */
static bool xx_igf1_add(xx_igf1_stream *stream, const xx_igf1_member *member)
{
    xx_igf1_member *grown = (xx_igf1_member *)xx_mem_realloc(stream->items, sizeof(*grown) * (stream->count + 1U));

    if (!grown) return false;
    stream->items = grown;
    stream->items[stream->count++] = *member;
    return true;
}

#define XX_IGF1_HEADER_SIZE 0x38
#define XX_IGF1_MAGIC 0xECDBU
#define XX_IGF1_MAX_MEMBERS 1
#define XX_IGF1_MAX_NAME_SIZE 260
#define XX_IGF1_MAX_UNCOMPRESSED 0x40000000
#define XX_IGF1_MAX_DECODED (256 * 1024 * 1024)
#define XX_IGF1_METHOD_STORE 0U
#define XX_IGF1_METHOD_LZH4 4U

/* Forward declarations: the parse and the decode
 * call into each other's helpers. */
static bool xx_igf1_name_valid(const char *name);
static xx_igf1_stream *xx_igf1_parse(Abstractformat *self, xx_pd_struct *pd);
static bool xx_igf1_decode(Abstractformat *self, const xx_igf1_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd);

/* The container holds exactly one member; the cap exists only so the shape
 * matches every other reader here. */
/* The name is NUL terminated behind the header and padded out to the data
 * offset; MS-DOS/Win16 paths never come near this ceiling. */
/* 1 GB sanity cap on the stated uncompressed size, as in the reference. */

/* Win16 installer paths: printable ASCII only, and none of the characters a
 * path cannot carry. A backslash is legal here and is folded to '/' by the
 * caller, so it is deliberately not in the reject set. */
static bool xx_igf1_name_valid(const char *name)
{
    size_t index;

    if (!name || !name[0]) return false;
    for (index = 0U; name[index] != '\0'; ++index) {
        uint8_t byte = (uint8_t)name[index];

        if (byte < 0x20U || byte > 0x7EU) return false;
        if (byte == '"' || byte == '*' || byte == '<' || byte == '>' || byte == '?' || byte == '|' || byte == ':') {
            return false;
        }
    }
    return true;
}

static xx_igf1_stream *xx_igf1_parse(Abstractformat *self, xx_pd_struct *pd)
{
    xx_igf1_stream *stream = NULL;
    xx_igf1_member member;
    uint8_t header[XX_IGF1_HEADER_SIZE];
    uint8_t name_area[XX_IGF1_MAX_NAME_SIZE + 1];
    char name[XX_IGF1_MAX_NAME_SIZE + 1];
    int64_t total;
    int64_t span;
    int64_t uncompressed_size;
    int64_t compressed_size;
    int64_t size_again;
    int64_t data_offset;
    int64_t name_room;
    uint32_t data_offset_raw;
    uint32_t complement;
    uint32_t file_time;
    int64_t terminator;
    int64_t index;

    if (!self || !self->device || self->base_address < 0) return NULL;
    total = xx_io_total_size(self->device);
    if (total < self->base_address) return NULL;
    span = total - self->base_address;
    /* Header plus at least one name byte and its terminator. */
    if (span < (XX_IGF1_HEADER_SIZE + 2)) return NULL;

    if (pd && xx_pd_is_stopped(pd)) return NULL;
    if (!xx_igf1_read_at(self, self->base_address, header, (size_t)XX_IGF1_HEADER_SIZE)) {
        return NULL;
    }
    /* Two magic bytes say almost nothing; the redundancy checks below are
     * what actually identify the format. */
    if (xx_data_get_u16(header, 2, 0, false) != XX_IGF1_MAGIC) return NULL;

    uncompressed_size = (int64_t)(int32_t)xx_data_get_u32(header + 0x1c, 4, 0, false);
    compressed_size = (int64_t)(int32_t)xx_data_get_u32(header + 0x24, 4, 0, false);
    data_offset_raw = xx_data_get_u32(header + 0x2c, 4, 0, false);
    complement = xx_data_get_u32(header + 0x30, 4, 0, false);
    size_again = (int64_t)(int32_t)xx_data_get_u32(header + 0x34, 4, 0, false);
    file_time = xx_data_get_u32(header + 0x14, 4, 0, false);

    if (uncompressed_size < 0 || compressed_size < 0) return NULL;
    /* The one's-complement word at 0x30 is the real signature of this
     * format: 32 bits that must invert the data offset exactly. Loosening
     * this turns the reader into "any file starting DB EC". */
    if ((int32_t)data_offset_raw <= 0) return NULL;
    if (data_offset_raw != (uint32_t)~complement) return NULL;
    /* The compressed size is stated twice and both copies must agree -- the
     * second half of the detection. */
    if (size_again <= 0 || size_again != compressed_size) return NULL;
    if (uncompressed_size > XX_IGF1_MAX_UNCOMPRESSED) return NULL;

    data_offset = (int64_t)data_offset_raw;
    /* At least one name byte and a terminator must fit between the header
     * and the data. */
    if (data_offset < (XX_IGF1_HEADER_SIZE + 1)) return NULL;
    if (!xx_igf1_range_within(span, data_offset, compressed_size)) return NULL;

    name_room = data_offset - XX_IGF1_HEADER_SIZE;
    if (name_room > (XX_IGF1_MAX_NAME_SIZE + 1)) {
        name_room = XX_IGF1_MAX_NAME_SIZE + 1;
    }
    if (!xx_igf1_range_within(span, (int64_t)XX_IGF1_HEADER_SIZE, name_room)) {
        return NULL;
    }
    if (!xx_igf1_read_at(self, self->base_address + XX_IGF1_HEADER_SIZE, name_area, (size_t)name_room)) {
        return NULL;
    }
    terminator = -1;
    for (index = 0; index < name_room; ++index) {
        if (name_area[index] == 0) {
            terminator = index;
            break;
        }
    }
    /* Terminator at 0 means an empty name, which no writer produces. */
    if (terminator <= 0) return NULL;
    for (index = 0; index < terminator; ++index) {
        /* Installer paths are DOS style; the caller wants '/'. */
        name[index] = (name_area[index] == (uint8_t)'\\') ? '/' : (char)name_area[index];
    }
    name[terminator] = '\0';
    if (!xx_igf1_name_valid(name)) return NULL;

    stream = (xx_igf1_stream *)xx_mem_alloc(sizeof(*stream));
    if (!stream) return NULL;
    xx_mem_zero(stream, sizeof(*stream));

    xx_mem_zero(&member, sizeof(member));
    member.name = xx_str_dup(name);
    if (!member.name) goto fail;
    member.header_offset = self->base_address;
    member.header_size = data_offset;
    member.data_offset = self->base_address + data_offset;
    member.compressed_size = compressed_size;
    if (uncompressed_size == 0) {
        /* The header states no method. A zero uncompressed size is how this
         * container spells "stored", and it then states no plain length
         * either, so the stream's own length is it. */
        member.method = XX_IGF1_METHOD_STORE;
        member.uncompressed_size = compressed_size;
    } else {
        member.method = XX_IGF1_METHOD_LZH4;
        member.uncompressed_size = uncompressed_size;
    }
    member.plain_checksum = xx_data_get_u32(header + 0x20, 4, 0, false);
    member.packed_checksum = xx_data_get_u32(header + 0x28, 4, 0, false);
    /* Seconds since the Unix epoch already; 0 means "no timestamp". */
    member.timestamp = (uint64_t)file_time;
    member.is_folder = false;
    if (!xx_igf1_add(stream, &member)) {
        xx_str_free(member.name);
        goto fail;
    }

    if (pd && xx_pd_is_stopped(pd)) goto fail;
    /* Anything past the member is an overlay, not part of the container. */
    stream->archive_size = data_offset + compressed_size;
    return stream;

fail:
    xx_igf1_stream_free(stream);
    return NULL;
}

/* Refuse to allocate more than this for the member, whatever the header
 * claims: the uncompressed size is attacker-controlled. */

/* The header carries no method field; parse derives these two from the
 * uncompressed size, so they are the only values that can appear here. */

/* The CRC-32 register itself: start value 0, no final inversion. */
static uint32_t xx_igf1_checksum(const uint8_t *data, size_t size)
{
    return xx_crc32_calc(0xFFFFFFFFU, data, size) ^ 0xFFFFFFFFU;
}

static bool xx_igf1_decode(Abstractformat *self, const xx_igf1_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd)
{
    uint8_t *packed = NULL;
    uint8_t *plain = NULL;
    size_t written = 0U;

    *out = NULL;
    *out_size = 0U;
    if (!self || !member) return false;
    if (pd && xx_pd_is_stopped(pd)) return false;
    if (member->compressed_size <= 0 || member->uncompressed_size <= 0 || member->uncompressed_size > XX_IGF1_MAX_DECODED ||
        (uint64_t)member->compressed_size > (uint64_t)SIZE_MAX) {
        return false;
    }
    /* Any method but the two parse can produce would mean a reader change
     * that forgot this switch; treating an unknown one as stored hands the
     * caller LZH-coded bytes dressed up as data. */
    if (member->method != XX_IGF1_METHOD_STORE && member->method != XX_IGF1_METHOD_LZH4) {
        return false;
    }

    packed = (uint8_t *)xx_mem_alloc((size_t)member->compressed_size);
    if (!packed) return false;
    if (!xx_igf1_read_at(self, member->data_offset, packed, (size_t)member->compressed_size)) {
        xx_mem_free(packed);
        return false;
    }
    if ((pd && xx_pd_is_stopped(pd)) || xx_igf1_checksum(packed, (size_t)member->compressed_size) != member->packed_checksum) {
        xx_mem_free(packed);
        return false;
    }

    plain = (uint8_t *)xx_mem_alloc((size_t)member->uncompressed_size);
    if (!plain) {
        xx_mem_free(packed);
        return false;
    }

    if (member->method == XX_IGF1_METHOD_STORE) {
        size_t index;
        /* parse sets uncompressed_size = compressed_size for a stored
         * member, so this is a straight copy of the whole stream. */
        for (index = 0U; index < (size_t)member->uncompressed_size; ++index) {
            plain[index] = packed[index];
        }
        written = (size_t)member->uncompressed_size;
    } else if (!xx_lzh5_decode_memory(packed, (size_t)member->compressed_size, plain, (size_t)member->uncompressed_size, 4, &written)) {
        written = 0U;
        xx_mem_free(packed);
        xx_mem_free(plain);
        return false;
    }
    xx_mem_free(packed);

    /* A short decode reported as success is the one failure a caller cannot
     * detect, so the decoded length must match the header exactly. */
    if (written != (size_t)member->uncompressed_size ||
        (member->method == XX_IGF1_METHOD_LZH4 && xx_igf1_checksum(plain, written) != member->plain_checksum)) {
        xx_mem_free(plain);
        return false;
    }
    *out = plain;
    *out_size = written;
    return true;
}

/* ---------------------------------------------------------- lifecycle --- */

void xx_igf1_init(xx_igf1 *archive, xx_io_device *device, int64_t base_address)
XX_ARCHIVE_INIT_BODY(archive, device, base_address, XX_ENDIAN_LITTLE, XX_FILE_TYPE_IGF1,
    "application/x-igf", "ex_", xx_igf1, archive->format.destroy = xx_igf1_vtable_destroy;)

xx_igf1 *xx_igf1_create(xx_io_device *device, int64_t base_address)
XX_ARCHIVE_CREATE_EARLY_BODY(xx_igf1, archive, xx_igf1_init, device, base_address)

void xx_igf1_destroy(xx_igf1 *archive)
XX_ARCHIVE_DESTROY_BODY(archive)

void xx_igf1_free(xx_igf1 *archive)
XX_ARCHIVE_FREE_BODY(archive, xx_igf1_destroy)

static void xx_igf1_vtable_destroy(Abstractformat *self)
{
    xx_igf1_destroy((xx_igf1 *)self);
}

/* -------------------------------------------------------------- format -- */

bool xx_igf1_check_is_valid(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_VALID_BODY(xx_igf1_stream, xx_igf1_parse, xx_igf1_stream_free)
}

bool xx_igf1_handle_base_info(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_HANDLE_BASE_BODY(xx_igf1, xx_igf1_stream, xx_igf1_parse, xx_igf1_stream_free)
}

int64_t xx_igf1_get_format_size(Abstractformat *self, xx_pd_struct *pd)
{
    return xx_archive_size_cached(self, pd, 0, true);
}

uint64_t xx_igf1_get_number_of_archive_records(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_COUNT_CACHED_BODY(self, pd, ((xx_igf1 *)self)->number_of_records, true)
}

/* ------------------------------------------------------------- records -- */

static bool xx_igf1_set_record(xx_archive_record *record, const xx_igf1_member *member)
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

xx_archive_record_state *xx_igf1_create_archive_records_reading(Abstractformat *self, const xx_list_s *options, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_CREATE_BODY(xx_igf1_stream, xx_igf1_parse, xx_igf1_stream_free, xx_igf1_set_record)
}

const xx_archive_record *xx_igf1_get_current_archive_record(Abstractformat *self, xx_archive_record_state *state)
{
    return self && state && state->format == self && state->has_record ? &state->current_record : NULL;
}

bool xx_igf1_archive_record_move_to_next(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_NEXT_BODY(xx_igf1_stream, xx_igf1_set_record)
}

XX_ARCHIVE_DEFINE_DECODED_UNPACK_ADAPTERS(xx_igf1_unpack, xx_igf1_stream, xx_igf1_member, xx_igf1_decode, xx_igf1_path_safe)
bool xx_igf1_unpack_current_archive_record(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    return xx_archive_unpack_decoded_legacy(self, state, &xx_igf1_unpack_ops, pd);
}

void xx_igf1_free_archive_records_reading(Abstractformat *self, xx_archive_record_state *state)
{
    (void)self;
    xx_archive_record_state_free(state);
}
