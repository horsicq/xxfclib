#include "../../xx_archive_reader_common.h"
#include "../../xx_archive_unpack_helpers.h"
#include "../../xx_archive_reader_templates.h"
#include "../../xx_archive_record_helpers.h"
#include "../../xx_archive_name_policy.h"
#include "../../xx_format_io_helpers.h"
/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * AIX big archives ("<bigaf>\n", the 64-bit successor to "<bigaf>"'s
 * 32-bit sibling).
 *
 * Every numeric field is decimal ASCII, blank padded, and an all-blank field
 * is a legitimate zero -- there is not a single binary integer in the
 * container.
 *
 * File header, 128 bytes at offset 0:
 *
 *   0x00..0x07  magic "<bigaf>\n"
 *   0x08..0x43  member-table / free-list / symbol-table offsets, unused here
 *   0x44 (68)   offset of the first member header, 20 bytes decimal
 *   0x58 (88)   offset of the last member header, 20 bytes decimal
 *   0x6C (108)  remaining header fields, unused here
 *
 * Member header, 112 bytes, at the offset the chain points to:
 *
 *   0x00 (0)    payload size, 20 bytes decimal
 *   0x14 (20)   offset of the NEXT member header, 20 bytes decimal
 *   0x28 (40)   previous offset, date, uid, gid, mode -- unused here
 *   0x6C (108)  name length, 4 bytes decimal
 *   0x70 (112)  the name itself, name-length bytes
 *
 * After the name come two terminator bytes, and the payload then starts at
 * the next even offset. Members are always stored, never compressed.
 *
 * The directory is a linked list rather than a table: there is no member
 * count anywhere, so the walk ends when the chain reaches the offset the file
 * header names as the last member, or when a next-offset of zero says the
 * chain is over.
 */

#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/formats/archive/bigaf/xx_bigaf.h"
#include "../../common/xx_format_options.h"

#include "xxfclib/algo/store/xx_store.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/strings/xx_string.h"

#include <stdio.h>

#define XX_BIGAF_COPY_CHUNK (64 * 1024)

typedef struct xx_bigaf_member_s {
    char *name;
    int64_t header_offset;
    int64_t header_size;
    int64_t data_offset;
    int64_t compressed_size;
    int64_t uncompressed_size;
    uint32_t method;
    uint64_t timestamp;
    bool is_folder;
} xx_bigaf_member;

typedef struct xx_bigaf_stream_s {
    xx_bigaf_member *items;
    size_t count;
    size_t index;
    int64_t archive_size;
    bool complete;
} xx_bigaf_stream;

static void xx_bigaf_vtable_destroy(Abstractformat *self);

/* ------------------------------------------------------------- helpers -- */

static bool xx_bigaf_read_at(Abstractformat *self, int64_t offset, uint8_t *buffer, size_t size)
{
    return xx_format_read_exact_abs(self ? self->device : NULL, offset, buffer, size, SIZE_MAX);
}

static bool xx_bigaf_range_within(int64_t total, int64_t offset, int64_t size)
{
    return offset >= 0 && size >= 0 && offset <= total && size <= total - offset;
}

/* Refuse anything that would escape the extraction directory. */
static bool xx_bigaf_path_safe(const char *name)
{
    return xx_archive_name_policy_ok(name, XX_NAME_LEGACY_SLASH_PARENT);
}

static void xx_bigaf_stream_free(void *pointer)
{
    XX_ARCHIVE_STREAM_FREE_BODY(xx_bigaf_stream)
}

/* Append a member, taking ownership of @p name. */
static bool xx_bigaf_add(xx_bigaf_stream *stream, const xx_bigaf_member *member)
{
    xx_bigaf_member *grown = (xx_bigaf_member *)xx_mem_realloc(stream->items, sizeof(*grown) * (stream->count + 1U));

    if (!grown) return false;
    stream->items = grown;
    stream->items[stream->count++] = *member;
    return true;
}

/* Every member is stored verbatim, so extraction is a bounded copy. */
static bool xx_bigaf_decode(Abstractformat *self, const xx_bigaf_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd)
{
    uint8_t *buffer;

    *out = NULL;
    *out_size = 0U;
    if (member->compressed_size < 0 || (uint64_t)member->compressed_size > (uint64_t)SIZE_MAX) {
        return false;
    }
    buffer = (uint8_t *)xx_mem_alloc(member->compressed_size != 0 ? (size_t)member->compressed_size : 1U);
    if (!buffer) return false;
    if (member->compressed_size != 0 && ((pd && xx_pd_is_stopped(pd)) || !xx_bigaf_read_at(self, member->data_offset, buffer, (size_t)member->compressed_size))) {
        xx_mem_free(buffer);
        return false;
    }
    *out = buffer;
    *out_size = (size_t)member->compressed_size;
    return true;
}

