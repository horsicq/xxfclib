#include "../../xx_archive_reader_common.h"
#include "../../xx_archive_unpack_helpers.h"
#include "../../xx_archive_reader_templates.h"
#include "../../xx_archive_record_helpers.h"
#include "../../xx_archive_name_policy.h"
#include "../../xx_format_io_helpers.h"
/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Zcmp compressed files (the Solaris "compressed file" wrapper).
 *
 *   header, 40 bytes, BIG-endian:
 *     0x00  u32  0x00000000, always
 *     0x04  4    ASCII "Zcmp"
 *     0x08  u64  1
 *     0x10  u64  1
 *     0x18  u64  uncompressed size of the payload
 *     0x20  u64  block size: the plaintext each block expands to, except the
 *                last one
 *
 *   seek index, (block_count + 1) * 8 bytes at 0x28, where
 *   block_count = ceil(uncompressed_size / block_size).  It is skipped, never
 *   read: the payload is walked by inflating, so the index is metadata rather
 *   than something this reader has to trust.
 *
 *   payload, from the end of the index to end of file: block_count complete
 *   zlib streams (RFC 1950 - two-byte header, deflate data, Adler-32) laid
 *   BACK TO BACK, each inflating to exactly block_size bytes except the last.
 *
 * TRAP - THERE ARE NO LENGTHS IN FRONT OF THE STREAMS.  A block ends where its
 * deflate data ends and the next one begins at the very next byte, so a
 * boundary can only be found by inflating and reading back how much input the
 * stream consumed.  Handing the whole payload to a one-shot zlib decoder stops
 * at the end of the first block and reports the first block's size as the
 * answer, which is why xx_zcmp_decode_memory exists.
 *
 * The container stores no member name, no timestamp and no method field: it
 * wraps exactly one unnamed stream.  The reference reader borrows the archive
 * file's own name; a device has none here, so the member is called "data".
 */

#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/formats/archive/zcmp/xx_zcmp.h"
#include "../../common/xx_format_options.h"

#include "xxfclib/algo/store/xx_store.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/strings/xx_string.h"
#include "xxfclib/algo/zcmp/xx_zcmp.h"

#include <stdio.h>
#include "xxfclib/data/xx_data.h"

#define XX_ZCMP_COPY_CHUNK (64 * 1024)

typedef struct xx_zcmp_member_s {
    char *name;
    int64_t header_offset;
    int64_t header_size;
    int64_t data_offset;
    int64_t compressed_size;
    int64_t uncompressed_size;
    uint32_t method;
    uint64_t timestamp;
    bool is_folder;
} xx_zcmp_member;

typedef struct xx_zcmp_stream_s {
    xx_zcmp_member *items;
    size_t count;
    size_t index;
    int64_t archive_size;
} xx_zcmp_stream;

static void xx_zcmp_vtable_destroy(Abstractformat *self);

/* ------------------------------------------------------------- helpers -- */

static bool xx_zcmp_read_at(Abstractformat *self, int64_t offset, uint8_t *buffer, size_t size)
{
    return xx_format_read_exact_abs(self ? self->device : NULL, offset, buffer, size, SIZE_MAX);
}

static bool xx_zcmp_range_within(int64_t total, int64_t offset, int64_t size)
{
    return offset >= 0 && size >= 0 && offset <= total && size <= total - offset;
}

/* Refuse anything that would escape the extraction directory. */
static bool xx_zcmp_path_safe(const char *name)
{
    return xx_archive_name_policy_ok(name, XX_NAME_LEGACY_SLASH_PARENT);
}

static void xx_zcmp_stream_free(void *pointer)
{
    XX_ARCHIVE_STREAM_FREE_BODY(xx_zcmp_stream)
}

/* Append a member, taking ownership of @p name. */
static bool xx_zcmp_add(xx_zcmp_stream *stream, const xx_zcmp_member *member)
{
    xx_zcmp_member *grown = (xx_zcmp_member *)xx_mem_realloc(stream->items, sizeof(*grown) * (stream->count + 1U));

    if (!grown) return false;
    stream->items = grown;
    stream->items[stream->count++] = *member;
    return true;
}

