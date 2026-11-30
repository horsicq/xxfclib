#include "../../xx_archive_reader_common.h"
#include "../../xx_archive_unpack_helpers.h"
#include "../../xx_archive_reader_templates.h"
#include "../../xx_archive_record_helpers.h"
#include "../../xx_archive_names.h"
#include "../../xx_archive_name_policy.h"
#include "../../xx_format_io_helpers.h"
/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * ACT Apricot disk images (".dsk").  Ported from XArchive's
 * diskimages/xapricotimage.cpp together with the Apricot half of its
 * Algos/xdiskimagedecoder.cpp, and cross-checked against the reference reader's Apricot handler
 * (class fcb, VMT 006137a8).
 *
 *   preamble, 0x80 bytes at offset 0, opening with the 22-byte ASCII
 *   signature "ACT Apricot disk image".
 *
 *   then a chain of chunks, each a 16-byte header plus its data:
 *     +0x00  2  u16 LE   kind; 0..3, only kind 1 carries image bytes
 *     +0x02  2  u16 LE   tag, always 0xe31d
 *     +0x04  2  u16 LE   subtype: 0x9e90 literal, 0x3e5a run
 *     +0x06  2  u16 LE   header length, >= 16; the excess is skipped
 *     +0x08  4  u32 LE   data length
 *     +0x0c  4           unused
 *
 *   a literal chunk's data is up to 512 image bytes verbatim.  A run chunk's
 *   data is exactly 3 bytes: a u16 LE repeat count of at most 512 and the
 *   byte to repeat.  Chunks of any other kind are skipped over by their data
 *   length.  The image is the concatenation of what kind-1 chunks produce.
 *
 * The container therefore holds exactly one member: the decoded image, named
 * "image.img".  Recognition is the 22-byte signature plus a complete walk of
 * the chunk chain -- every chunk must be well formed, stay inside the file,
 * and the chain must yield a non-empty image.  That walk is also how the
 * reader learns the uncompressed size, since the format never records one.
 *
 * The chunk walk runs over an in-memory copy of the file, so the input is
 * capped at 64 MB; real images are well under 1 MB.
 *
 * All 3 corpus samples in F:\ARC\ARC\APRICOT parse and decode.
 */

#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/formats/filesystem/apricot/xx_apricot.h"
#include "../../common/xx_format_options.h"

#include "xxfclib/algo/store/xx_store.h"
#include "xxfclib/io/xx_io.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/strings/xx_string.h"

#include <stdio.h>
#include "xxfclib/data/xx_data.h"

#ifdef APRICOT
#define XX_APRICOT_FILE_TYPE XX_FILE_TYPE_APRICOT
#else
#define XX_APRICOT_FILE_TYPE XX_FILE_TYPE_UNKNOWN
#endif

#define XX_APRICOT_METHOD_RLE 20U
#define XX_APRICOT_SIGNATURE_SIZE 22
#define XX_APRICOT_PREAMBLE 0x80
#define XX_APRICOT_CHUNK_HEADER 16
#define XX_APRICOT_TAG 0xe31dU
#define XX_APRICOT_LITERAL 0x9e90U
#define XX_APRICOT_RUN 0x3e5aU
#define XX_APRICOT_MAX_CHUNK 512
/* The walk needs the whole packed image in memory; real ones are well under
 * 1 MB, so this ceiling only exists to keep a bogus file from asking for an
 * unbounded allocation. */
#define XX_APRICOT_MAX_INPUT (64 * 1024 * 1024)
#define XX_APRICOT_MAX_OUTPUT 0x7fffffff

typedef struct xx_apricot_member_s {
    char *name;
    int64_t header_offset;
    int64_t header_size;
    int64_t data_offset;
    int64_t packed_size;
    uint64_t unpacked_size;
    uint32_t crc32;
    uint32_t method;
    bool has_crc;
    bool is_folder;
} xx_apricot_member;

typedef struct xx_apricot_stream_s {
    xx_apricot_member *items;
    size_t count;
    size_t capacity;
    size_t index;
    int64_t archive_size;
} xx_apricot_stream;

static void xx_apricot_vtable_destroy(Abstractformat *self);

