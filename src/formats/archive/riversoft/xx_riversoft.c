#include "../../xx_archive_reader_common.h"
#include "../../xx_archive_unpack_helpers.h"
#include "../../xx_archive_reader_templates.h"
#include "../../xx_archive_record_helpers.h"
#include "../../xx_archive_name_policy.h"
#include "../../xx_format_io_helpers.h"
/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * RiverSoft Data Library (.rdl) archives.
 *
 * Three parts, in file order: header, payloads, directory. The directory is
 * at the END of the file and its size is implied by the header count, so the
 * file has no room for trailing slack -- that is what makes the layout
 * self-checking.
 *
 * Header, 0x20 bytes at offset 0:
 *   +0x00  "RiverSoft Data Library\x1a"   23 bytes, no terminator
 *   +0x17  u8     major version, 1 in every known archive
 *   +0x18  u8     unused
 *   +0x19  u8     minor version, 1 in every known archive
 *   +0x1a  u16le  number of directory records, at least 1
 *   +0x1c  u32le  total uncompressed size of all members
 *
 * Directory record, 0x15 bytes; the directory begins at
 * file_size - count * 0x15 and runs to end of file:
 *   +0x00  u8     name length, 1..12
 *   +0x01  12 bytes name, padding after the length is ignored
 *                  (a Turbo Pascal ShortString[12] field, 13 bytes total)
 *   +0x0d  u32le  payload offset, absolute in the file
 *   +0x11  u16le  compressed size
 *   +0x13  u16le  uncompressed size
 *
 * There is no method field. A member with both sizes zero is empty and is
 * reported as stored; every other member is a PKWARE DCL ("implode") stream.
 * Both sizes are u16, so no single member exceeds 64 KiB - 1.
 */

#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/formats/archive/riversoft/xx_riversoft.h"
#include "../../common/xx_format_options.h"

#include "xxfclib/algo/store/xx_store.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/strings/xx_string.h"
#include "xxfclib/algo/dcl/xx_dcl.h"

#include <stdio.h>
#include "xxfclib/data/xx_data.h"

#define XX_RIVERSOFT_COPY_CHUNK (64 * 1024)

typedef struct xx_riversoft_member_s {
    char *name;
    int64_t header_offset;
    int64_t header_size;
    int64_t data_offset;
    int64_t compressed_size;
    int64_t uncompressed_size;
    uint32_t method;
    uint64_t timestamp;
    bool is_folder;
} xx_riversoft_member;

typedef struct xx_riversoft_stream_s {
    xx_riversoft_member *items;
    size_t count;
    size_t index;
    int64_t archive_size;
} xx_riversoft_stream;

static void xx_riversoft_vtable_destroy(Abstractformat *self);

/* ------------------------------------------------------------- helpers -- */

static bool xx_riversoft_read_at(Abstractformat *self, int64_t offset, uint8_t *buffer, size_t size)
{
    return xx_format_read_exact_abs(self ? self->device : NULL, offset, buffer, size, SIZE_MAX);
}

static bool xx_riversoft_range_within(int64_t total, int64_t offset, int64_t size)
{
    return offset >= 0 && size >= 0 && offset <= total && size <= total - offset;
}

/* Refuse anything that would escape the extraction directory. */
static bool xx_riversoft_path_safe(const char *name)
{
    return xx_archive_name_policy_ok(name, XX_NAME_LEGACY_SLASH_PARENT);
}

static void xx_riversoft_stream_free(void *pointer)
{
    XX_ARCHIVE_STREAM_FREE_BODY(xx_riversoft_stream)
}

/* Append a member, taking ownership of @p name. */
static bool xx_riversoft_add(xx_riversoft_stream *stream, const xx_riversoft_member *member)
{
    xx_riversoft_member *grown = (xx_riversoft_member *)xx_mem_realloc(stream->items, sizeof(*grown) * (stream->count + 1U));

    if (!grown) return false;
    stream->items = grown;
    stream->items[stream->count++] = *member;
    return true;
}

#define XX_RIVERSOFT_HEADER_SIZE 0x20
#define XX_RIVERSOFT_MAGIC_SIZE 23
#define XX_RIVERSOFT_COUNT_OFFSET 0x1a
#define XX_RIVERSOFT_ENTRY_SIZE 0x15
#define XX_RIVERSOFT_NAME_FIELD 13
#define XX_RIVERSOFT_MAX_NAME 12
#define XX_RIVERSOFT_OFFSET_FIELD 0x0d
#define XX_RIVERSOFT_MAX_MEMBERS 0x10000
#define XX_RIVERSOFT_METHOD_STORE 0U
#define XX_RIVERSOFT_METHOD_DCL 1U
#define XX_RIVERSOFT_MAX_DECODED (256 * 1024 * 1024)

