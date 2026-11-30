#include "../../xx_archive_reader_common.h"
#include "../../xx_archive_unpack_helpers.h"
#include "../../xx_archive_reader_templates.h"
#include "../../xx_archive_record_helpers.h"
#include "../../xx_archive_name_policy.h"
#include "../../xx_format_io_helpers.h"
/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Micro Focus COBOL Library File (.lbr/.obr/.16/.32) archives.
 *
 * Fixed header, 0x100 bytes:
 *   +0x00  "Micro Focus COBOL Library File" then space padding
 *   +0x22  "MM/DD/YY  HH:MM:SS:hh" creation stamp, space padded, 21 bytes
 *   +0x90  u16be  block size, 0x0080 on everything seen
 *   +0x92  u16be  number of directory records
 *   +0x94  u32le  == 1
 *   +0x98  u32le  == 1
 *
 * Directory record, 18 bytes, the first at 0x100:
 *   +0x00  u32be  file offset of the NEXT record (may point backwards)
 *   +0x04  u32be  payload offset in 128-byte blocks
 *   +0x08  u32be  payload length in bytes
 *   +0x0c  u16be  DOS time
 *   +0x0e  u16be  DOS date
 *   +0x10  u16le  flags; only 0x0000 and 0x0001 occur
 *   +0x12  u8     name length, then that many name bytes (no terminator)
 *
 * Every numeric directory field is big-endian, as a COBOL runtime that began
 * life on IBM iron would have it; only the two header words at +0x94/+0x98
 * and the record flags are little-endian.
 *
 * Payloads are stored, never compressed: the payload begins at
 * (block << 7) and is copied out verbatim.
 */

#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/formats/executable/lbrcobol/xx_lbrcobol.h"
#include "../../common/xx_format_options.h"

#include "xxfclib/algo/store/xx_store.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/strings/xx_string.h"

#include <stdio.h>
#include "xxfclib/data/xx_data.h"

#define XX_LBRCOBOL_COPY_CHUNK (64 * 1024)

typedef struct xx_lbrcobol_member_s {
    char *name;
    int64_t header_offset;
    int64_t header_size;
    int64_t data_offset;
    int64_t compressed_size;
    int64_t uncompressed_size;
    uint32_t method;
    uint64_t timestamp;
    bool is_folder;
} xx_lbrcobol_member;

typedef struct xx_lbrcobol_stream_s {
    xx_lbrcobol_member *items;
    size_t count;
    size_t index;
    int64_t archive_size;
} xx_lbrcobol_stream;

static void xx_lbrcobol_vtable_destroy(Abstractformat *self);

/* ------------------------------------------------------------- helpers -- */

static bool xx_lbrcobol_read_at(Abstractformat *self, int64_t offset, uint8_t *buffer, size_t size)
{
    return xx_format_read_exact_abs(self ? self->device : NULL, offset, buffer, size, SIZE_MAX);
}

static bool xx_lbrcobol_range_within(int64_t total, int64_t offset, int64_t size)
{
    return offset >= 0 && size >= 0 && offset <= total && size <= total - offset;
}

/* Refuse anything that would escape the extraction directory. */
static bool xx_lbrcobol_path_safe(const char *name)
{
    return xx_archive_name_policy_ok(name, XX_NAME_LEGACY_SLASH_PARENT);
}

static void xx_lbrcobol_stream_free(void *pointer)
{
    XX_ARCHIVE_STREAM_FREE_BODY(xx_lbrcobol_stream)
}

/* Append a member, taking ownership of @p name. */
static bool xx_lbrcobol_add(xx_lbrcobol_stream *stream, const xx_lbrcobol_member *member)
{
    xx_lbrcobol_member *grown = (xx_lbrcobol_member *)xx_mem_realloc(stream->items, sizeof(*grown) * (stream->count + 1U));

    if (!grown) return false;
    stream->items = grown;
    stream->items[stream->count++] = *member;
    return true;
}