#define XX_BIGAF_HEADER_SIZE 128
#define XX_BIGAF_MEMBER_HEADER 112
#define XX_BIGAF_MAX_MEMBERS 100000
#define XX_BIGAF_MAX_NAME 4096

/* Every numeric field is decimal ASCII, blank padded; an all-blank field is a
 * legitimate zero. No sign is accepted: a negative size or offset is never
 * legitimate here, and accepting one would only push the rejection further
 * down into the range checks. */
static bool xx_bigaf_number(const uint8_t *data, size_t size, int64_t *value)
{
    size_t start = 0U;
    size_t end = size;
    int64_t result = 0;

    while ((start < end) && ((data[start] == ' ') || (data[start] == '\t'))) {
        ++start;
    }
    while ((end > start) && ((data[end - 1U] == ' ') || (data[end - 1U] == '\t') || (data[end - 1U] == '\n') || (data[end - 1U] == '\r'))) {
        --end;
    }
    if (start == end) {
        *value = 0;
        return true;
    }
    for (; start < end; ++start) {
        uint8_t digit = data[start];

        if ((digit < (uint8_t)'0') || (digit > (uint8_t)'9')) return false;
        /* A 20-character field has room for more than int64_t holds. */
        if (result > (INT64_MAX - (int64_t)(digit - (uint8_t)'0')) / 10) return false;
        result = (result * 10) + (int64_t)(digit - (uint8_t)'0');
    }
    *value = result;
    return true;
}

/* The name is a fixed-length field, not a C string: AIX pads it with blanks,
 * some writers pad with NULs, and bytes above 0x7E are legal because the name
 * is whatever the creating locale produced. So, unlike most containers here,
 * high bytes are deliberately NOT a rejection -- only control bytes are.
 * Returns the usable length, or 0 when the field is implausible. */
static size_t xx_bigaf_name_length(const uint8_t *data, size_t size)
{
    size_t length = 0U;
    size_t index;

    for (index = 0U; index < size; ++index) {
        if ((data[index] < 0x20U) && (data[index] != 0U)) return 0U;
    }
    while ((length < size) && (data[length] != 0U)) ++length;
    while ((length > 0U) && (data[length - 1U] == (uint8_t)' ')) --length;
    return length;
}