/* Forward declarations: the parse and the decode
 * call into each other's helpers. */
static bool xx_riversoft_name_valid(const char *name, int32_t size);
static xx_riversoft_stream *xx_riversoft_parse(Abstractformat *self, xx_pd_struct *pd);
static bool xx_riversoft_decode(Abstractformat *self, const xx_riversoft_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd);

/* Turbo Pascal ShortString[12]: one length byte plus a fixed 12-byte body. */
/* The record count is a u16, so it cannot exceed this; the cap keeps a later
 * widening of the field from becoming an unbounded walk. */

/* Names are DOS 8.3 names written by a Pascal program: printable ASCII with
 * the characters DOS itself forbids in a filename excluded. Nothing in the
 * format permits a byte outside 0x20..0x7e, and no member name carries a
 * path separator, so a name is always a single flat component. */
static bool xx_riversoft_name_valid(const char *name, int32_t size)
{
    int32_t index;

    for (index = 0; index < size; ++index) {
        uint8_t value = (uint8_t)name[index];
        if (value < 0x20U || value > 0x7eU) return false;
        if (value == (uint8_t)'"' || value == (uint8_t)'*' || value == (uint8_t)'<' || value == (uint8_t)'>' || value == (uint8_t)'?' || value == (uint8_t)'|' ||
            value == (uint8_t)':' || value == (uint8_t)'/' || value == (uint8_t)'\\') {
            return false;
        }
    }
    return true;
}

static xx_riversoft_stream *xx_riversoft_parse(Abstractformat *self, xx_pd_struct *pd)
{
    uint8_t header[XX_RIVERSOFT_HEADER_SIZE];
    xx_riversoft_stream *stream = NULL;
    char *name = NULL;
    int64_t total;
    int64_t span;
    int64_t directory_offset;
    int64_t directory_size;
    int32_t count;
    int32_t index;

    if (!self || !self->device || self->base_address < 0) return NULL;
    total = xx_io_total_size(self->device);
    if (total < self->base_address) return NULL;
    span = total - self->base_address;
    if (span < (int64_t)(XX_RIVERSOFT_HEADER_SIZE + XX_RIVERSOFT_ENTRY_SIZE)) {
        return NULL;
    }
    if (!xx_riversoft_read_at(self, self->base_address, header, sizeof(header))) {
        return NULL;
    }

    /* The 22-character title plus the 0x1a terminator. This is the whole of
     * the format's signature -- there is no checksum and no second constant
     * field -- so shortening the comparison, or dropping the 0x1a because it
     * looks like padding, is what would let arbitrary text files through. */
    if (xx_rt_memcmp(header, "RiverSoft Data Library\x1a", XX_RIVERSOFT_MAGIC_SIZE) != 0) {
        return NULL;
    }
    /* Version bytes live at +0x17 and +0x19 and are 1.1 in every archive
     * seen; they are deliberately not enforced, as a 1.2 library would still
     * have this layout. */

    count = (int32_t)xx_data_get_u16(header + XX_RIVERSOFT_COUNT_OFFSET, 2, 0, false);
    /* An empty library is rejected: with no records the 23-byte magic would
     * be the only thing checked, and nothing structural could be. */
    if (count <= 0 || count > XX_RIVERSOFT_MAX_MEMBERS) return NULL;

    directory_size = (int64_t)count * XX_RIVERSOFT_ENTRY_SIZE;
    /* The directory is anchored to EOF, not pointed at by the header, so the
     * count and the file length have to agree exactly. Together with the
     * per-record checks below this is the format's real structural defence:
     * a file whose size is not header + payloads + count*0x15 cannot parse. */
    directory_offset = span - directory_size;
    if (directory_offset < XX_RIVERSOFT_HEADER_SIZE) return NULL;

    stream = (xx_riversoft_stream *)xx_mem_alloc(sizeof(*stream));
    if (!stream) return NULL;
    xx_mem_zero(stream, sizeof(*stream));

    for (index = 0; index < count; ++index) {
        uint8_t record[XX_RIVERSOFT_ENTRY_SIZE];
        xx_riversoft_member member;
        int64_t record_offset;
        int64_t data_offset;
        int64_t compressed_size;
        int64_t uncompressed_size;
        int32_t name_size;

        if (pd && xx_pd_is_stopped(pd)) goto fail;
        record_offset = directory_offset + (int64_t)index * XX_RIVERSOFT_ENTRY_SIZE;
        if (!xx_riversoft_range_within(span, record_offset, XX_RIVERSOFT_ENTRY_SIZE)) {
            goto fail;
        }
        if (!xx_riversoft_read_at(self, self->base_address + record_offset, record, sizeof(record))) {
            goto fail;
        }

        /* The length byte is the sole authority over the 13-byte name field;
         * the bytes after it are stale padding and must not be looked at. */
        name_size = (int32_t)record[0];
        if (name_size < 1 || name_size > XX_RIVERSOFT_MAX_NAME) goto fail;

        data_offset = (int64_t)xx_data_get_u32(record + XX_RIVERSOFT_OFFSET_FIELD, 4, 0, false);
        compressed_size = (int64_t)xx_data_get_u16(record + XX_RIVERSOFT_OFFSET_FIELD + 4, 2, 0, false);
        uncompressed_size = (int64_t)xx_data_get_u16(record + XX_RIVERSOFT_OFFSET_FIELD + 6, 2, 0, false);

        /* Payloads live strictly between the header and the directory: they
         * may not overlap either. Checking against directory_offset rather
         * than the span is what keeps a member from being read out of the
         * directory it was described by. */
        if (data_offset < XX_RIVERSOFT_HEADER_SIZE || data_offset > directory_offset || compressed_size > directory_offset - data_offset) {
            goto fail;
        }
        if (!xx_riversoft_range_within(span, data_offset, compressed_size)) {
            goto fail;
        }
        /* No compressed bytes cannot yield a non-empty member; the reverse
         * (a few bytes that decode to nothing) is a legal DCL stream. */
        if (compressed_size == 0 && uncompressed_size != 0) goto fail;

        name = (char *)xx_mem_alloc((size_t)name_size + 1U);
        if (!name) goto fail;
        xx_rt_memcpy(name, record + 1, (size_t)name_size);
        name[name_size] = '\0';
        if (!xx_riversoft_name_valid(name, name_size)) goto fail;

        xx_mem_zero(&member, sizeof(member));
        member.name = name;
        member.header_offset = self->base_address + record_offset;
        member.header_size = XX_RIVERSOFT_ENTRY_SIZE;
        member.data_offset = self->base_address + data_offset;
        member.compressed_size = compressed_size;
        member.uncompressed_size = uncompressed_size;
        /* No method field exists. An entry with both sizes zero is an empty
         * member and needs no decoder; everything else is a DCL stream. */
        member.method = (compressed_size == 0 && uncompressed_size == 0) ? XX_RIVERSOFT_METHOD_STORE : XX_RIVERSOFT_METHOD_DCL;
        member.timestamp = 0U; /* the format records no timestamps */
        member.is_folder = false;

        if (!xx_riversoft_add(stream, &member)) goto fail;
        name = NULL; /* owned by the stream now */
    }

    if (pd && xx_pd_is_stopped(pd)) goto fail;
    /* The directory ends at EOF by construction, so the archive is the whole
     * span; there is no overlay to leave behind. */
    stream->archive_size = span;
    return stream;

fail:
    xx_str_free(name);
    xx_riversoft_stream_free(stream);
    return NULL;
}

