#include "../../xx_archive_reader_common.h"
#include "../../xx_archive_unpack_helpers.h"
#include "../../xx_archive_reader_templates.h"
#include "../../xx_archive_record_helpers.h"
#include "../../xx_archive_name_policy.h"
#include "../../xx_format_io_helpers.h"
/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * AIX small ("classic") archives, magic "<aiaff>\n".
 *
 * This is the 32-bit sibling of the AIX big archive already handled by
 * src/formats/archive/bigaf/xx_bigaf.c: identical structure, 12-character numeric
 * fields instead of 20-character ones. It is deliberately NOT a dialect of
 * the Unix `ar` reader -- that one accepts only "!<arch>\n" / "!<thin>\n" and
 * the 60-byte ar_hdr, none of which appears here.
 *
 * Numeric fields use decimal ASCII except ar_mode (octal), blank padded.
 * An all-blank field
 * is a legitimate zero -- there is not a single binary integer in the
 * container.
 *
 * File header, 68 bytes at offset 0:
 *
 *   0x00 (0)    magic "<aiaff>\n"
 *   0x08 (8)    fl_memoff   offset of the member table, 12 bytes decimal
 *   0x14 (20)   fl_gstoff   offset of the global symbol table
 *   0x20 (32)   fl_fstmoff  offset of the FIRST archive member
 *   0x2C (44)   fl_lstmoff  offset of the LAST archive member
 *   0x38 (56)   fl_freeoff  offset of the first member on the free list
 *
 * Member header, 88 fixed bytes, at the offset the chain points to:
 *
 *   0x00 (0)    ar_size     payload size, 12 bytes decimal
 *   0x0C (12)   ar_nxtmem   offset of the NEXT member header
 *   0x18 (24)   ar_prvmem   offset of the previous member header
 *   0x24 (36)   ar_date     mtime, seconds since the epoch
 *   0x30 (48)   ar_uid
 *   0x3C (60)   ar_gid
 *   0x48 (72)   ar_mode     file type/permissions, octal ASCII
 *   0x54 (84)   ar_namlen   name length, 4 bytes decimal
 *   0x58 (88)   the name itself, ar_namlen bytes
 *
 * The name is padded to an even length and then followed by the two-byte
 * terminator "`\n", so the payload begins at
 *
 *   header + 88 + ar_namlen + (ar_namlen & 1) + 2
 *
 * That arithmetic was checked against every member of every sample in the
 * corpus: the two bytes immediately preceding the computed payload offset are
 * 0x60 0x0A in all of them, so the parser insists on that pair rather than
 * trusting the formula blindly.
 *
 * The directory is a linked list rather than a table: there is no member
 * count anywhere. The walk starts at fl_fstmoff -- never at a hardcoded
 * offset, because the first member sits at 68, 70, 72, 92, 96 or 160
 * depending on what the writer put in front of it -- and ends when the chain
 * reaches fl_lstmoff, or when a next-offset of zero says the chain is over.
 *
 * Past fl_lstmoff the chain keeps running through the member table and the
 * global symbol table. Those are container metadata, not members: they carry
 * ar_namlen == 0 and are skipped. The free list (fl_freeoff) is never walked
 * at all. Members are always stored, never compressed.
 */

#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/formats/archive/aiaff/xx_aiaff.h"
#include "../../common/xx_format_options.h"

#include "xxfclib/algo/store/xx_store.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/strings/xx_string.h"

/* Self-healing shim: the file compiles before the enum value exists. */
#ifdef AIAFF
#define XX_AIAFF_FILE_TYPE XX_FILE_TYPE_AIAFF
#else
#define XX_AIAFF_FILE_TYPE XX_FILE_TYPE_UNKNOWN
#endif

typedef struct xx_aiaff_member_s {
    char *name;
    int64_t header_offset;
    int64_t header_size;
    int64_t data_offset;
    int64_t compressed_size;
    int64_t uncompressed_size;
    uint32_t method;
    uint64_t timestamp;
    bool is_folder;
} xx_aiaff_member;

typedef struct xx_aiaff_stream_s {
    xx_aiaff_member *items;
    size_t count;
    size_t index;
    int64_t archive_size;
} xx_aiaff_stream;

static void xx_aiaff_vtable_destroy(Abstractformat *self);

/* ------------------------------------------------------------- helpers -- */

