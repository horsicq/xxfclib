#include "../../xx_archive_reader_common.h"
#include "../../xx_archive_unpack_helpers.h"
#include "../../xx_archive_reader_templates.h"
#include "../../xx_archive_record_helpers.h"
#include "../../xx_archive_name_policy.h"
#include "../../xx_format_io_helpers.h"
/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * FrontPage theme packages (.elm).
 *
 * Everything in front of the payload is text, one item per line, LF only:
 *
 *   line 0        dotted-decimal generator version, e.g. "3.0.2.1330"
 *   line 1        member count, decimal, no leading zero
 *   lines 2..n+1  one directory entry per member: "<name>,<size>"
 *
 * The payload follows immediately after the last directory line, members in
 * directory order:
 *
 *   "<==MS-Theme==>"   14 bytes, a PREFIX of every member
 *   <size> bytes       the member itself, stored verbatim
 *
 * The marker is a prefix rather than a separator, so the zero-length member
 * every theme carries puts two markers back to back. Nothing terminates the
 * chain: it is accepted only when the last member ends exactly on EOF, and
 * that -- together with a marker in front of every single member -- is what
 * keeps a text file that happens to open with a version line and a number
 * from parsing as a theme. There is no binary magic at offset 0 to lean on.
 *
 * The size in the directory is the only place a member's length is recorded,
 * so the payload offsets cannot be read; they are accumulated by walking the
 * chain, which is why the directory is parsed in full before any payload is
 * touched.
 */

#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/global/xx_global.h"
#include "xxfclib/formats/document/frontpagetheme/xx_frontpagetheme.h"
#include "../../common/xx_format_options.h"

#include "xxfclib/algo/store/xx_store.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/strings/xx_string.h"

#include <stdio.h>

#define XX_FRONTPAGETHEME_COPY_CHUNK (64 * 1024)

typedef struct xx_frontpagetheme_member_s {
    char *name;
    int64_t header_offset;
    int64_t header_size;
    int64_t data_offset;
    int64_t compressed_size;
    int64_t uncompressed_size;
    uint32_t method;
    uint64_t timestamp;
    bool is_folder;
} xx_frontpagetheme_member;

typedef struct xx_frontpagetheme_stream_s {
    xx_frontpagetheme_member *items;
    size_t count;
    size_t index;
    int64_t archive_size;
} xx_frontpagetheme_stream;

static void xx_frontpagetheme_vtable_destroy(Abstractformat *self);

/* ------------------------------------------------------------- helpers -- */

static bool xx_frontpagetheme_read_at(Abstractformat *self, int64_t offset, uint8_t *buffer, size_t size)
{
    return xx_format_read_exact_abs(self ? self->device : NULL, offset, buffer, size, SIZE_MAX);
}

static bool xx_frontpagetheme_range_within(int64_t total, int64_t offset, int64_t size)
{
    return offset >= 0 && size >= 0 && offset <= total && size <= total - offset;
}

/* Refuse anything that would escape the extraction directory. */
static bool xx_frontpagetheme_path_safe(const char *name)
{
    return xx_archive_name_policy_ok(name, XX_NAME_LEGACY_SLASH_PARENT);
}

static void xx_frontpagetheme_stream_free(void *pointer)
{
    XX_ARCHIVE_STREAM_FREE_BODY(xx_frontpagetheme_stream)
}

/* Append a member, taking ownership of @p name. */
static bool xx_frontpagetheme_add(xx_frontpagetheme_stream *stream, const xx_frontpagetheme_member *member)
{
    xx_frontpagetheme_member *grown = (xx_frontpagetheme_member *)xx_mem_realloc(stream->items, sizeof(*grown) * (stream->count + 1U));

    if (!grown) return false;
    stream->items = grown;
    stream->items[stream->count++] = *member;
    return true;
}

/* Every member is stored verbatim, so extraction is a bounded copy. */
static bool xx_frontpagetheme_decode(Abstractformat *self, const xx_frontpagetheme_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd)
{
    uint8_t *buffer;

    *out = NULL;
    *out_size = 0U;
    if (member->compressed_size < 0 || (uint64_t)member->compressed_size > (uint64_t)SIZE_MAX) {
        return false;
    }
    buffer = (uint8_t *)xx_mem_alloc(member->compressed_size != 0 ? (size_t)member->compressed_size : 1U);
    if (!buffer) return false;
    if (member->compressed_size != 0 &&
        ((pd && xx_pd_is_stopped(pd)) || !xx_frontpagetheme_read_at(self, member->data_offset, buffer, (size_t)member->compressed_size))) {
        xx_mem_free(buffer);
        return false;
    }
    *out = buffer;
    *out_size = (size_t)member->compressed_size;
    return true;
}