/* ------------------------------------------------------------- helpers -- */

static bool xx_apricot_read_at(Abstractformat *self, int64_t offset, uint8_t *buffer, size_t size)
{
    return self && xx_format_read_exact_abs(self->device, offset, buffer, size, SIZE_MAX);
}

/* Refuse anything that would escape the extraction directory. */
static bool xx_apricot_path_safe(const char *path)
{
    return xx_archive_name_policy_ok(path, XX_NAME_LEGACY_SLASH_COMPONENTS);
}

/* Build a filesystem-safe name from raw 8-bit bytes.  Backslashes become
 * path separators, everything a filesystem would object to becomes '_'. */
static XXFC_MAYBE_UNUSED char *xx_apricot_make_name(const uint8_t *raw, size_t size, bool keep_path)
{
    return xx_archive_ascii_member_name(raw, size, keep_path);
}

static void xx_apricot_stream_free(void *pointer)
{
    XX_ARCHIVE_STREAM_FREE_BODY(xx_apricot_stream)
}

/* Grow the member vector one entry at a time.  The caller has already bounded
 * the member count against the real file size, so this cannot be driven to an
 * unbounded allocation by a small header. */
static bool xx_apricot_add(xx_apricot_stream *stream, const xx_apricot_member *member)
{
    if (!stream || !member) return false;
    if (stream->count == stream->capacity) {
        size_t wanted = stream->capacity ? stream->capacity * 2U : 16U;
        xx_apricot_member *grown;
        if (wanted > SIZE_MAX / sizeof(*grown)) return false;
        grown = (xx_apricot_member *)xx_mem_realloc(stream->items, wanted * sizeof(*grown));
        if (!grown) return false;
        stream->items = grown;
        stream->capacity = wanted;
    }
    stream->items[stream->count++] = *member;
    return true;
}

/* One pass over the chunk chain.  With output == NULL nothing is produced and
 * only the length is accumulated -- that is how the reader learns the size it
 * has to declare, since the format never records one.  Every chunk field is
 * bounded against the buffer before it is used. */
static bool xx_apricot_walk(const uint8_t *data, size_t size, uint8_t *output, size_t output_size, int64_t *produced, xx_pd_struct *pd)
{
    int64_t cursor = XX_APRICOT_PREAMBLE;
    int64_t total = 0;

    if (!data || (int64_t)size < XX_APRICOT_PREAMBLE) return false;
    while ((int64_t)size - cursor >= XX_APRICOT_CHUNK_HEADER) {
        const uint8_t *head = data + (size_t)cursor;
        uint32_t kind = xx_data_get_u16(head, 2, 0, false);
        uint32_t tag = xx_data_get_u16(head + 2, 2, 0, false);
        uint32_t subtype = xx_data_get_u16(head + 4, 2, 0, false);
        uint32_t header_length = xx_data_get_u16(head + 6, 2, 0, false);
        int64_t data_length = (int64_t)(int32_t)xx_data_get_u32(head + 8, 4, 0, false);

        if (pd && xx_pd_is_stopped(pd)) return false;
        if (tag != XX_APRICOT_TAG || kind > 3U || header_length < XX_APRICOT_CHUNK_HEADER || data_length < 0) {
            return false;
        }
        cursor += header_length;
        if (cursor > (int64_t)size) return false;

        if (kind != 1U) {
            /* Not image data; skip the payload, bounded like any other. */
            if (data_length > (int64_t)size - cursor) return false;
            cursor += data_length;
            continue;
        }
        if (subtype == XX_APRICOT_LITERAL) {
            if (data_length > XX_APRICOT_MAX_CHUNK || data_length > (int64_t)size - cursor) {
                return false;
            }
            if (output) {
                if ((uint64_t)total + (uint64_t)data_length > output_size) {
                    return false;
                }
                xx_mem_copy(output + total, data + cursor, (size_t)data_length);
            }
            total += data_length;
            cursor += data_length;
        } else if (subtype == XX_APRICOT_RUN) {
            int64_t count;
            if (data_length != 3 || (int64_t)size - cursor < 3) return false;
            count = (int64_t)xx_data_get_u16(data + cursor, 2, 0, false);
            if (count > XX_APRICOT_MAX_CHUNK) return false;
            if (output) {
                if ((uint64_t)total + (uint64_t)count > output_size) {
                    return false;
                }
                xx_rt_memset(output + total, data[cursor + 2], (size_t)count);
            }
            total += count;
            cursor += 3;
        } else {
            return false;
        }
        if (total > XX_APRICOT_MAX_OUTPUT) return false;
    }
    if (total <= 0) return false;
    if (produced) *produced = total;
    return true;
}