/* The container has no method field: these two values are this reader's own,
 * derived in parse from the stored sizes, and the switch below is the only
 * place that derivation is acted on. */
/* Both size fields are u16, so a well-formed member can never approach this;
 * the cap exists so a future widening of the fields cannot turn an
 * attacker-chosen length into an unbounded allocation. */

static bool xx_riversoft_decode(Abstractformat *self, const xx_riversoft_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd)
{
    uint8_t *packed = NULL;
    uint8_t *plain = NULL;
    size_t written = 0U;

    *out = NULL;
    *out_size = 0U;
    if (!self || !member || (pd && xx_pd_is_stopped(pd))) return false;
    if (member->uncompressed_size < 0 || member->uncompressed_size > XX_RIVERSOFT_MAX_DECODED || member->compressed_size < 0) {
        return false;
    }

    if (member->method == XX_RIVERSOFT_METHOD_STORE) {
        /* Stored here means genuinely empty -- parse only assigns this method
         * when both sizes are zero -- so there is nothing to read. */
        if (member->uncompressed_size != 0 || member->compressed_size != 0) {
            return false;
        }
        plain = (uint8_t *)xx_mem_alloc(1U);
        if (!plain) return false;
        *out = plain;
        *out_size = 0U;
        return true;
    }
    if (member->method != XX_RIVERSOFT_METHOD_DCL) {
        /* An unrecognised method must fail rather than fall through to a
         * verbatim copy: a DCL stream copied out raw looks like plausible
         * data to every caller. */
        return false;
    }
    if (member->compressed_size == 0) return false;

    packed = (uint8_t *)xx_mem_alloc((size_t)member->compressed_size);
    if (!packed) return false;
    if (!xx_riversoft_read_at(self, member->data_offset, packed, (size_t)member->compressed_size)) {
        xx_mem_free(packed);
        return false;
    }
    if (pd && xx_pd_is_stopped(pd)) {
        xx_mem_free(packed);
        return false;
    }

    plain = (uint8_t *)xx_mem_alloc(member->uncompressed_size != 0 ? (size_t)member->uncompressed_size : 1U);
    if (!plain) {
        xx_mem_free(packed);
        return false;
    }
    if (!xx_dcl_decode_memory(packed, (size_t)member->compressed_size, plain, (size_t)member->uncompressed_size, &written)) {
        xx_mem_free(packed);
        xx_mem_free(plain);
        return false;
    }
    xx_mem_free(packed);
    /* A short decode is a failure, not a partial success: the directory size
     * is the only record of how long the member is, so a caller handed fewer
     * bytes has no way to notice. */
    if (written != (size_t)member->uncompressed_size) {
        xx_mem_free(plain);
        return false;
    }
    *out = plain;
    *out_size = written;
    return true;
}

