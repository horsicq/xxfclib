#include "../../xx_archive_reader_common.h"
#include "../../xx_archive_unpack_helpers.h"
#include "../../xx_archive_reader_templates.h"
#include "../../xx_archive_record_helpers.h"
#include "../../xx_archive_name_policy.h"
#include "../../xx_format_io_helpers.h"
/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * JBF archives (headerless DOS LZHUF archiver).
 *
 * The container has NO header. The file opens directly with the first
 * member's compressed stream, and everything that describes the archive sits
 * at the end:
 *
 *   0x00                     member payloads, back to back, in an order the
 *                            directory records rather than one this layout
 *                            implies
 *   size - (count*31 + 1)    directory, 31 bytes per entry
 *   size - 1                 u8 member count, the LAST byte of the file
 *
 *   directory entry, 31 bytes:
 *     +0x00  name, 13 bytes, NUL terminated and NUL padded
 *     +0x0d  i32 LE compressed size
 *     +0x11  i32 LE uncompressed size (0 means the payload was stored)
 *     +0x15  i32 LE data offset, from the start of the file
 *     +0x19  u16 LE checksum, algorithm not recoverable from the container
 *     +0x1b  u16 LE DOS time
 *     +0x1d  u16 LE DOS date
 *
 * The only fixed bytes anywhere are the first eight, which are the opening
 * bytes of the first member's LZHUF stream and happen to be identical in
 * every known archive because the codec's adaptive tables always start in
 * the same state. They are a cheap first filter, not a header.
 *
 * What actually proves the format is the trailer arithmetic: taken in offset
 * order the members must tile [0, directory_offset) exactly, with no gap and
 * no overlap.
 *
 * The codec is the same LZHUF sub-variant the "!HZL" compressor uses, so
 * xx_hzl_decode_memory decodes both.
 */

#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/formats/archive/jbf/xx_jbf.h"
#include "../../common/xx_format_options.h"

#include "xxfclib/algo/store/xx_store.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/strings/xx_string.h"
#include "xxfclib/algo/hzl/xx_hzl.h"

#include <stdio.h>
#include "xxfclib/data/xx_data.h"

#define XX_JBF_COPY_CHUNK (64 * 1024)

typedef struct xx_jbf_member_s {
    char *name;
    int64_t header_offset;
    int64_t header_size;
    int64_t data_offset;
    int64_t compressed_size;
    int64_t uncompressed_size;
    uint32_t method;
    uint64_t timestamp;
    bool is_folder;
} xx_jbf_member;

typedef struct xx_jbf_stream_s {
    xx_jbf_member *items;
    size_t count;
    size_t index;
    int64_t archive_size;
} xx_jbf_stream;

static void xx_jbf_vtable_destroy(Abstractformat *self);

/* ------------------------------------------------------------- helpers -- */

static bool xx_jbf_read_at(Abstractformat *self, int64_t offset, uint8_t *buffer, size_t size)
{
    return xx_format_read_exact_abs(self ? self->device : NULL, offset, buffer, size, SIZE_MAX);
}

static bool xx_jbf_range_within(int64_t total, int64_t offset, int64_t size)
{
    return offset >= 0 && size >= 0 && offset <= total && size <= total - offset;
}

/* Refuse anything that would escape the extraction directory. */
static bool xx_jbf_path_safe(const char *name)
{
    return xx_archive_name_policy_ok(name, XX_NAME_LEGACY_SLASH_PARENT);
}

static void xx_jbf_stream_free(void *pointer)
{
    XX_ARCHIVE_STREAM_FREE_BODY(xx_jbf_stream)
}

/* Append a member, taking ownership of @p name. */
static bool xx_jbf_add(xx_jbf_stream *stream, const xx_jbf_member *member)
{
    xx_jbf_member *grown = (xx_jbf_member *)xx_mem_realloc(stream->items, sizeof(*grown) * (stream->count + 1U));

    if (!grown) return false;
    stream->items = grown;
    stream->items[stream->count++] = *member;
    return true;
}