static bool xx_aiaff_read_at(Abstractformat *self, int64_t offset, uint8_t *buffer, size_t size)
{
    return xx_format_read_exact_abs(self ? self->device : NULL, offset, buffer, size, SIZE_MAX);
}

static bool xx_aiaff_range_within(int64_t total, int64_t offset, int64_t size)
{
    return offset >= 0 && size >= 0 && offset <= total && size <= total - offset;
}

/* Refuse anything that would escape the extraction directory. */
static bool xx_aiaff_path_safe(const char *name)
{
    return xx_archive_name_policy_ok(name, XX_NAME_LEGACY_SLASH_PARENT);
}

static void xx_aiaff_stream_free(void *pointer)
{
    XX_ARCHIVE_STREAM_FREE_BODY(xx_aiaff_stream)
}

/* Append a member, taking ownership of its name. */
static bool xx_aiaff_add(xx_aiaff_stream *stream, const xx_aiaff_member *member)
{
    xx_aiaff_member *grown = (xx_aiaff_member *)xx_mem_realloc(stream->items, sizeof(*grown) * (stream->count + 1U));

    if (!grown) return false;
    stream->items = grown;
    stream->items[stream->count++] = *member;
    return true;
}

/* Every member is stored verbatim, so extraction is a bounded copy. */
static bool xx_aiaff_decode(Abstractformat *self, const xx_aiaff_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd)
{
    uint8_t *buffer;

    *out = NULL;
    *out_size = 0U;
    if (member->compressed_size < 0 || (uint64_t)member->compressed_size > (uint64_t)SIZE_MAX) {
        return false;
    }
    buffer = (uint8_t *)xx_mem_alloc(member->compressed_size != 0 ? (size_t)member->compressed_size : 1U);
    if (!buffer) return false;
    if (member->compressed_size != 0 && ((pd && xx_pd_is_stopped(pd)) || !xx_aiaff_read_at(self, member->data_offset, buffer, (size_t)member->compressed_size))) {
        xx_mem_free(buffer);
        return false;
    }
    *out = buffer;
    *out_size = (size_t)member->compressed_size;
    return true;
}

#define XX_AIAFF_HEADER_SIZE 68
#define XX_AIAFF_MEMBER_HEADER 88
#define XX_AIAFF_NUMBER_FIELD 12
#define XX_AIAFF_MAX_MEMBERS 200000
#define XX_AIAFF_MAX_NAME 4096
/* The chain is a linked list with no length field, so a malformed file could
 * otherwise keep the walk going forever even with a strictly increasing
 * next-offset; this caps the number of header reads regardless. */
#define XX_AIAFF_MAX_STEPS (XX_AIAFF_MAX_MEMBERS * 2)

/* Every numeric field is decimal ASCII, blank padded; an all-blank field is a
 * legitimate zero. No sign is accepted: a negative size or offset is never
 * legitimate here, and accepting one would only push the rejection further
 * down into the range checks. */
static bool xx_aiaff_number(const uint8_t *data, size_t size, int64_t *value)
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
        /* A 12-character field cannot overflow int64_t, but the guard costs
         * nothing and keeps the routine safe if the width ever changes. */
        if (result > (int64_t)922337203685477580) return false;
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
static size_t xx_aiaff_name_length(const uint8_t *data, size_t size)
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

