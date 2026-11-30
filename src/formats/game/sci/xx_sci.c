#include "../../xx_archive_reader_common.h"
#include "../../xx_archive_unpack_helpers.h"
#include "../../xx_archive_reader_templates.h"
#include "../../xx_archive_record_helpers.h"
#include "../../xx_archive_name_policy.h"
#include "../../xx_format_io_helpers.h"
/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * SCI archives.
 *
 * Header, 46 bytes:
 *
 *   0x00  "SCI1" or "SCI2"   -- the version digit is the only variable byte
 *   0x04  "00 -"             -- so the banner opens "SCI100 - " / "SCI200 - "
 *   0x08  banner text, 32 bytes, differs between the two writers
 *   0x28  "nd.\r\n\x1a"       -- the tail of the banner's "...reserved.\r\n^Z"
 *
 * then, from 0x2E, a chain of records of 55 bytes each:
 *
 *   0x00  u8 kind
 *   0x01  name, 50 bytes, NUL terminated when shorter
 *   0x33  i32 LE member size
 *
 * The member's bytes follow the record directly and the next record starts
 * where they end, so there is no directory to index and no member count: the
 * chain is walked until it reaches the end of the file. A record whose data
 * runs past EOF ends the walk and the members before it are still published,
 * which is how a truncated archive stays readable.
 *
 * Names are DOS paths separated by backslashes; they are normalised to '/'
 * here. Every member is stored, never compressed.
 */

#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/formats/game/sci/xx_sci.h"
#include "../../common/xx_format_options.h"

#include "xxfclib/algo/store/xx_store.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/strings/xx_string.h"

#include <stdio.h>
#include "xxfclib/data/xx_data.h"

#define XX_SCI_COPY_CHUNK (64 * 1024)

typedef struct xx_sci_member_s {
    char *name;
    int64_t header_offset;
    int64_t header_size;
    int64_t data_offset;
    int64_t compressed_size;
    int64_t uncompressed_size;
    uint32_t method;
    uint64_t timestamp;
    bool is_folder;
} xx_sci_member;

typedef struct xx_sci_stream_s {
    xx_sci_member *items;
    size_t count;
    size_t index;
    int64_t archive_size;
} xx_sci_stream;

static void xx_sci_vtable_destroy(Abstractformat *self);

/* ------------------------------------------------------------- helpers -- */

static bool xx_sci_read_at(Abstractformat *self, int64_t offset, uint8_t *buffer, size_t size)
{
    return xx_format_read_exact_abs(self ? self->device : NULL, offset, buffer, size, SIZE_MAX);
}

static bool xx_sci_range_within(int64_t total, int64_t offset, int64_t size)
{
    return offset >= 0 && size >= 0 && offset <= total && size <= total - offset;
}

/* Refuse anything that would escape the extraction directory. */
static bool xx_sci_path_safe(const char *name)
{
    return xx_archive_name_policy_ok(name, XX_NAME_LEGACY_SLASH_PARENT);
}

static void xx_sci_stream_free(void *pointer)
{
    XX_ARCHIVE_STREAM_FREE_BODY(xx_sci_stream)
}

/* Append a member, taking ownership of @p name. */
static bool xx_sci_add(xx_sci_stream *stream, const xx_sci_member *member)
{
    xx_sci_member *grown = (xx_sci_member *)xx_mem_realloc(stream->items, sizeof(*grown) * (stream->count + 1U));

    if (!grown) return false;
    stream->items = grown;
    stream->items[stream->count++] = *member;
    return true;
}

/* Every member is stored verbatim, so extraction is a bounded copy. */
static bool xx_sci_decode(Abstractformat *self, const xx_sci_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd)
{
    uint8_t *buffer;

    *out = NULL;
    *out_size = 0U;
    if (member->compressed_size < 0 || (uint64_t)member->compressed_size > (uint64_t)SIZE_MAX) {
        return false;
    }
    buffer = (uint8_t *)xx_mem_alloc(member->compressed_size != 0 ? (size_t)member->compressed_size : 1U);
    if (!buffer) return false;
    if (member->compressed_size != 0 && ((pd && xx_pd_is_stopped(pd)) || !xx_sci_read_at(self, member->data_offset, buffer, (size_t)member->compressed_size))) {
        xx_mem_free(buffer);
        return false;
    }
    *out = buffer;
    *out_size = (size_t)member->compressed_size;
    return true;
}

#define XX_SCI_HEADER_SIZE 46
#define XX_SCI_NAME_SIZE 50
#define XX_SCI_RECORD_SIZE 55 /* 1 kind + 50 name + 4 size */
/* The chain carries no member count, so this only bounds a runaway walk. */
#define XX_SCI_MAX_MEMBERS 65536