#define XX_ZCMP_HEADER_SIZE 40
#define XX_ZCMP_SIGNATURE_OFFSET 4
#define XX_ZCMP_SIGNATURE_SIZE 4
#define XX_ZCMP_UNCOMPRESSED_OFFSET 0x18
#define XX_ZCMP_BLOCKSIZE_OFFSET 0x20
#define XX_ZCMP_INDEX_ENTRY_SIZE 8
#define XX_ZCMP_MAX_BLOCKS 4000000
#define XX_ZCMP_MAX_OUTPUT 0x7fffffff
#define XX_ZCMP_MAX_DECODED (256 * 1024 * 1024)
#define XX_ZCMP_MAX_MEMBERS 1
#define XX_ZCMP_METHOD_ZLIB_BLOCKS 8U

/* Forward declarations: the parse and the decode
 * call into each other's helpers. */
static xx_zcmp_stream *xx_zcmp_parse(Abstractformat *self, xx_pd_struct *pd);
static bool xx_zcmp_decode(Abstractformat *self, const xx_zcmp_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd);

/* Sizes are 64-bit fields; the reference caps both at INT32_MAX. */
/* One wrapper, one payload, one member. */
/* The container names no method.  The number a listing should show is the
 * well-known deflate id, since every block is a zlib-wrapped deflate stream;
 * it is not a library enum. */

static xx_zcmp_stream *xx_zcmp_parse(Abstractformat *self, xx_pd_struct *pd)
{
    static const uint8_t signature[XX_ZCMP_SIGNATURE_SIZE] = {'Z', 'c', 'm', 'p'};
    xx_zcmp_stream *stream = NULL;
    xx_zcmp_member member;
    uint8_t header[XX_ZCMP_HEADER_SIZE];
    int64_t total;
    int64_t span;
    int64_t uncompressed;
    int64_t block_size;
    int64_t block_count;
    int64_t index_size;
    int64_t data_offset;
    int64_t compressed;
    char *name;

    if (!self || !self->device || self->base_address < 0) return NULL;
    /* One member, so the single cancellation check belongs here. */
    if (pd && xx_pd_is_stopped(pd)) return NULL;
    total = xx_io_total_size(self->device);
    if (total < self->base_address) return NULL;
    span = total - self->base_address;
    if (span < XX_ZCMP_HEADER_SIZE) return NULL;
    if (!xx_zcmp_read_at(self, self->base_address, header, sizeof(header))) {
        return NULL;
    }

    /* Four zero bytes then "Zcmp" is the searchable signature, and the two
     * u64 constants behind it are the rest of the gate.  They are fixed
     * version words, not free fields: without them any file that happens to
     * carry 00 00 00 00 "Zcmp" at its start - a plausible pattern in a
     * zero-padded table - would be parsed with attacker-chosen sizes, and the
     * size checks below are all that would stand between that and a bogus
     * member. */
    if (xx_data_get_u32(header, 4, 0, true) != 0U) return NULL;
    if (xx_rt_memcmp(header + XX_ZCMP_SIGNATURE_OFFSET, signature, XX_ZCMP_SIGNATURE_SIZE) != 0) {
        return NULL;
    }
    if (xx_data_get_u64(header + 8, 8, 0, true) != (uint64_t)1) return NULL;
    if (xx_data_get_u64(header + 16, 8, 0, true) != (uint64_t)1) return NULL;

    uncompressed = (int64_t)xx_data_get_u64(header + XX_ZCMP_UNCOMPRESSED_OFFSET, 8, 0, true);
    block_size = (int64_t)xx_data_get_u64(header + XX_ZCMP_BLOCKSIZE_OFFSET, 8, 0, true);
    if (uncompressed < 0 || uncompressed > XX_ZCMP_MAX_OUTPUT) return NULL;
    /* A zero block size would make the block count divide by zero and is not
     * something the writer emits. */
    if (block_size <= 0 || block_size > XX_ZCMP_MAX_OUTPUT) return NULL;

    block_count = (uncompressed + block_size - 1) / block_size;
    if (block_count < 0 || block_count > XX_ZCMP_MAX_BLOCKS) return NULL;

    /* The index is one entry per block plus a terminating entry.  It is
     * skipped rather than read, but its size still has to fit: a header
     * claiming an index larger than the file is the cheapest way to tell a
     * crafted 40 bytes from a real container. */
    index_size = (block_count + 1) * XX_ZCMP_INDEX_ENTRY_SIZE;
    if (!xx_zcmp_range_within(span, XX_ZCMP_HEADER_SIZE, index_size)) {
        return NULL;
    }
    data_offset = XX_ZCMP_HEADER_SIZE + index_size;
    compressed = span - data_offset;
    if (!xx_zcmp_range_within(span, data_offset, compressed)) return NULL;
    /* Blocks were promised but no payload follows them. */
    if (block_count > 0 && compressed <= 0) return NULL;

    stream = (xx_zcmp_stream *)xx_mem_alloc(sizeof(*stream));
    if (!stream) return NULL;
    xx_mem_zero(stream, sizeof(*stream));

    /* The container stores no name; the reference borrows the archive file's
     * own, which a device does not have. */
    name = xx_str_dup("data");
    if (!name) goto fail;

    xx_mem_zero(&member, sizeof(member));
    member.name = name;
    /* The header part covers the seek index too: it is metadata that is
     * deliberately skipped, not payload. */
    member.header_offset = self->base_address;
    member.header_size = data_offset;
    member.data_offset = self->base_address + data_offset;
    member.compressed_size = compressed;
    member.uncompressed_size = uncompressed;
    member.method = XX_ZCMP_METHOD_ZLIB_BLOCKS;
    /* No timestamp field exists anywhere in the container. */
    member.timestamp = 0U;
    member.is_folder = false;
    if (!xx_zcmp_add(stream, &member)) {
        xx_str_free(name);
        goto fail;
    }
    if (stream->count > (size_t)XX_ZCMP_MAX_MEMBERS) goto fail;

    /* The payload runs to EOF, so the container is the whole file. */
    stream->archive_size = span;
    return stream;

fail:
    xx_zcmp_stream_free(stream);
    return NULL;
}