static xx_aiaff_stream *xx_aiaff_parse(Abstractformat *self, xx_pd_struct *pd)
{
    xx_aiaff_stream *stream;
    uint8_t header[XX_AIAFF_HEADER_SIZE];
    uint8_t entry[XX_AIAFF_MEMBER_HEADER];
    int64_t total;
    int64_t span;
    int64_t first;
    int64_t last;
    int64_t offset;
    size_t steps = 0U;
    int64_t cycle_anchor;
    size_t cycle_power = 1U, cycle_length = 0U;

    if (!self || !self->device || self->base_address < 0) return NULL;
    total = xx_io_total_size(self->device);
    if (total < self->base_address) return NULL;
    span = total - self->base_address;
    if (span < XX_AIAFF_HEADER_SIZE) return NULL;
    if (!xx_aiaff_read_at(self, self->base_address, header, sizeof(header)) || header[0] != '<' || header[1] != 'a' || header[2] != 'i' || header[3] != 'a' ||
        header[4] != 'f' || header[5] != 'f' || header[6] != '>' || header[7] != '\n') {
        return NULL;
    }
    /* The magic alone is weak identification -- it is printable text that can
     * occur in a document. What actually separates an AIX archive from a file
     * that merely contains the string is that these two 12-byte fields must
     * be decimal ASCII and must name a first member that lies inside the
     * file; loosening either turns the walk below into a scan of arbitrary
     * bytes. */
    if (!xx_aiaff_number(header + 32, XX_AIAFF_NUMBER_FIELD, &first)) {
        return NULL;
    }
    if (!xx_aiaff_number(header + 44, XX_AIAFF_NUMBER_FIELD, &last)) {
        return NULL;
    }
    if ((first < XX_AIAFF_HEADER_SIZE) || (first >= span)) return NULL;
    if ((last < 0) || (last >= span)) return NULL;

    stream = (xx_aiaff_stream *)xx_mem_alloc(sizeof(*stream));
    if (!stream) return NULL;
    xx_mem_zero(stream, sizeof(*stream));

    offset = first;
    cycle_anchor = first;
    while (offset > 0) {
        xx_aiaff_member member;
        uint8_t *name_field = NULL;
        uint8_t terminator[2];
        char *name;
        int64_t size;
        int64_t next;
        int64_t date;
        int64_t name_length;
        int64_t data_offset;
        int64_t name_end;
        int64_t name_suffix;
        int64_t index;
        size_t usable;

        if (pd && xx_pd_is_stopped(pd)) goto fail;
        if (++steps > (size_t)XX_AIAFF_MAX_STEPS) goto fail;
        if (stream->count >= (size_t)XX_AIAFF_MAX_MEMBERS) goto fail;
        if (!xx_aiaff_range_within(span, offset, XX_AIAFF_MEMBER_HEADER) || !xx_aiaff_read_at(self, self->base_address + offset, entry, sizeof(entry))) {
            goto fail;
        }
        if (!xx_aiaff_number(entry, XX_AIAFF_NUMBER_FIELD, &size) || !xx_aiaff_number(entry + 12U, XX_AIAFF_NUMBER_FIELD, &next) ||
            !xx_aiaff_number(entry + 36U, XX_AIAFF_NUMBER_FIELD, &date) || !xx_aiaff_number(entry + 84U, 4U, &name_length)) {
            goto fail;
        }
        if ((name_length < 0) || (name_length > XX_AIAFF_MAX_NAME)) goto fail;
        if (!xx_aiaff_range_within(span, offset + XX_AIAFF_MEMBER_HEADER, name_length)) {
            goto fail;
        }

        /* Payload starts after the name, which is padded to an even length,
         * and after the two-byte terminator. */
        name_end = offset + XX_AIAFF_MEMBER_HEADER + name_length;
        name_suffix = (name_length & 1) + 2;
        if (name_suffix > span - name_end) goto fail;
        data_offset = name_end + name_suffix;
        if (!xx_aiaff_range_within(span, data_offset, size)) goto fail;
        if (!xx_aiaff_read_at(self, self->base_address + data_offset - 2, terminator, sizeof(terminator)) || terminator[0] != 0x60U || terminator[1] != 0x0AU) {
            goto fail;
        }

        /* The member table and the global symbol table sit on the same chain
         * but carry no name: they are container metadata, not members. */
        if (name_length == 0) goto advance;

        name_field = (uint8_t *)xx_mem_alloc((size_t)name_length);
        if (!name_field) goto fail;
        if (!xx_aiaff_read_at(self, self->base_address + offset + XX_AIAFF_MEMBER_HEADER, name_field, (size_t)name_length)) {
            xx_mem_free(name_field);
            goto fail;
        }
        usable = xx_aiaff_name_length(name_field, (size_t)name_length);
        if (usable == 0U) {
            xx_mem_free(name_field);
            goto fail;
        }
        name = (char *)xx_mem_alloc(usable + 1U);
        if (!name) {
            xx_mem_free(name_field);
            goto fail;
        }
        for (index = 0; index < (int64_t)usable; ++index) {
            name[index] = (char)name_field[index];
        }
        name[usable] = '\0';
        xx_mem_free(name_field);

        xx_mem_zero(&member, sizeof(member));
        member.name = name;
        member.header_offset = self->base_address + offset;
        member.header_size = data_offset - offset;
        member.data_offset = self->base_address + data_offset;
        member.compressed_size = size;
        member.uncompressed_size = size;
        member.timestamp = (uint64_t)date;
        if (!xx_aiaff_add(stream, &member)) {
            xx_str_free(name);
            goto fail;
        }

    advance:
        /* The file header names the last member; everything the chain reaches
         * after it is metadata or free space. */
        if ((last > 0) && (offset == last)) break;
        if (next == 0) break;
        /* IBM Small ar is a linked list: physical offsets need not increase.
         * Brent's cycle check bounds repeated links with constant memory. The
         * existing work/member limits reject incomplete traversals above budget. */
        ++cycle_length;
        if (next == cycle_anchor) goto fail;
        if (cycle_length == cycle_power) {
            cycle_anchor = next;
            cycle_length = 0U;
            if (cycle_power <= (size_t)XX_AIAFF_MAX_STEPS / 2U) cycle_power *= 2U;
        }
        offset = next;
    }

    if (stream->count == 0U) goto fail;
    stream->archive_size = span;
    return stream;

fail:
    xx_aiaff_stream_free(stream);
    return NULL;
}