#define XX_JBF_LEAD_0 0xE4U
#define XX_JBF_LEAD_1 0x63U
#define XX_JBF_LEAD_2 0x31U
#define XX_JBF_LEAD_3 0x30U
#define XX_JBF_LEAD_4 0xB3U
#define XX_JBF_LEAD_5 0x70U
#define XX_JBF_LEAD_6 0xB4U
#define XX_JBF_LEAD_7 0x5CU
#define XX_JBF_ENTRY_SIZE 31
#define XX_JBF_NAME_SIZE 13
#define XX_JBF_MAX_MEMBERS 255
#define XX_JBF_MAX_UNCOMPRESSED ((int64_t)0x40000000)
#define XX_JBF_MAX_DECODED ((int64_t)256 * 1024 * 1024)
#define XX_JBF_METHOD_STORE 0U
#define XX_JBF_METHOD_LZHUF 1U

/* Forward declarations: the parse and the decode
 * call into each other's helpers. */
static bool xx_jbf_name_ok(const uint8_t *field, size_t *out_length);
static xx_jbf_stream *xx_jbf_parse(Abstractformat *self, xx_pd_struct *pd);
static bool xx_jbf_decode(Abstractformat *self, const xx_jbf_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd);

/* The eight opening bytes of the first member's LZHUF stream. They are
 * identical in every known archive because the codec's adaptive tables always
 * start in the same state, which makes them a usable first filter - but they
 * are a property of the codec, not a container header, so they cannot be the
 * format's defence on their own. */

/* The name occupies the full 13-byte field: NUL terminated, NUL padded, and
 * no stale byte behind the terminator. */
static bool xx_jbf_name_ok(const uint8_t *field, size_t *out_length)
{
    size_t length = 0U;
    size_t index;

    *out_length = 0U;
    while (length < (size_t)XX_JBF_NAME_SIZE && field[length] != 0U) {
        ++length;
    }
    if (length == 0U || length >= (size_t)XX_JBF_NAME_SIZE) return false;
    for (index = length; index < (size_t)XX_JBF_NAME_SIZE; ++index) {
        if (field[index] != 0U) return false;
    }
    for (index = 0U; index < length; ++index) {
        uint8_t character = field[index];
        /* 8.3 DOS names only; this format grants no high-byte exemption. */
        if (character < 0x20U || character > 0x7EU) return false;
        if (character == '"' || character == '*' || character == '<' || character == '>' || character == '?' || character == '|' || character == ':' ||
            character == '/' || character == '\\') {
            return false;
        }
    }
    *out_length = length;
    return true;
}