static bool xx_zcmp_decode(Abstractformat *self, const xx_zcmp_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd)
{
    uint8_t *packed = NULL;
    uint8_t *plain = NULL;
    size_t packed_size;
    size_t plain_size;
    size_t written = 0U;

    *out = NULL;
    *out_size = 0U;
    if (!self || !member) return false;
    /* The container has no method field; the header's fixed constants assert
     * zlib blocks and nothing else.  A member carrying any other value did not
     * come from this parse and must not be copied out as stored bytes. */
    if (member->method != XX_ZCMP_METHOD_ZLIB_BLOCKS) return false;
    if (member->compressed_size < 0 || member->uncompressed_size < 0) {
        return false;
    }
    if ((uint64_t)member->uncompressed_size > (uint64_t)XX_ZCMP_MAX_DECODED || (uint64_t)member->compressed_size > (uint64_t)XX_ZCMP_MAX_DECODED) {
        return false;
    }
    if (pd && xx_pd_is_stopped(pd)) return false;

    plain_size = (size_t)member->uncompressed_size;
    packed_size = (size_t)member->compressed_size;
    if (plain_size == 0U) {
        /* A zero-length payload has zero blocks, so there is nothing to
         * inflate; the decoder would refuse a zero output capacity. */
        plain = (uint8_t *)xx_mem_alloc(1U);
        if (!plain) return false;
        *out = plain;
        *out_size = 0U;
        return true;
    }
    if (packed_size == 0U) return false;

    packed = (uint8_t *)xx_mem_alloc(packed_size);
    if (!packed) return false;
    if (!xx_zcmp_read_at(self, member->data_offset, packed, packed_size) || (pd && xx_pd_is_stopped(pd))) {
        xx_mem_free(packed);
        return false;
    }

    plain = (uint8_t *)xx_mem_alloc(plain_size);
    if (!plain) {
        xx_mem_free(packed);
        return false;
    }
    /* The declared size is the walk's terminator: the decoder consumes one
     * zlib stream after another until it has produced exactly this many bytes,
     * and fails if a stream ends early or the total overshoots.  Trailing
     * input after the last needed block is tolerated, as in the reference. */
    if (!xx_zcmp_decode_memory(packed, packed_size, plain, plain_size, &written) || written != plain_size) {
        xx_mem_free(packed);
        xx_mem_free(plain);
        return false;
    }
    xx_mem_free(packed);
    *out = plain;
    *out_size = written;
    return true;
}