/* Every member is stored verbatim, so extraction is a bounded copy. */
static bool xx_lbrcobol_decode(Abstractformat *self, const xx_lbrcobol_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd)
{
    uint8_t *buffer;

    *out = NULL;
    *out_size = 0U;
    if (member->compressed_size < 0 || (uint64_t)member->compressed_size > (uint64_t)SIZE_MAX) {
        return false;
    }
    buffer = (uint8_t *)xx_mem_alloc(member->compressed_size != 0 ? (size_t)member->compressed_size : 1U);
    if (!buffer) return false;
    if (member->compressed_size != 0 && ((pd && xx_pd_is_stopped(pd)) || !xx_lbrcobol_read_at(self, member->data_offset, buffer, (size_t)member->compressed_size))) {
        xx_mem_free(buffer);
        return false;
    }
    *out = buffer;
    *out_size = (size_t)member->compressed_size;
    return true;
}

#define XX_LBRCOBOL_HEADER_SIZE 0x100
#define XX_LBRCOBOL_RECORD_SIZE 18
#define XX_LBRCOBOL_COUNT_OFFSET 0x92
#define XX_LBRCOBOL_MAGIC1_OFFSET 0x94
#define XX_LBRCOBOL_MAGIC2_OFFSET 0x98
/* Payload offsets are counted in 128-byte blocks. */
#define XX_LBRCOBOL_BLOCK_SHIFT 7
/* The record count is a u16, so it can never exceed this; the cap is here so
 * that a later widening of the field cannot turn into an unbounded walk. */
#define XX_LBRCOBOL_MAX_MEMBERS 0x10000
#define XX_LBRCOBOL_MAX_NAME 255

/* Member names are plain COBOL module names plus '-', '.' and '_'. Anything
 * outside printable ASCII means the link field has walked off the directory
 * into payload bytes, which is the only way the chain can be seen to have
 * gone wrong: the links carry no ordering or termination invariant. */
static bool xx_lbrcobol_name_valid(const char *name, int32_t size)
{
    int32_t index;

    for (index = 0; index < size; ++index) {
        uint8_t value = (uint8_t)name[index];
        if (value < 0x20U || value > 0x7eU) return false;
    }
    return true;
}