/* ---------------------------------------------------------- lifecycle --- */

void xx_riversoft_init(xx_riversoft *archive, xx_io_device *device, int64_t base_address)
XX_ARCHIVE_INIT_BODY(archive, device, base_address, XX_ENDIAN_LITTLE, XX_FILE_TYPE_RIVERSOFT,
    "application/x-riversoft-rdl", "rdl", xx_riversoft, archive->format.destroy = xx_riversoft_vtable_destroy;)

xx_riversoft *xx_riversoft_create(xx_io_device *device, int64_t base_address)
{
    xx_riversoft *archive = (xx_riversoft *)xx_mem_alloc(sizeof(*archive));

    if (!archive) return NULL;
    xx_riversoft_init(archive, device, base_address);
    return archive;
}

void xx_riversoft_destroy(xx_riversoft *archive)
XX_ARCHIVE_DESTROY_BODY(archive)

void xx_riversoft_free(xx_riversoft *archive)
XX_ARCHIVE_FREE_BODY(archive, xx_riversoft_destroy)

static void xx_riversoft_vtable_destroy(Abstractformat *self)
{
    xx_riversoft_destroy((xx_riversoft *)self);
}

/* -------------------------------------------------------------- format -- */

bool xx_riversoft_check_is_valid(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_VALID_BODY(xx_riversoft_stream, xx_riversoft_parse, xx_riversoft_stream_free)
}

bool xx_riversoft_handle_base_info(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_HANDLE_BASE_BODY(xx_riversoft, xx_riversoft_stream, xx_riversoft_parse, xx_riversoft_stream_free)
}

int64_t xx_riversoft_get_format_size(Abstractformat *self, xx_pd_struct *pd)
{
    return xx_archive_size_cached(self, pd, 0, true);
}

uint64_t xx_riversoft_get_number_of_archive_records(Abstractformat *self, xx_pd_struct *pd)
{
    if (!self || (!self->base_info_handled && !xx_format_handle_base_info(self, pd))) {
        return 0U;
    }
    return self->is_valid ? ((xx_riversoft *)self)->number_of_records : 0U;
}

/* ------------------------------------------------------------- records -- */

static bool xx_riversoft_set_record(xx_archive_record *record, const xx_riversoft_member *member)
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

xx_archive_record_state *xx_riversoft_create_archive_records_reading(Abstractformat *self, const xx_list_s *options, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_CREATE_BODY(xx_riversoft_stream, xx_riversoft_parse, xx_riversoft_stream_free, xx_riversoft_set_record)
}

const xx_archive_record *xx_riversoft_get_current_archive_record(Abstractformat *self, xx_archive_record_state *state)
{
    return self && state && state->format == self && state->has_record ? &state->current_record : NULL;
}

bool xx_riversoft_archive_record_move_to_next(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_NEXT_BODY(xx_riversoft_stream, xx_riversoft_set_record)
}

XX_ARCHIVE_DEFINE_DECODED_UNPACK_ADAPTERS(xx_riversoft_unpack_current_archive_record_b14, xx_riversoft_stream, xx_riversoft_member, xx_riversoft_decode, xx_riversoft_path_safe)
bool xx_riversoft_unpack_current_archive_record(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    return xx_archive_unpack_decoded_legacy(self, state, &xx_riversoft_unpack_current_archive_record_b14_ops, pd);
}

void xx_riversoft_free_archive_records_reading(Abstractformat *self, xx_archive_record_state *state)
{
    (void)self;
    xx_archive_record_state_free(state);
}