/* Only the bytes before the first NUL are the name: the rest of the 50-byte
 * field is uninitialised writer scratch and must never be inspected.
 * Backslashes become '/' and any leading separator is dropped; returns NULL
 * for a name this reader refuses. */
static char *xx_sci_name_dup(const uint8_t *field)
{
    char *name;
    size_t raw = 0U;
    size_t length = 0U;
    size_t index;
    size_t start;
    size_t part;

    while (raw < (size_t)XX_SCI_NAME_SIZE && field[raw] != 0U) ++raw;
    /* An empty name field is the cheapest way to tell a real record from a
     * run of arbitrary bytes that happens to sit after a matching header. */
    if (raw == 0U) return NULL;

    name = (char *)xx_mem_alloc((size_t)XX_SCI_NAME_SIZE + 1U);
    if (!name) return NULL;
    for (index = 0U; index < raw; ++index) {
        const uint8_t byte = field[index];
        /* Control bytes and DEL are never part of a DOS name, and the
         * punctuation below is what DOS and Windows forbid outright. Bytes
         * above 0x7E are deliberately kept: the format stores OEM-codepage
         * names verbatim and the reference decodes them as Latin-1. */
        if (byte < 0x20U || byte == 0x7FU || byte == (uint8_t)'/' || byte == (uint8_t)':' || byte == (uint8_t)'*' || byte == (uint8_t)'?' || byte == (uint8_t)'"' ||
            byte == (uint8_t)'<' || byte == (uint8_t)'>' || byte == (uint8_t)'|') {
            xx_str_free(name);
            return NULL;
        }
        name[length++] = (byte == (uint8_t)'\\') ? '/' : (char)byte;
    }
    name[length] = '\0';

    start = 0U;
    while (name[start] == '/') ++start;
    if (name[start] == '\0') {
        xx_str_free(name);
        return NULL;
    }
    if (start > 0U) {
        for (index = 0U; name[start + index] != '\0'; ++index) {
            name[index] = name[start + index];
        }
        name[index] = '\0';
    }

    /* A component that is empty, "." or ".." would climb out of the output
     * directory once joined, so the whole member is refused rather than
     * sanitised -- a sanitised name would silently extract somewhere else. */
    start = 0U;
    for (index = 0U;; ++index) {
        if (name[index] != '/' && name[index] != '\0') continue;
        part = index - start;
        if (part == 0U || (part == 1U && name[start] == '.') || (part == 2U && name[start] == '.' && name[start + 1U] == '.')) {
            xx_str_free(name);
            return NULL;
        }
        if (name[index] == '\0') break;
        start = index + 1U;
    }
    return name;
}

static xx_sci_stream *xx_sci_parse(Abstractformat *self, xx_pd_struct *pd)
{
    xx_sci_stream *stream;
    uint8_t header[XX_SCI_HEADER_SIZE];
    uint8_t record[XX_SCI_RECORD_SIZE];
    int64_t total;
    int64_t span;
    int64_t offset;
    int64_t index;

    if (!self || !self->device || self->base_address < 0) return NULL;
    total = xx_io_total_size(self->device);
    if (total < self->base_address) return NULL;
    span = total - self->base_address;
    /* A header with nothing behind it is not an archive: at least one whole
     * record has to fit. */
    if (span < (int64_t)XX_SCI_HEADER_SIZE + (int64_t)XX_SCI_RECORD_SIZE) {
        return NULL;
    }
    if (!xx_sci_read_at(self, self->base_address, header, sizeof(header))) {
        return NULL;
    }
    /* These three fixed runs are the format's whole identity. The banner
     * between them differs between the 1.00 and 2.00 writers, so only the
     * version digit at +3 varies; loosening any of the three would let an
     * arbitrary file with "SCI" in it walk a 55-byte chain of garbage. */
    if (header[0] != 'S' || header[1] != 'C' || header[2] != 'I' || (header[3] != '1' && header[3] != '2')) {
        return NULL;
    }
    if (header[4] != '0' || header[5] != '0' || header[6] != ' ' || header[7] != '-') {
        return NULL;
    }
    if (header[0x28] != 'n' || header[0x29] != 'd' || header[0x2A] != '.' || header[0x2B] != '\r' || header[0x2C] != '\n' || header[0x2D] != 0x1A) {
        return NULL;
    }

    stream = (xx_sci_stream *)xx_mem_alloc(sizeof(*stream));
    if (!stream) return NULL;
    xx_mem_zero(stream, sizeof(*stream));

    offset = (int64_t)XX_SCI_HEADER_SIZE;
    for (index = 0; index < (int64_t)XX_SCI_MAX_MEMBERS; ++index) {
        xx_sci_member member;
        char *name;
        int64_t size;
        int64_t data_offset;

        if (pd && xx_pd_is_stopped(pd)) goto fail;
        if (offset >= span) break;
        /* Trailing bytes too short to be a record: the archive was cut off,
         * so stop and keep what was already whole. */
        if (!xx_sci_range_within(span, offset, (int64_t)XX_SCI_RECORD_SIZE)) {
            break;
        }
        if (!xx_sci_read_at(self, self->base_address + offset, record, sizeof(record))) {
            goto fail;
        }

        name = xx_sci_name_dup(record + 1);
        /* A bad name is a hard rejection, not an end of chain: the walk has
         * no other way to tell a real record from noise. */
        if (!name) goto fail;

        size = (int64_t)(int32_t)xx_data_get_u32(record + 1 + XX_SCI_NAME_SIZE, 4, 0, false);
        if (size < 0) {
            xx_str_free(name);
            goto fail;
        }
        data_offset = offset + (int64_t)XX_SCI_RECORD_SIZE;
        if (!xx_sci_range_within(span, data_offset, size)) {
            /* Cut off by the end of the file: publish only intact members. */
            xx_str_free(name);
            break;
        }

        xx_mem_zero(&member, sizeof(member));
        member.name = name;
        member.header_offset = self->base_address + offset;
        member.header_size = (int64_t)XX_SCI_RECORD_SIZE;
        member.data_offset = self->base_address + data_offset;
        member.compressed_size = size;
        member.uncompressed_size = size;
        if (!xx_sci_add(stream, &member)) {
            xx_str_free(name);
            goto fail;
        }
        offset = data_offset + size;
    }
    if (stream->count == 0U) goto fail;
    stream->archive_size = offset;
    return stream;

fail:
    xx_sci_stream_free(stream);
    return NULL;
}