static xx_lbrcobol_stream *xx_lbrcobol_parse(Abstractformat *self, xx_pd_struct *pd)
{
    uint8_t header[XX_LBRCOBOL_HEADER_SIZE];
    xx_lbrcobol_stream *stream = NULL;
    char *name = NULL;
    int64_t total;
    int64_t span;
    int64_t offset;
    int64_t archive_end;
    int32_t count;
    int32_t index;

    if (!self || !self->device || self->base_address < 0) return NULL;
    total = xx_io_total_size(self->device);
    if (total < self->base_address) return NULL;
    span = total - self->base_address;
    if (span < (int64_t)(XX_LBRCOBOL_HEADER_SIZE + XX_LBRCOBOL_RECORD_SIZE + 2)) {
        return NULL;
    }
    if (!xx_lbrcobol_read_at(self, self->base_address, header, sizeof(header))) {
        return NULL;
    }

    /* The 30-byte title plus the four spaces that follow it, and the two
     * little-endian ones at +0x94/+0x98. Together these are what separates a
     * library from any other file that happens to start with text; the two
     * constant words in particular are the cheap part of the signature and
     * are exactly what a later reader will be tempted to drop. */
    if (xx_rt_memcmp(header, "Micro Focus COBOL Library File", 30) != 0) {
        return NULL;
    }
    if (xx_rt_memcmp(header + 0x1e, "    ", 4) != 0) return NULL;
    if (xx_data_get_u32(header + XX_LBRCOBOL_MAGIC1_OFFSET, 4, 0, false) != 1U) return NULL;
    if (xx_data_get_u32(header + XX_LBRCOBOL_MAGIC2_OFFSET, 4, 0, false) != 1U) return NULL;

    count = (int32_t)xx_data_get_u16(header + XX_LBRCOBOL_COUNT_OFFSET, 2, 0, true);
    /* An empty library is not a thing worth accepting: with no records the
     * header alone would match, and the directory could not be checked. */
    if (count <= 0 || count > XX_LBRCOBOL_MAX_MEMBERS) return NULL;

    stream = (xx_lbrcobol_stream *)xx_mem_alloc(sizeof(*stream));
    if (!stream) return NULL;
    xx_mem_zero(stream, sizeof(*stream));

    archive_end = XX_LBRCOBOL_HEADER_SIZE;
    offset = XX_LBRCOBOL_HEADER_SIZE;

    for (index = 0; index < count; ++index) {
        uint8_t record[XX_LBRCOBOL_RECORD_SIZE + 1];
        xx_lbrcobol_member member;
        int64_t next;
        int64_t data_offset;
        int64_t data_size;
        int64_t name_offset;
        int32_t name_size;

        if (pd && xx_pd_is_stopped(pd)) goto fail;
        /* The link field is free to point backwards, so there is no ordering
         * invariant to lean on: the header record count is the only bound and
         * every hop has to be re-validated against the span. */
        if (!xx_lbrcobol_range_within(span, offset, XX_LBRCOBOL_RECORD_SIZE + 1)) {
            goto fail;
        }
        if (!xx_lbrcobol_read_at(self, self->base_address + offset, record, sizeof(record))) {
            goto fail;
        }

        next = (int64_t)xx_data_get_u32(record + 0, 4, 0, true);
        data_offset = (int64_t)xx_data_get_u32(record + 4, 4, 0, true) << XX_LBRCOBOL_BLOCK_SHIFT;
        data_size = (int64_t)xx_data_get_u32(record + 8, 4, 0, true);

        if (!xx_lbrcobol_range_within(span, data_offset, data_size)) goto fail;
        /* A payload can never overlap the fixed header. This is the cheapest
         * structural test that keeps a random "Micro Focus"-prefixed blob
         * from parsing as a directory, because a bogus block number almost
         * always lands inside the first 128-byte block. */
        if (data_size > 0 && data_offset < XX_LBRCOBOL_HEADER_SIZE) goto fail;

        /* Pascal name: the length byte is the sole authority. The buffer is
         * not NUL-terminated and is space padded out to the next record. */
        name_size = (int32_t)record[XX_LBRCOBOL_RECORD_SIZE];
        if (name_size < 1 || name_size > XX_LBRCOBOL_MAX_NAME) goto fail;
        name_offset = offset + XX_LBRCOBOL_RECORD_SIZE + 1;
        if (!xx_lbrcobol_range_within(span, name_offset, name_size)) goto fail;

        name = (char *)xx_mem_alloc((size_t)name_size + 1U);
        if (!name) goto fail;
        if (!xx_lbrcobol_read_at(self, self->base_address + name_offset, (uint8_t *)name, (size_t)name_size)) {
            goto fail;
        }
        name[name_size] = '\0';
        if (!xx_lbrcobol_name_valid(name, name_size)) goto fail;
        {
            int32_t position;
            for (position = 0; position < name_size; ++position) {
                if (name[position] == '\\') name[position] = '/';
            }
        }

        xx_mem_zero(&member, sizeof(member));
        member.name = name;
        member.header_offset = self->base_address + offset;
        member.header_size = XX_LBRCOBOL_RECORD_SIZE + 1 + name_size;
        member.data_offset = self->base_address + data_offset;
        member.compressed_size = data_size;
        member.uncompressed_size = data_size;
        member.method = 0U;
        /* DOS date/time packed the usual way. The record stores the time
         * first and the date second, the reverse of the obvious order;
         * swapping them silently yields nonsense stamps rather than an
         * error. The flags word at +0x10 carries nothing this reader
         * publishes, so it is not read at all. */
        member.timestamp = ((uint64_t)xx_data_get_u16(record + 14, 2, 0, true) << 16) | (uint64_t)xx_data_get_u16(record + 12, 2, 0, true);
        member.is_folder = false;

        if (!xx_lbrcobol_add(stream, &member)) goto fail;
        name = NULL; /* owned by the stream now */

        if (offset + member.header_size > archive_end) {
            archive_end = offset + member.header_size;
        }
        if (data_offset + data_size > archive_end) {
            archive_end = data_offset + data_size;
        }

        offset = next;
    }

    /* The final 128-byte block is padded, so a few slack bytes after the last
     * member are normal and are left as overlay rather than rejected. */
    stream->archive_size = archive_end < span ? archive_end : span;
    return stream;

fail:
    xx_str_free(name);
    xx_lbrcobol_stream_free(stream);
    return NULL;
}