#define XX_FRONTPAGETHEME_MARKER_SIZE 14
/* "3.0.2.1330\n" + "1\n" + "a,0\n" + one marker: nothing shorter can be a
 * theme, and the preamble reads below rely on this floor. */
#define XX_FRONTPAGETHEME_MIN_SIZE 24
#define XX_FRONTPAGETHEME_MAX_VERSION 32
#define XX_FRONTPAGETHEME_MAX_COUNT_DIGITS 7
#define XX_FRONTPAGETHEME_MAX_SIZE_DIGITS 10
#define XX_FRONTPAGETHEME_MAX_LINE 300
#define XX_FRONTPAGETHEME_MAX_NAME 255
#define XX_FRONTPAGETHEME_MAX_MEMBERS 65536
#define XX_FRONTPAGETHEME_MAX_MEMBER_SIZE 0x10000000 /* 256 MB sanity cap */
/* Cheapest possible member: a four-byte directory line ("a,0\n") plus the
 * fourteen-byte marker. Used to reject an inflated count before the
 * directory is walked at all. */
#define XX_FRONTPAGETHEME_MIN_MEMBER_COST 18
#define XX_FRONTPAGETHEME_CHUNK 512

static const uint8_t XX_FRONTPAGETHEME_MARKER[XX_FRONTPAGETHEME_MARKER_SIZE] = {'<', '=', '=', 'M', 'S', '-', 'T', 'h', 'e', 'm', 'e', '=', '=', '>'};

/* The whole preamble and directory are text of unbounded total length, so
 * they are consumed through a small refilling window rather than read into
 * one buffer sized from the member count -- a count of 65536 would otherwise
 * justify a ~20 MB allocation before a single byte has been validated. */
typedef struct xx_frontpagetheme_reader_s {
    Abstractformat *self;
    int64_t span;
    int64_t offset; /* next byte to pull from the device, relative to base */
    size_t fill;
    size_t position;
    uint8_t *data;
    size_t capacity;
} xx_frontpagetheme_reader;

/* Bytes handed out so far: what is left in the window has been read from the
 * device but not yet consumed. */
static int64_t xx_frontpagetheme_consumed(const xx_frontpagetheme_reader *reader)
{
    return reader->offset - (int64_t)(reader->fill - reader->position);
}

static bool xx_frontpagetheme_next(xx_frontpagetheme_reader *reader, uint8_t *value)
{
    if (reader->position >= reader->fill) {
        int64_t remaining = reader->span - reader->offset;
        size_t want;

        if (remaining <= 0) return false;
        if (!reader->data) {
            reader->data = (uint8_t *)xx_mem_alloc(reader->capacity);
            if (!reader->data) return false;
        }
        want = reader->capacity;
        if ((int64_t)want > remaining) want = (size_t)remaining;
        if (!xx_frontpagetheme_read_at(reader->self, reader->self->base_address + reader->offset, reader->data, want)) {
            return false;
        }
        reader->offset += (int64_t)want;
        reader->fill = want;
        reader->position = 0U;
    }
    *value = reader->data[reader->position++];
    return true;
}

/* Reads up to and including the LF, which is not stored. Fails on EOF and on
 * a line longer than @p capacity -- an unterminated first line is how a
 * binary file that opens with digits gets thrown out cheaply. */
static bool xx_frontpagetheme_read_line(xx_frontpagetheme_reader *reader, char *buffer, size_t capacity, size_t *length)
{
    size_t used = 0U;

    for (;;) {
        uint8_t value;

        if (!xx_frontpagetheme_next(reader, &value)) return false;
        if (value == (uint8_t)'\n') {
            buffer[used] = '\0';
            *length = used;
            return true;
        }
        if (used >= capacity) return false;
        buffer[used++] = (char)value;
    }
}