/* Read the packed image whole so the chunk chain can be walked. */
static uint8_t *xx_apricot_load(Abstractformat *self, int64_t span)
{
    uint8_t *data;

    if (span <= 0 || span > XX_APRICOT_MAX_INPUT) return NULL;
    data = (uint8_t *)xx_mem_alloc((size_t)span);
    if (!data) return NULL;
    if (!xx_apricot_read_at(self, self->base_address, data, (size_t)span)) {
        xx_mem_free(data);
        return NULL;
    }
    return data;
}

/* --------------------------------------------------------------- parse -- */

static xx_apricot_stream *xx_apricot_parse(Abstractformat *self, xx_pd_struct *pd)
{
    xx_apricot_stream *stream = NULL;
    uint8_t *data = NULL;
    xx_apricot_member member;
    int64_t total;
    int64_t span;
    int64_t produced = 0;

    if (!self || !self->device || self->base_address < 0) return NULL;
    if (pd && xx_pd_is_stopped(pd)) return NULL;
    total = xx_io_total_size(self->device);
    if (total < self->base_address) return NULL;
    span = total - self->base_address;
    if (span <= XX_APRICOT_PREAMBLE || span > XX_APRICOT_MAX_INPUT) {
        return NULL;
    }

    data = xx_apricot_load(self, span);
    if (!data) return NULL;
    if (xx_rt_memcmp(data, "ACT Apricot disk image", XX_APRICOT_SIGNATURE_SIZE) != 0) {
        goto fail;
    }
    /* The signature alone would accept a truncated or spliced image; the
     * complete chunk walk is what actually proves the file, and it is also
     * the only way to learn the decoded size. */
    if (!xx_apricot_walk(data, (size_t)span, NULL, 0U, &produced, pd)) {
        goto fail;
    }

    stream = (xx_apricot_stream *)xx_mem_alloc(sizeof(*stream));
    if (!stream) goto fail;
    xx_mem_zero(stream, sizeof(*stream));

    xx_mem_zero(&member, sizeof(member));
    member.name = xx_str_dup("image.img");
    if (!member.name) goto fail;
    member.header_offset = self->base_address;
    member.header_size = XX_APRICOT_PREAMBLE;
    member.data_offset = self->base_address;
    member.packed_size = span;
    member.unpacked_size = (uint64_t)produced;
    member.method = XX_APRICOT_METHOD_RLE;
    if (!xx_apricot_add(stream, &member)) {
        xx_str_free(member.name);
        goto fail;
    }

    xx_mem_free(data);
    stream->archive_size = span;
    return stream;

fail:
    if (data) xx_mem_free(data);
    xx_apricot_stream_free(stream);
    return NULL;
}

/* Replay the chunk chain into a buffer of the size the measuring pass found.
 * A second walk that produces a different length means the two passes
 * disagreed, which is an error rather than something to publish. */
static bool xx_apricot_decode(Abstractformat *self, const xx_apricot_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd)
{
    uint8_t *data;
    uint8_t *plain;
    int64_t produced = 0;

    *out = NULL;
    *out_size = 0U;
    if (!self || !member || member->packed_size <= 0) return false;
    if (pd && xx_pd_is_stopped(pd)) return false;
    if (member->unpacked_size == 0U || member->unpacked_size > (uint64_t)XX_APRICOT_MAX_OUTPUT) {
        return false;
    }
    data = xx_apricot_load(self, member->packed_size);
    if (!data) return false;
    plain = (uint8_t *)xx_mem_alloc((size_t)member->unpacked_size);
    if (!plain) {
        xx_mem_free(data);
        return false;
    }
    if (!xx_apricot_walk(data, (size_t)member->packed_size, plain, (size_t)member->unpacked_size, &produced, pd) || (uint64_t)produced != member->unpacked_size) {
        xx_mem_free(data);
        xx_mem_free(plain);
        return false;
    }
    xx_mem_free(data);
    *out = plain;
    *out_size = (size_t)produced;
    return true;
}