/* ---------------------------------------------------------- lifecycle --- */

void xx_lbrcobol_init(xx_lbrcobol *archive, xx_io_device *device, int64_t base_address)
XX_ARCHIVE_INIT_BODY(archive, device, base_address, XX_ENDIAN_BIG, XX_FILE_TYPE_LBRCOBOL,
    "application/x-mf-cobol-library", "lbr", xx_lbrcobol, archive->format.destroy = xx_lbrcobol_vtable_destroy;)

xx_lbrcobol *xx_lbrcobol_create(xx_io_device *device, int64_t base_address)
{
    xx_lbrcobol *archive = (xx_lbrcobol *)xx_mem_alloc(sizeof(*archive));

    if (!archive) return NULL;
    xx_lbrcobol_init(archive, device, base_address);
    return archive;
}

void xx_lbrcobol_destroy(xx_lbrcobol *archive)
XX_ARCHIVE_DESTROY_BODY(archive)

void xx_lbrcobol_free(xx_lbrcobol *archive)
{
    if (!archive) return;
    xx_lbrcobol_destroy(archive);
    xx_mem_free(archive);
}

static void xx_lbrcobol_vtable_destroy(Abstractformat *self)
{
    xx_lbrcobol_destroy((xx_lbrcobol *)self);
}

/* -------------------------------------------------------------- format -- */

bool xx_lbrcobol_check_is_valid(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_VALID_BODY(xx_lbrcobol_stream, xx_lbrcobol_parse, xx_lbrcobol_stream_free)
}

bool xx_lbrcobol_handle_base_info(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_HANDLE_BASE_BODY(xx_lbrcobol, xx_lbrcobol_stream, xx_lbrcobol_parse, xx_lbrcobol_stream_free)
}

int64_t xx_lbrcobol_get_format_size(Abstractformat *self, xx_pd_struct *pd)
{
    return xx_archive_size_cached(self, pd, 0, true);
}

uint64_t xx_lbrcobol_get_number_of_archive_records(Abstractformat *self, xx_pd_struct *pd)
{
    if (!self || (!self->base_info_handled && !xx_format_handle_base_info(self, pd))) {
        return 0U;
    }
    return self->is_valid ? ((xx_lbrcobol *)self)->number_of_records : 0U;
}

/* ------------------------------------------------------------- records -- */

static bool xx_lbrcobol_set_record(xx_archive_record *record, const xx_lbrcobol_member *member)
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

xx_archive_record_state *xx_lbrcobol_create_archive_records_reading(Abstractformat *self, const xx_list_s *options, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_CREATE_BODY(xx_lbrcobol_stream, xx_lbrcobol_parse, xx_lbrcobol_stream_free, xx_lbrcobol_set_record)
}

const xx_archive_record *xx_lbrcobol_get_current_archive_record(Abstractformat *self, xx_archive_record_state *state)
{
    return self && state && state->format == self && state->has_record ? &state->current_record : NULL;
}

bool xx_lbrcobol_archive_record_move_to_next(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_NEXT_BODY(xx_lbrcobol_stream, xx_lbrcobol_set_record)
}

XX_ARCHIVE_DEFINE_DECODED_UNPACK_ADAPTERS(xx_lbrcobol_unpack_current_archive_record_b14, xx_lbrcobol_stream, xx_lbrcobol_member, xx_lbrcobol_decode, xx_lbrcobol_path_safe)
bool xx_lbrcobol_unpack_current_archive_record(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    return xx_archive_unpack_decoded_legacy(self, state, &xx_lbrcobol_unpack_current_archive_record_b14_ops, pd);
}

void xx_lbrcobol_free_archive_records_reading(Abstractformat *self, xx_archive_record_state *state)
{
    (void)self;
    xx_archive_record_state_free(state);
}