/* The version line is a dotted decimal ("3.0.2.1330", "3.0.2.926"). It sits
 * alone in front of the member count, so it carries the whole weight of the
 * first-pass rejection; loosening it to "any digits" lets every text file
 * beginning with a number reach the directory walk. */
static bool xx_frontpagetheme_is_version(const char *text, size_t length)
{
    size_t index;
    int dots = 0;
    char previous = 0;

    if (length == 0U || length > XX_FRONTPAGETHEME_MAX_VERSION) return false;
    if (text[0] < '0' || text[0] > '9') return false;
    if (text[length - 1U] == '.') return false;
    for (index = 0U; index < length; ++index) {
        char value = text[index];

        if (value == '.') {
            if (previous == '.') return false;
            ++dots;
        } else if (value < '0' || value > '9') {
            return false;
        }
        previous = value;
    }
    return dots >= 1;
}

/* A member name is a bare file name: printable ASCII, no path separators, no
 * drive letters, no "..". The corpus only uses lowercase letters, digits,
 * '.' and '_'; the check is deliberately a little wider so an unusual theme
 * is not rejected outright. The comma exclusion is load-bearing: the size
 * follows the LAST comma on the line, and barring commas from names is what
 * keeps that split unambiguous in both directions. */
static bool xx_frontpagetheme_is_name(const char *text, size_t length)
{
    size_t index;

    if (length == 0U || length > XX_FRONTPAGETHEME_MAX_NAME) return false;
    if (length == 1U && text[0] == '.') return false;
    if (length == 2U && text[0] == '.' && text[1] == '.') return false;
    for (index = 0U; index < length; ++index) {
        uint8_t value = (uint8_t)text[index];

        if (value < 0x20U || value > 0x7EU) return false;
        if (value == (uint8_t)'/' || value == (uint8_t)'\\' || value == (uint8_t)':' || value == (uint8_t)'*' || value == (uint8_t)'?' || value == (uint8_t)'"' ||
            value == (uint8_t)'<' || value == (uint8_t)'>' || value == (uint8_t)'|' || value == (uint8_t)',') {
            return false;
        }
    }
    return true;
}

/* Strict unsigned decimal: no sign, no whitespace, and no leading zero --
 * the FrontPage generator never emits one, so accepting "007" would widen
 * the text preamble for nothing. */
static bool xx_frontpagetheme_decimal(const char *text, size_t length, size_t max_digits, int64_t max_value, int64_t *result)
{
    size_t index;
    int64_t value = 0;

    if (length == 0U || length > max_digits) return false;
    if (length > 1U && text[0] == '0') return false;
    for (index = 0U; index < length; ++index) {
        if (text[index] < '0' || text[index] > '9') return false;
        value = value * 10 + (int64_t)(text[index] - '0');
        if (value > max_value) return false;
    }
    *result = value;
    return true;
}