static xx_bigaf_stream *xx_bigaf_parse(Abstractformat *self, xx_pd_struct *pd)
{
    xx_bigaf_stream *stream;
    uint8_t header[XX_BIGAF_HEADER_SIZE];
    uint8_t entry[XX_BIGAF_MEMBER_HEADER];
    int64_t total;
    int64_t span;
    int64_t first;
    int64_t last;
    int64_t offset;
    bool hit_member_limit = false;

    if (!self || !self->device || self->base_address < 0) return NULL;
    total = xx_io_total_size(self->device);
    if (total < self->base_address) return NULL;
    span = total - self->base_address;
    if (span < XX_BIGAF_HEADER_SIZE) return NULL;
    if (!xx_bigaf_read_at(self, self->base_address, header, sizeof(header)) || header[0] != '<' || header[1] != 'b' || header[2] != 'i' || header[3] != 'g' ||
        header[4] != 'a' || header[5] != 'f' || header[6] != '>' || header[7] != '\n') {
        return NULL;
    }
    /* The magic alone is weak identification -- it is printable text that can
     * occur in a document. What actually separates a big archive from a file
     * that merely contains the string is that these two 20-byte fields must
     * be decimal ASCII and must name a first member that lies inside the
     * file; loosening either turns the walk below into a scan of arbitrary
     * bytes. */
    if (!xx_bigaf_number(header + 68, 20U, &first)) return NULL;
    if (!xx_bigaf_number(header + 88, 20U, &last)) return NULL;
    if ((first < XX_BIGAF_HEADER_SIZE) || (first >= span)) return NULL;

    stream = (xx_bigaf_stream *)xx_mem_alloc(sizeof(*stream));
    if (!stream) return NULL;
    xx_mem_zero(stream, sizeof(*stream));

    offset = first;
    while (offset > 0) {
        xx_bigaf_member member;
        uint8_t *name_field = NULL;
        char *name;
        int64_t size;
        int64_t next;
        int64_t name_length;
        int64_t data_offset;
        size_t usable;

        if (pd && xx_pd_is_stopped(pd)) goto fail;
        if (stream->count >= (size_t)XX_BIGAF_MAX_MEMBERS) {
            hit_member_limit = true;
            break;
        }
        if (!xx_bigaf_range_within(span, offset, XX_BIGAF_MEMBER_HEADER) || !xx_bigaf_read_at(self, self->base_address + offset, entry, sizeof(entry))) {
            goto partial;
        }
        if (!xx_bigaf_number(entry, 20U, &size) || !xx_bigaf_number(entry + 20U, 20U, &next) || !xx_bigaf_number(entry + 108U, 4U, &name_length)) {
            goto partial;
        }
        if ((name_length <= 0) || (name_length > XX_BIGAF_MAX_NAME)) goto partial;
        if (!xx_bigaf_range_within(span, offset + XX_BIGAF_MEMBER_HEADER, name_length)) {
            goto partial;
        }

        name_field = (uint8_t *)xx_mem_alloc((size_t)name_length);
        if (!name_field) goto fail;
        if (!xx_bigaf_read_at(self, self->base_address + offset + XX_BIGAF_MEMBER_HEADER, name_field, (size_t)name_length)) {
            xx_mem_free(name_field);
            goto fail;
        }
        usable = xx_bigaf_name_length(name_field, (size_t)name_length);
        if (usable == 0U) {
            xx_mem_free(name_field);
            goto partial;
        }
        name = (char *)xx_mem_alloc(usable + 1U);
        if (!name) {
            xx_mem_free(name_field);
            goto fail;
        }
        for (data_offset = 0; data_offset < (int64_t)usable; ++data_offset) {
            name[data_offset] = (char)name_field[data_offset];
        }
        name[usable] = '\0';
        xx_mem_free(name_field);

        /* The name is followed by a two-byte terminator and the payload then
         * starts on an even offset. */
        data_offset = offset + XX_BIGAF_MEMBER_HEADER + name_length + 2;
        if (data_offset & 1) ++data_offset;
        if (!xx_bigaf_range_within(span, data_offset, size)) {
            xx_str_free(name);
            goto partial;
        }
        {
            uint8_t terminator[2];
            int64_t terminator_offset = offset + XX_BIGAF_MEMBER_HEADER + name_length;
            bool odd_name = (terminator_offset & 1) != 0;
            if (terminator_offset & 1) ++terminator_offset;
            if (!xx_bigaf_read_at(self, self->base_address + terminator_offset, terminator, 2)) {
                xx_str_free(name);
                goto partial;
            }
            if (terminator[0] != '`' || terminator[1] != '\n') {
                /* AIX installp liblpp.a archives (IBM's own writer) leave the
                 * terminator after an ODD-length name as NULs or stray bytes,
                 * while the NUL pad byte and the even payload offset stay as
                 * usual (849 such files, every chain intact). Accept that one
                 * shape; the decimal fields and the forward-only chain still
                 * validate the member. */
                uint8_t pad = 0xFFU;
                if (!odd_name || !xx_bigaf_read_at(self, self->base_address + terminator_offset - 1, &pad, 1) || pad != 0U) {
                    xx_str_free(name);
                    goto partial;
                }
            }
        }

        xx_mem_zero(&member, sizeof(member));
        member.name = name;
        member.header_offset = self->base_address + offset;
        member.header_size = data_offset - offset;
        member.data_offset = self->base_address + data_offset;
        member.compressed_size = size;
        member.uncompressed_size = size;
        if (!xx_bigaf_add(stream, &member)) {
            xx_str_free(name);
            goto fail;
        }
        stream->archive_size = data_offset + size;

        if (offset == last) break;
        /* The chain has no length field, so nothing in the container itself
         * stops a next-offset that points backwards or at the member just
         * parsed: that is an endless walk, not an archive. Requiring the
         * chain to move strictly forward is what makes termination a property
         * of the parser rather than of the input. */
        if ((next != 0) && (next < data_offset + size || next <= offset)) goto partial;
        offset = next;
    }

    if (hit_member_limit) goto fail;
    if (stream->count == 0U || offset != last) goto partial;
    stream->complete = true;
    stream->archive_size = span;
    return stream;

partial:
    /* Publish only complete, bounded stored objects. A bad later link does
     * not invalidate those bytes; an invalid first member still proves no
     * archive at all. The incomplete-chain comment survives enumeration. */
    if (stream->count && !(pd && xx_pd_is_stopped(pd))) return stream;
fail:
    xx_bigaf_stream_free(stream);
    return NULL;
}