static xx_jbf_stream *xx_jbf_parse(Abstractformat *self, xx_pd_struct *pd)
{
    xx_jbf_stream *stream = NULL;
    uint8_t *directory = NULL;
    uint8_t *placed = NULL;
    uint8_t lead[8];
    uint8_t count_byte;
    int64_t total;
    int64_t span;
    int64_t count;
    int64_t directory_size;
    int64_t directory_offset;
    int64_t expected;
    int64_t index;
    int64_t step;

    if (!self || !self->device || self->base_address < 0) return NULL;
    total = xx_io_total_size(self->device);
    if (total < self->base_address) return NULL;
    span = total - self->base_address;
    /* Eight lead bytes, one directory entry and the count byte. */
    if (span < 8 + XX_JBF_ENTRY_SIZE + 1) return NULL;
    if (!xx_jbf_read_at(self, self->base_address, lead, sizeof(lead))) {
        return NULL;
    }
    if (lead[0] != XX_JBF_LEAD_0 || lead[1] != XX_JBF_LEAD_1 || lead[2] != XX_JBF_LEAD_2 || lead[3] != XX_JBF_LEAD_3 || lead[4] != XX_JBF_LEAD_4 ||
        lead[5] != XX_JBF_LEAD_5 || lead[6] != XX_JBF_LEAD_6 || lead[7] != XX_JBF_LEAD_7) {
        return NULL;
    }

    if (!xx_jbf_read_at(self, self->base_address + span - 1, &count_byte, 1U)) {
        return NULL;
    }
    count = (int64_t)count_byte;
    if (count == 0) return NULL;
    directory_size = count * XX_JBF_ENTRY_SIZE;
    directory_offset = span - (directory_size + 1);
    /* The payload area must be non-empty: a directory that starts at or
     * before offset 0 leaves no room for the streams it describes. */
    if (directory_offset <= 0) return NULL;

    directory = (uint8_t *)xx_mem_alloc((size_t)directory_size);
    if (!directory) return NULL;
    if (!xx_jbf_read_at(self, self->base_address + directory_offset, directory, (size_t)directory_size)) {
        goto fail;
    }
    placed = (uint8_t *)xx_mem_alloc((size_t)count);
    if (!placed) goto fail;
    xx_mem_zero(placed, (size_t)count);

    for (index = 0; index < count; ++index) {
        const uint8_t *entry = directory + index * XX_JBF_ENTRY_SIZE;
        int64_t compressed_size;
        int64_t uncompressed_size;
        int64_t data_offset;
        size_t name_length;

        if (pd && xx_pd_is_stopped(pd)) goto fail;
        if (!xx_jbf_name_ok(entry, &name_length)) goto fail;

        /* Signed on purpose: a negative field is corruption, not a huge
         * member. */
        compressed_size = (int64_t)(int32_t)xx_data_get_u32(entry + 0x0d, 4, 0, false);
        uncompressed_size = (int64_t)(int32_t)xx_data_get_u32(entry + 0x11, 4, 0, false);
        data_offset = (int64_t)(int32_t)xx_data_get_u32(entry + 0x15, 4, 0, false);
        if (compressed_size < 0 || uncompressed_size < 0 || data_offset < 0) {
            goto fail;
        }
        if (uncompressed_size > XX_JBF_MAX_UNCOMPRESSED) goto fail;
        /* Every member lives strictly inside the payload area, which ends
         * where the directory begins. */
        if (data_offset > directory_offset || compressed_size > directory_offset - data_offset) {
            goto fail;
        }
        /* A member that claims plaintext but carries no stream is corrupt. */
        if (uncompressed_size > 0 && compressed_size == 0) goto fail;
    }

    /* THE false-positive defence. There is no header, so the only evidence
     * that this file is a JBF archive is that the directory closes: taken in
     * offset order the members must tile [0, directory_offset) with no gap
     * and no overlap. A random file whose last byte happens to be a small
     * count does not survive this, and loosening it to "every member fits
     * inside the payload area" throws the format's whole identity away.
     *
     * Walked rather than sorted: each step looks for the not-yet-placed
     * entry that starts exactly where the previous one ended. Count is at
     * most 255, so the quadratic walk is cheap, and requiring each entry to
     * be placed exactly once rejects duplicate offsets as well as gaps. */
    expected = 0;
    for (step = 0; step < count; ++step) {
        bool found = false;

        if (pd && xx_pd_is_stopped(pd)) goto fail;
        for (index = 0; index < count; ++index) {
            const uint8_t *entry = directory + index * XX_JBF_ENTRY_SIZE;
            if (placed[index]) continue;
            if ((int64_t)(int32_t)xx_data_get_u32(entry + 0x15, 4, 0, false) != expected) {
                continue;
            }
            placed[index] = 1U;
            expected += (int64_t)(int32_t)xx_data_get_u32(entry + 0x0d, 4, 0, false);
            found = true;
            break;
        }
        if (!found) goto fail;
    }
    if (expected != directory_offset) goto fail;

    stream = (xx_jbf_stream *)xx_mem_alloc(sizeof(*stream));
    if (!stream) goto fail;
    xx_mem_zero(stream, sizeof(*stream));

    for (index = 0; index < count; ++index) {
        const uint8_t *entry = directory + index * XX_JBF_ENTRY_SIZE;
        xx_jbf_member member;
        char buffer[XX_JBF_NAME_SIZE + 1];
        char *name;
        size_t name_length;
        size_t copy_index;
        int64_t compressed_size;
        int64_t uncompressed_size;
        int64_t data_offset;
        uint32_t method;

        if (pd && xx_pd_is_stopped(pd)) goto fail;
        if (!xx_jbf_name_ok(entry, &name_length)) goto fail;
        for (copy_index = 0U; copy_index < name_length; ++copy_index) {
            buffer[copy_index] = (char)entry[copy_index];
        }
        buffer[name_length] = '\0';

        compressed_size = (int64_t)(int32_t)xx_data_get_u32(entry + 0x0d, 4, 0, false);
        uncompressed_size = (int64_t)(int32_t)xx_data_get_u32(entry + 0x11, 4, 0, false);
        data_offset = (int64_t)(int32_t)xx_data_get_u32(entry + 0x15, 4, 0, false);
        if (uncompressed_size == 0) {
            /* Zero declared plaintext means the payload was stored, so the
             * stream bytes are the member; publishing the two sizes as equal
             * keeps the listing coherent. */
            method = XX_JBF_METHOD_STORE;
            uncompressed_size = compressed_size;
        } else {
            method = XX_JBF_METHOD_LZHUF;
        }
        if (!xx_jbf_range_within(span, data_offset, compressed_size)) {
            goto fail;
        }

        name = xx_str_dup(buffer);
        if (!name) goto fail;
        if (!xx_jbf_path_safe(name)) {
            xx_str_free(name);
            goto fail;
        }

        xx_mem_zero(&member, sizeof(member));
        member.name = name;
        member.header_offset = self->base_address + directory_offset + index * XX_JBF_ENTRY_SIZE;
        member.header_size = XX_JBF_ENTRY_SIZE;
        member.data_offset = self->base_address + data_offset;
        member.compressed_size = compressed_size;
        member.uncompressed_size = uncompressed_size;
        member.method = method;
        /* DOS date/time packed date-high / time-low. The entry stores the
         * time word FIRST and the date word second. */
        member.timestamp = ((uint64_t)xx_data_get_u16(entry + 0x1d, 2, 0, false) << 16) | (uint64_t)xx_data_get_u16(entry + 0x1b, 2, 0, false);
        /* The format has no directory entries and no attribute field. */
        member.is_folder = false;
        /* The u16 at +0x19 is a checksum whose algorithm is not recoverable
         * from the container, so it is not published as a verifiable CRC. */

        if (!xx_jbf_add(stream, &member)) {
            xx_str_free(name);
            goto fail;
        }
    }

    xx_mem_free(placed);
    xx_mem_free(directory);
    stream->archive_size = span;
    return stream;

fail:
    xx_mem_free(placed);
    xx_mem_free(directory);
    xx_jbf_stream_free(stream);
    return NULL;
}