static xx_frontpagetheme_stream *xx_frontpagetheme_parse(Abstractformat *self, xx_pd_struct *pd)
{
    xx_frontpagetheme_stream *stream = NULL;
    xx_frontpagetheme_reader reader = {0};
    const size_t io_capacity = xx_get_file_buffer_size();
    char line[XX_FRONTPAGETHEME_MAX_LINE + 1];
    uint8_t marker[XX_FRONTPAGETHEME_MARKER_SIZE];
    int64_t total;
    int64_t span;
    int64_t count = 0;
    int64_t index;
    int64_t payload = 0;
    int64_t directory_size;
    int64_t offset;
    size_t length = 0U;

    if (!self || !self->device || self->base_address < 0) {
        xx_mem_free(reader.data);
        return NULL;
    }
    total = xx_io_total_size(self->device);
    if (total < self->base_address) {
        xx_mem_free(reader.data);
        return NULL;
    }
    span = total - self->base_address;
    if (span < XX_FRONTPAGETHEME_MIN_SIZE) {
        xx_mem_free(reader.data);
        return NULL;
    }

    xx_mem_zero(&reader, sizeof(reader));
    reader.self = self;
    reader.span = span;
    reader.capacity = (uint64_t)span < io_capacity ? (size_t)span : io_capacity;

    if (!xx_frontpagetheme_read_line(&reader, line, XX_FRONTPAGETHEME_MAX_VERSION, &length) || !xx_frontpagetheme_is_version(line, length)) {
        {
            xx_mem_free(reader.data);
            return NULL;
        }
    }
    if (!xx_frontpagetheme_read_line(&reader, line, XX_FRONTPAGETHEME_MAX_COUNT_DIGITS, &length) ||
        !xx_frontpagetheme_decimal(line, length, XX_FRONTPAGETHEME_MAX_COUNT_DIGITS, XX_FRONTPAGETHEME_MAX_MEMBERS, &count) || count < 1) {
        {
            xx_mem_free(reader.data);
            return NULL;
        }
    }

    offset = xx_frontpagetheme_consumed(&reader);
    /* Every member costs at least a directory line and a marker, so a count
     * the file cannot possibly hold is thrown out here, before the walk. */
    if (count > (span - offset) / XX_FRONTPAGETHEME_MIN_MEMBER_COST) {
        {
            xx_mem_free(reader.data);
            return NULL;
        }
    }

    stream = (xx_frontpagetheme_stream *)xx_mem_alloc(sizeof(*stream));
    if (!stream) {
        xx_mem_free(reader.data);
        return NULL;
    }
    xx_mem_zero(stream, sizeof(*stream));

    /* Pass 1: the directory. Names and sizes only -- a payload offset
     * depends on every size in front of it, so none of them is known yet. */
    for (index = 0; index < count; ++index) {
        xx_frontpagetheme_member member;
        int64_t size = 0;
        size_t comma;
        size_t cursor;
        bool found = false;

        if (pd && xx_pd_is_stopped(pd)) goto fail;
        if (!xx_frontpagetheme_read_line(&reader, line, XX_FRONTPAGETHEME_MAX_LINE, &length)) {
            goto fail;
        }
        comma = 0U;
        for (cursor = 0U; cursor < length; ++cursor) {
            if (line[cursor] == ',') {
                comma = cursor;
                found = true;
            }
        }
        if (!found || comma == 0U) goto fail;
        line[comma] = '\0';
        if (!xx_frontpagetheme_is_name(line, comma) ||
            !xx_frontpagetheme_decimal(line + comma + 1U, length - comma - 1U, XX_FRONTPAGETHEME_MAX_SIZE_DIGITS, XX_FRONTPAGETHEME_MAX_MEMBER_SIZE, &size)) {
            goto fail;
        }

        xx_mem_zero(&member, sizeof(member));
        member.name = xx_str_dup(line);
        if (!member.name) goto fail;
        member.header_size = XX_FRONTPAGETHEME_MARKER_SIZE;
        member.compressed_size = size;
        member.uncompressed_size = size;
        if (!xx_frontpagetheme_add(stream, &member)) {
            xx_str_free(member.name);
            goto fail;
        }

        /* Running total of what the directory claims the payload weighs; a
         * set of sizes that cannot fit is caught without reading any of it. */
        payload += size + XX_FRONTPAGETHEME_MARKER_SIZE;
        if (payload > span) goto fail;
    }

    directory_size = xx_frontpagetheme_consumed(&reader);
    if (!xx_frontpagetheme_range_within(span, 0, directory_size)) goto fail;

    /* Pass 2: walk the payload chain and confirm the marker sits in front of
     * every member. This is the real gate -- the format has no magic at
     * offset 0, so a file that merely opens with a version line and a number
     * is only rejected here. */
    offset = directory_size;
    for (index = 0; index < (int64_t)stream->count; ++index) {
        xx_frontpagetheme_member *member = &stream->items[(size_t)index];

        if (pd && xx_pd_is_stopped(pd)) goto fail;
        if (!xx_frontpagetheme_range_within(span, offset, XX_FRONTPAGETHEME_MARKER_SIZE) ||
            !xx_frontpagetheme_read_at(self, self->base_address + offset, marker, sizeof(marker)) ||
            xx_rt_memcmp(marker, XX_FRONTPAGETHEME_MARKER, XX_FRONTPAGETHEME_MARKER_SIZE) != 0) {
            goto fail;
        }
        member->header_offset = self->base_address + offset;
        offset += XX_FRONTPAGETHEME_MARKER_SIZE;
        if (!xx_frontpagetheme_range_within(span, offset, member->compressed_size)) {
            goto fail;
        }
        member->data_offset = self->base_address + offset;
        offset += member->compressed_size;
    }

    /* The chain carries no terminator; it ends by landing exactly on EOF.
     * Accepting a short landing would make every prefix of a theme -- and a
     * good deal else -- look like a valid archive. */
    if (offset != span) goto fail;
    stream->archive_size = span;
    {
        xx_mem_free(reader.data);
        return stream;
    }

fail:
    xx_frontpagetheme_stream_free(stream);
    {
        xx_mem_free(reader.data);
        return NULL;
    }
}