/* ---------------------------------------------------------- lifecycle --- */

void xx_bigaf_init(xx_bigaf *archive, xx_io_device *device, int64_t base_address)
XX_ARCHIVE_INIT_BODY(archive, device, base_address, XX_ENDIAN_LITTLE, XX_FILE_TYPE_BIGAF,
    "application/x-archive", "a", xx_bigaf, archive->format.destroy = xx_bigaf_vtable_destroy;)

xx_bigaf *xx_bigaf_create(xx_io_device *device, int64_t base_address)
{
    xx_bigaf *archive = (xx_bigaf *)xx_mem_alloc(sizeof(*archive));

    if (!archive) return NULL;
    xx_bigaf_init(archive, device, base_address);
    return archive;
}

void xx_bigaf_destroy(xx_bigaf *archive)
XX_ARCHIVE_DESTROY_BODY(archive)

void xx_bigaf_free(xx_bigaf *archive)
XX_ARCHIVE_FREE_BODY(archive, xx_bigaf_destroy)

static void xx_bigaf_vtable_destroy(Abstractformat *self)
{
    xx_bigaf_destroy((xx_bigaf *)self);
}

/* -------------------------------------------------------------- format -- */

bool xx_bigaf_check_is_valid(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_VALID_BODY(xx_bigaf_stream, xx_bigaf_parse, xx_bigaf_stream_free)
}

bool xx_bigaf_handle_base_info(Abstractformat *self, xx_pd_struct *pd)
{
    xx_bigaf *archive = (xx_bigaf *)self;
    xx_bigaf_stream *stream;

    if (!self || (pd && xx_pd_is_stopped(pd))) return false;

    self->base_info_handled = true;
    stream = xx_bigaf_parse(self, pd);
    if (!stream) {
        self->is_valid = false;
        self->format_size = 0;
        return false;
    }
    self->is_valid = true;
    self->format_size = stream->archive_size;
    self->number_of_archive_records = stream->count;
    archive->number_of_records = stream->count;
    archive->is_complete = stream->complete;
    xx_bigaf_stream_free(stream);
    return true;
}

int64_t xx_bigaf_get_format_size(Abstractformat *self, xx_pd_struct *pd)
{
    return xx_archive_size_cached(self, pd, 0, true);
}

uint64_t xx_bigaf_get_number_of_archive_records(Abstractformat *self, xx_pd_struct *pd)
{
    if (!self || (!self->base_info_handled && !xx_format_handle_base_info(self, pd))) {
        return 0U;
    }
    return self->is_valid ? ((xx_bigaf *)self)->number_of_records : 0U;
}

/* ------------------------------------------------------------- records -- */

static bool xx_bigaf_set_record(xx_archive_record *record, const xx_bigaf_member *member)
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

xx_archive_record_state *xx_bigaf_create_archive_records_reading(Abstractformat *self, const xx_list_s *options, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_CREATE_BODY(xx_bigaf_stream, xx_bigaf_parse, xx_bigaf_stream_free, xx_bigaf_set_record)
}

const xx_archive_record *xx_bigaf_get_current_archive_record(Abstractformat *self, xx_archive_record_state *state)
{
    xx_bigaf_stream *stream;
    if (!self || !state || state->format != self || !state->has_record) return NULL;
    stream = (xx_bigaf_stream *)state->internal_state;
    if (stream && !stream->complete &&
        !xx_archive_record_set_meta_str(&state->current_record, XX_META_ID_COMMENT, "Incomplete BIGAF member chain; only complete bounded members are available"))
        return NULL;
    return &state->current_record;
}

bool xx_bigaf_archive_record_move_to_next(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_NEXT_BODY(xx_bigaf_stream, xx_bigaf_set_record)
}

XX_ARCHIVE_DEFINE_DECODED_UNPACK_ADAPTERS(xx_bigaf_unpack_current_archive_record_b14, xx_bigaf_stream, xx_bigaf_member, xx_bigaf_decode, xx_bigaf_path_safe)
bool xx_bigaf_unpack_current_archive_record(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    return xx_archive_unpack_decoded_legacy(self, state, &xx_bigaf_unpack_current_archive_record_b14_ops, pd);
}

void xx_bigaf_free_archive_records_reading(Abstractformat *self, xx_archive_record_state *state)
{
    (void)self;
    xx_archive_record_state_free(state);
}