/* ---------------------------------------------------------- lifecycle --- */

void xx_apricot_init(xx_apricot *archive, xx_io_device *device, int64_t base_address)
XX_ARCHIVE_INIT_BODY(archive, device, base_address, XX_ENDIAN_LITTLE, XX_APRICOT_FILE_TYPE,
    "application/x-apricot-image", "dsk", xx_apricot, archive->format.destroy = xx_apricot_vtable_destroy;)

xx_apricot *xx_apricot_create(xx_io_device *device, int64_t base_address)
{
    xx_apricot *archive = (xx_apricot *)xx_mem_alloc(sizeof(*archive));

    if (!archive) return NULL;
    xx_apricot_init(archive, device, base_address);
    return archive;
}

void xx_apricot_destroy(xx_apricot *archive)
XX_ARCHIVE_DESTROY_BODY(archive)

void xx_apricot_free(xx_apricot *archive)
{
    if (!archive) return;
    xx_apricot_destroy(archive);
    xx_mem_free(archive);
}

static void xx_apricot_vtable_destroy(Abstractformat *self)
{
    xx_apricot_destroy((xx_apricot *)self);
}

/* -------------------------------------------------------------- format -- */

bool xx_apricot_check_is_valid(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_VALID_BODY(xx_apricot_stream, xx_apricot_parse, xx_apricot_stream_free)
}

bool xx_apricot_handle_base_info(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_HANDLE_BASE_BODY(xx_apricot, xx_apricot_stream, xx_apricot_parse, xx_apricot_stream_free)
}

int64_t xx_apricot_get_format_size(Abstractformat *self, xx_pd_struct *pd)
{
    return xx_archive_size_cached(self, pd, 0, true);
}

uint64_t xx_apricot_get_number_of_archive_records(Abstractformat *self, xx_pd_struct *pd)
{
    if (!self || (!self->base_info_handled && !xx_format_handle_base_info(self, pd))) {
        return 0U;
    }
    return self->is_valid ? ((xx_apricot *)self)->number_of_records : 0U;
}

/* ------------------------------------------------------------- records -- */

static bool xx_apricot_set_record(xx_archive_record *record, const xx_apricot_member *member)
{
    const xx_archive_record_fields fields = {
        member->name,
        member->header_offset, member->header_size, member->data_offset,
        member->packed_size,
        member->unpacked_size,
        member->method,
        0U, member->crc32, member->is_folder, member->has_crc
    };
    return xx_archive_record_from_fields(record, &fields, XX_RECORD_CRC);
}

xx_archive_record_state *xx_apricot_create_archive_records_reading(Abstractformat *self, const xx_list_s *options, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_CREATE_BODY(xx_apricot_stream, xx_apricot_parse, xx_apricot_stream_free, xx_apricot_set_record)
}

const xx_archive_record *xx_apricot_get_current_archive_record(Abstractformat *self, xx_archive_record_state *state)
{
    return self && state && state->format == self && state->has_record ? &state->current_record : NULL;
}

bool xx_apricot_archive_record_move_to_next(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_NEXT_BODY(xx_apricot_stream, xx_apricot_set_record)
}

XX_ARCHIVE_DEFINE_DECODED_UNPACK_ADAPTERS(xx_apricot_unpack_current_archive_record_b14, xx_apricot_stream, xx_apricot_member, xx_apricot_decode, xx_apricot_path_safe)
bool xx_apricot_unpack_current_archive_record(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    return xx_archive_unpack_decoded_legacy(self, state, &xx_apricot_unpack_current_archive_record_b14_ops, pd);
}

void xx_apricot_free_archive_records_reading(Abstractformat *self, xx_archive_record_state *state)
{
    (void)self;
    xx_archive_record_state_free(state);
}