/* ---------------------------------------------------------- lifecycle --- */

void xx_zcmp_init(xx_zcmp *archive, xx_io_device *device, int64_t base_address)
XX_ARCHIVE_INIT_BODY(archive, device, base_address, XX_ENDIAN_BIG, XX_FILE_TYPE_ZCMP,
    "application/x-zcmp", "z", xx_zcmp, archive->format.destroy = xx_zcmp_vtable_destroy;)

xx_zcmp *xx_zcmp_create(xx_io_device *device, int64_t base_address)
{
    xx_zcmp *archive = (xx_zcmp *)xx_mem_alloc(sizeof(*archive));

    if (!archive) return NULL;
    xx_zcmp_init(archive, device, base_address);
    return archive;
}

void xx_zcmp_destroy(xx_zcmp *archive)
XX_ARCHIVE_DESTROY_BODY(archive)

void xx_zcmp_free(xx_zcmp *archive)
XX_ARCHIVE_FREE_BODY(archive, xx_zcmp_destroy)

static void xx_zcmp_vtable_destroy(Abstractformat *self)
{
    xx_zcmp_destroy((xx_zcmp *)self);
}

/* -------------------------------------------------------------- format -- */

bool xx_zcmp_check_is_valid(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_VALID_BODY(xx_zcmp_stream, xx_zcmp_parse, xx_zcmp_stream_free)
}

bool xx_zcmp_handle_base_info(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_HANDLE_BASE_BODY(xx_zcmp, xx_zcmp_stream, xx_zcmp_parse, xx_zcmp_stream_free)
}

int64_t xx_zcmp_get_format_size(Abstractformat *self, xx_pd_struct *pd)
{
    return xx_archive_size_cached(self, pd, 0, true);
}

uint64_t xx_zcmp_get_number_of_archive_records(Abstractformat *self, xx_pd_struct *pd)
{
    if (!self || (!self->base_info_handled && !xx_format_handle_base_info(self, pd))) {
        return 0U;
    }
    return self->is_valid ? ((xx_zcmp *)self)->number_of_records : 0U;
}

/* ------------------------------------------------------------- records -- */

static bool xx_zcmp_set_record(xx_archive_record *record, const xx_zcmp_member *member)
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

xx_archive_record_state *xx_zcmp_create_archive_records_reading(Abstractformat *self, const xx_list_s *options, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_CREATE_BODY(xx_zcmp_stream, xx_zcmp_parse, xx_zcmp_stream_free, xx_zcmp_set_record)
}

const xx_archive_record *xx_zcmp_get_current_archive_record(Abstractformat *self, xx_archive_record_state *state)
{
    return self && state && state->format == self && state->has_record ? &state->current_record : NULL;
}

bool xx_zcmp_archive_record_move_to_next(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_NEXT_BODY(xx_zcmp_stream, xx_zcmp_set_record)
}

XX_ARCHIVE_DEFINE_DECODED_UNPACK_ADAPTERS(xx_zcmp_unpack_current_archive_record_b14, xx_zcmp_stream, xx_zcmp_member, xx_zcmp_decode, xx_zcmp_path_safe)
bool xx_zcmp_unpack_current_archive_record(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    return xx_archive_unpack_decoded_legacy(self, state, &xx_zcmp_unpack_current_archive_record_b14_ops, pd);
}

void xx_zcmp_free_archive_records_reading(Abstractformat *self, xx_archive_record_state *state)
{
    (void)self;
    xx_archive_record_state_free(state);
}