/* ---------------------------------------------------------- lifecycle --- */

void xx_aiaff_init(xx_aiaff *archive, xx_io_device *device, int64_t base_address)
XX_ARCHIVE_INIT_BODY(archive, device, base_address, XX_ENDIAN_LITTLE, XX_AIAFF_FILE_TYPE,
    "application/x-archive", "a", xx_aiaff, archive->format.destroy = xx_aiaff_vtable_destroy;)

xx_aiaff *xx_aiaff_create(xx_io_device *device, int64_t base_address)
{
    xx_aiaff *archive = (xx_aiaff *)xx_mem_alloc(sizeof(*archive));

    if (!archive) return NULL;
    xx_aiaff_init(archive, device, base_address);
    return archive;
}

void xx_aiaff_destroy(xx_aiaff *archive)
XX_ARCHIVE_DESTROY_BODY(archive)

void xx_aiaff_free(xx_aiaff *archive)
XX_ARCHIVE_FREE_BODY(archive, xx_aiaff_destroy)

static void xx_aiaff_vtable_destroy(Abstractformat *self)
{
    xx_aiaff_destroy((xx_aiaff *)self);
}

/* -------------------------------------------------------------- format -- */

bool xx_aiaff_check_is_valid(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_VALID_BODY(xx_aiaff_stream, xx_aiaff_parse, xx_aiaff_stream_free)
}

bool xx_aiaff_handle_base_info(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_HANDLE_BASE_BODY(xx_aiaff, xx_aiaff_stream, xx_aiaff_parse, xx_aiaff_stream_free)
}

int64_t xx_aiaff_get_format_size(Abstractformat *self, xx_pd_struct *pd)
{
    return xx_archive_size_cached(self, pd, 0, true);
}

uint64_t xx_aiaff_get_number_of_archive_records(Abstractformat *self, xx_pd_struct *pd)
{
    if (!self || (!self->base_info_handled && !xx_format_handle_base_info(self, pd))) {
        return 0U;
    }
    return self->is_valid ? ((xx_aiaff *)self)->number_of_records : 0U;
}

/* ------------------------------------------------------------- records -- */

static bool xx_aiaff_set_record(xx_archive_record *record, const xx_aiaff_member *member)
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

xx_archive_record_state *xx_aiaff_create_archive_records_reading(Abstractformat *self, const xx_list_s *options, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_CREATE_BODY(xx_aiaff_stream, xx_aiaff_parse, xx_aiaff_stream_free, xx_aiaff_set_record)
}

const xx_archive_record *xx_aiaff_get_current_archive_record(Abstractformat *self, xx_archive_record_state *state)
{
    return self && state && state->format == self && state->has_record ? &state->current_record : NULL;
}

bool xx_aiaff_archive_record_move_to_next(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_NEXT_BODY(xx_aiaff_stream, xx_aiaff_set_record)
}

XX_ARCHIVE_DEFINE_DECODED_UNPACK_ADAPTERS(xx_aiaff_unpack_current_archive_record_b14, xx_aiaff_stream, xx_aiaff_member, xx_aiaff_decode, xx_aiaff_path_safe)
bool xx_aiaff_unpack_current_archive_record(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    return xx_archive_unpack_decoded_legacy(self, state, &xx_aiaff_unpack_current_archive_record_b14_ops, pd);
}

void xx_aiaff_free_archive_records_reading(Abstractformat *self, xx_archive_record_state *state)
{
    (void)self;
    xx_archive_record_state_free(state);
}