/* ---------------------------------------------------------- lifecycle --- */

void xx_sci_init(xx_sci *archive, xx_io_device *device, int64_t base_address)
XX_ARCHIVE_INIT_BODY(archive, device, base_address, XX_ENDIAN_LITTLE, XX_FILE_TYPE_SCI,
    "application/x-sci-sixxac", "sxd", xx_sci, archive->format.destroy = xx_sci_vtable_destroy;)

xx_sci *xx_sci_create(xx_io_device *device, int64_t base_address)
{
    xx_sci *archive = (xx_sci *)xx_mem_alloc(sizeof(*archive));

    if (!archive) return NULL;
    xx_sci_init(archive, device, base_address);
    return archive;
}

void xx_sci_destroy(xx_sci *archive)
XX_ARCHIVE_DESTROY_BODY(archive)

void xx_sci_free(xx_sci *archive)
{
    if (!archive) return;
    xx_sci_destroy(archive);
    xx_mem_free(archive);
}

static void xx_sci_vtable_destroy(Abstractformat *self)
{
    xx_sci_destroy((xx_sci *)self);
}

/* -------------------------------------------------------------- format -- */

bool xx_sci_check_is_valid(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_VALID_BODY(xx_sci_stream, xx_sci_parse, xx_sci_stream_free)
}

bool xx_sci_handle_base_info(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_HANDLE_BASE_BODY(xx_sci, xx_sci_stream, xx_sci_parse, xx_sci_stream_free)
}

int64_t xx_sci_get_format_size(Abstractformat *self, xx_pd_struct *pd)
{
    return xx_archive_size_cached(self, pd, 0, true);
}

uint64_t xx_sci_get_number_of_archive_records(Abstractformat *self, xx_pd_struct *pd)
{
    if (!self || (!self->base_info_handled && !xx_format_handle_base_info(self, pd))) {
        return 0U;
    }
    return self->is_valid ? ((xx_sci *)self)->number_of_records : 0U;
}

/* ------------------------------------------------------------- records -- */

static bool xx_sci_set_record(xx_archive_record *record, const xx_sci_member *member)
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

xx_archive_record_state *xx_sci_create_archive_records_reading(Abstractformat *self, const xx_list_s *options, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_CREATE_BODY(xx_sci_stream, xx_sci_parse, xx_sci_stream_free, xx_sci_set_record)
}

const xx_archive_record *xx_sci_get_current_archive_record(Abstractformat *self, xx_archive_record_state *state)
{
    return self && state && state->format == self && state->has_record ? &state->current_record : NULL;
}

bool xx_sci_archive_record_move_to_next(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_NEXT_BODY(xx_sci_stream, xx_sci_set_record)
}

XX_ARCHIVE_DEFINE_DECODED_UNPACK_ADAPTERS(xx_sci_unpack_current_archive_record_b14, xx_sci_stream, xx_sci_member, xx_sci_decode, xx_sci_path_safe)
bool xx_sci_unpack_current_archive_record(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    return xx_archive_unpack_decoded_legacy(self, state, &xx_sci_unpack_current_archive_record_b14_ops, pd);
}

void xx_sci_free_archive_records_reading(Abstractformat *self, xx_archive_record_state *state)
{
    (void)self;
    xx_archive_record_state_free(state);
}