/* The count is a single byte, so this is the format's own hard limit, not a
 * runaway guard. */

/* The directory has NO method field. These two numbers are derived from the
 * uncompressed-size field exactly as the reference reader derives its handle
 * method: a declared plaintext length of zero means the payload is stored. */

static bool xx_jbf_decode(Abstractformat *self, const xx_jbf_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd)
{
    uint8_t *input;
    uint8_t *output;
    size_t written = 0U;

    *out = NULL;
    *out_size = 0U;
    if (!self || !member) return false;
    if (pd && xx_pd_is_stopped(pd)) return false;
    if (member->method != XX_JBF_METHOD_STORE && member->method != XX_JBF_METHOD_LZHUF) {
        return false;
    }
    if (member->compressed_size < 0 || member->uncompressed_size < 0) {
        return false;
    }
    if (member->compressed_size > XX_JBF_MAX_DECODED || member->uncompressed_size > XX_JBF_MAX_DECODED) {
        return false;
    }

    if (member->compressed_size == 0) {
        /* A zero-length stored member is a real, empty file. */
        if (member->uncompressed_size != 0) return false;
        output = (uint8_t *)xx_mem_alloc(1U);
        if (!output) return false;
        *out = output;
        *out_size = 0U;
        return true;
    }

    input = (uint8_t *)xx_mem_alloc((size_t)member->compressed_size);
    if (!input) return false;
    if (!xx_jbf_read_at(self, member->data_offset, input, (size_t)member->compressed_size)) {
        xx_mem_free(input);
        return false;
    }
    if (pd && xx_pd_is_stopped(pd)) {
        xx_mem_free(input);
        return false;
    }

    if (member->method == XX_JBF_METHOD_STORE) {
        if (member->compressed_size != member->uncompressed_size) {
            xx_mem_free(input);
            return false;
        }
        *out = input;
        *out_size = (size_t)member->compressed_size;
        return true;
    }

    output = (uint8_t *)xx_mem_alloc((size_t)member->uncompressed_size);
    if (!output) {
        xx_mem_free(input);
        return false;
    }
    /* LZHUF carries no terminator, so the directory's plaintext length is
     * the only stop condition; demanding exactly that many bytes is what
     * stops a truncated stream from being reported as a short success. */
    if (!xx_hzl_decode_memory(input, (size_t)member->compressed_size, output, (size_t)member->uncompressed_size, &written) ||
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

void xx_jbf_init(xx_jbf *archive, xx_io_device *device, int64_t base_address)
XX_ARCHIVE_INIT_BODY(archive, device, base_address, XX_ENDIAN_LITTLE, XX_FILE_TYPE_JBF,
    "application/x-jbf", "jbf", xx_jbf, archive->format.destroy = xx_jbf_vtable_destroy;)

xx_jbf *xx_jbf_create(xx_io_device *device, int64_t base_address)
{
    xx_jbf *archive = (xx_jbf *)xx_mem_alloc(sizeof(*archive));

    if (!archive) return NULL;
    xx_jbf_init(archive, device, base_address);
    return archive;
}

void xx_jbf_destroy(xx_jbf *archive)
XX_ARCHIVE_DESTROY_BODY(archive)

void xx_jbf_free(xx_jbf *archive)
XX_ARCHIVE_FREE_BODY(archive, xx_jbf_destroy)

static void xx_jbf_vtable_destroy(Abstractformat *self)
{
    xx_jbf_destroy((xx_jbf *)self);
}

/* -------------------------------------------------------------- format -- */

bool xx_jbf_check_is_valid(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_VALID_BODY(xx_jbf_stream, xx_jbf_parse, xx_jbf_stream_free)
}

bool xx_jbf_handle_base_info(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_HANDLE_BASE_BODY(xx_jbf, xx_jbf_stream, xx_jbf_parse, xx_jbf_stream_free)
}

int64_t xx_jbf_get_format_size(Abstractformat *self, xx_pd_struct *pd)
{
    return xx_archive_size_cached(self, pd, 0, true);
}

uint64_t xx_jbf_get_number_of_archive_records(Abstractformat *self, xx_pd_struct *pd)
{
    if (!self || (!self->base_info_handled && !xx_format_handle_base_info(self, pd))) {
        return 0U;
    }
    return self->is_valid ? ((xx_jbf *)self)->number_of_records : 0U;
}

/* ------------------------------------------------------------- records -- */

static bool xx_jbf_set_record(xx_archive_record *record, const xx_jbf_member *member)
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

xx_archive_record_state *xx_jbf_create_archive_records_reading(Abstractformat *self, const xx_list_s *options, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_CREATE_BODY(xx_jbf_stream, xx_jbf_parse, xx_jbf_stream_free, xx_jbf_set_record)
}

const xx_archive_record *xx_jbf_get_current_archive_record(Abstractformat *self, xx_archive_record_state *state)
{
    return self && state && state->format == self && state->has_record ? &state->current_record : NULL;
}

bool xx_jbf_archive_record_move_to_next(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_NEXT_BODY(xx_jbf_stream, xx_jbf_set_record)
}

XX_ARCHIVE_DEFINE_DECODED_UNPACK_ADAPTERS(xx_jbf_unpack_current_archive_record_b14, xx_jbf_stream, xx_jbf_member, xx_jbf_decode, xx_jbf_path_safe)
bool xx_jbf_unpack_current_archive_record(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    return xx_archive_unpack_decoded_legacy(self, state, &xx_jbf_unpack_current_archive_record_b14_ops, pd);
}

void xx_jbf_free_archive_records_reading(Abstractformat *self, xx_archive_record_state *state)
{
    (void)self;
    xx_archive_record_state_free(state);
}