/* ---------------------------------------------------------- lifecycle --- */

void xx_frontpagetheme_init(xx_frontpagetheme *archive, xx_io_device *device, int64_t base_address)
XX_ARCHIVE_INIT_BODY(archive, device, base_address, XX_ENDIAN_LITTLE, XX_FILE_TYPE_FRONTPAGETHEME,
    "application/x-frontpage-theme", "elm", xx_frontpagetheme, archive->format.destroy = xx_frontpagetheme_vtable_destroy;)

xx_frontpagetheme *xx_frontpagetheme_create(xx_io_device *device, int64_t base_address)
{
    xx_frontpagetheme *archive = (xx_frontpagetheme *)xx_mem_alloc(sizeof(*archive));

    if (!archive) return NULL;
    xx_frontpagetheme_init(archive, device, base_address);
    return archive;
}

void xx_frontpagetheme_destroy(xx_frontpagetheme *archive)
XX_ARCHIVE_DESTROY_BODY(archive)

void xx_frontpagetheme_free(xx_frontpagetheme *archive)
{
    if (!archive) return;
    xx_frontpagetheme_destroy(archive);
    xx_mem_free(archive);
}

static void xx_frontpagetheme_vtable_destroy(Abstractformat *self)
{
    xx_frontpagetheme_destroy((xx_frontpagetheme *)self);
}

/* -------------------------------------------------------------- format -- */

bool xx_frontpagetheme_check_is_valid(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_VALID_BODY(xx_frontpagetheme_stream, xx_frontpagetheme_parse, xx_frontpagetheme_stream_free)
}

bool xx_frontpagetheme_handle_base_info(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_HANDLE_BASE_BODY(xx_frontpagetheme, xx_frontpagetheme_stream, xx_frontpagetheme_parse, xx_frontpagetheme_stream_free)
}

int64_t xx_frontpagetheme_get_format_size(Abstractformat *self, xx_pd_struct *pd)
{
    return xx_archive_size_cached(self, pd, 0, true);
}

uint64_t xx_frontpagetheme_get_number_of_archive_records(Abstractformat *self, xx_pd_struct *pd)
{
    if (!self || (!self->base_info_handled && !xx_format_handle_base_info(self, pd))) {
        return 0U;
    }
    return self->is_valid ? ((xx_frontpagetheme *)self)->number_of_records : 0U;
}

/* ------------------------------------------------------------- records -- */

static bool xx_frontpagetheme_set_record(xx_archive_record *record, const xx_frontpagetheme_member *member)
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

xx_archive_record_state *xx_frontpagetheme_create_archive_records_reading(Abstractformat *self, const xx_list_s *options, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_CREATE_BODY(xx_frontpagetheme_stream, xx_frontpagetheme_parse, xx_frontpagetheme_stream_free, xx_frontpagetheme_set_record)
}

const xx_archive_record *xx_frontpagetheme_get_current_archive_record(Abstractformat *self, xx_archive_record_state *state)
{
    return self && state && state->format == self && state->has_record ? &state->current_record : NULL;
}

bool xx_frontpagetheme_archive_record_move_to_next(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_NEXT_BODY(xx_frontpagetheme_stream, xx_frontpagetheme_set_record)
}

XX_ARCHIVE_DEFINE_DECODED_UNPACK_ADAPTERS(xx_frontpagetheme_unpack_current_archive_record_b14, xx_frontpagetheme_stream, xx_frontpagetheme_member, xx_frontpagetheme_decode, xx_frontpagetheme_path_safe)
bool xx_frontpagetheme_unpack_current_archive_record(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    return xx_archive_unpack_decoded_legacy(self, state, &xx_frontpagetheme_unpack_current_archive_record_b14_ops, pd);
}

void xx_frontpagetheme_free_archive_records_reading(Abstractformat *self, xx_archive_record_state *state)
{
    (void)self;
    xx_archive_record_state_free(state);
}
