#include "../../xx_archive_reader_common.h"
#include "../../xx_archive_unpack_helpers.h"
#include "../../xx_archive_reader_templates.h"
#include "../../xx_archive_record_helpers.h"
#include "../../xx_archive_name_policy.h"
#include "../../xx_format_io_helpers.h"
/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * TRC (TRCZip) archives.
 *
 *   header, 0x132 bytes, little-endian throughout:
 *     0x000  magic, 12 bytes: B0 B1 B2 'T' 'R' 'C' 'Z' 'i' 'p' B2 B1 B0
 *            the guard bytes are a palindrome around the ASCII tag
 *     0x00c  u16 version, must be 0x0210
 *     0x00e  u32 CRC of the decoded member
 *     0x012  u8  '*', a literal separator byte
 *     0x013  unused up to 0x032
 *     0x032  name, 13 bytes, DOS 8.3, NUL terminated, must not be empty
 *     0x043  i32 uncompressed size
 *     0x047  i32 compressed size
 *     0x04b  "!?TOMC?!", 8 bytes - a second magic in the middle of the
 *            header ("TOMC" is "CMOT" reversed, matching the house style
 *            of the outer palindrome)
 *     0x053  unused
 *     0x057  u32 second copy of the CRC at 0x00e, must agree
 *     0x05b  unused
 *     0x09f  i32 second copy of the uncompressed size at 0x043, must agree
 *     0x0a3  unused to 0x132
 *
 *   0x132  compressed payload, `compressed size` bytes
 *
 * The container holds exactly ONE member - there is no directory and no
 * count field - and that member is always PKWARE DCL ("implode") compressed;
 * no method field exists to say otherwise.
 *
 * False positives are cheap to rule out here: two independent magics 0x4b
 * bytes apart, a fixed version word, a literal '*' at 0x012, and two fields
 * that are each stored twice and must agree. Random data passing all of
 * those is not a realistic accident, which is why none of them should be
 * relaxed to "recover" a damaged file.
 */

#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/formats/archive/trc/xx_trc.h"
#include "../../common/xx_format_options.h"

#include "xxfclib/algo/store/xx_store.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/strings/xx_string.h"
#include "xxfclib/algo/dcl/xx_dcl.h"

#include <stdio.h>
#include "xxfclib/data/xx_data.h"

#define XX_TRC_COPY_CHUNK (64 * 1024)

typedef struct xx_trc_member_s {
    char *name;
    int64_t header_offset;
    int64_t header_size;
    int64_t data_offset;
    int64_t compressed_size;
    int64_t uncompressed_size;
    uint32_t method;
    uint64_t timestamp;
    bool is_folder;
} xx_trc_member;

typedef struct xx_trc_stream_s {
    xx_trc_member *items;
    size_t count;
    size_t index;
    int64_t archive_size;
} xx_trc_stream;

static void xx_trc_vtable_destroy(Abstractformat *self);

/* ------------------------------------------------------------- helpers -- */

static bool xx_trc_read_at(Abstractformat *self, int64_t offset, uint8_t *buffer, size_t size)
{
    return xx_format_read_exact_abs(self ? self->device : NULL, offset, buffer, size, SIZE_MAX);
}

static bool xx_trc_range_within(int64_t total, int64_t offset, int64_t size)
{
    return offset >= 0 && size >= 0 && offset <= total && size <= total - offset;
}

/* Refuse anything that would escape the extraction directory. */
static bool xx_trc_path_safe(const char *name)
{
    return xx_archive_name_policy_ok(name, XX_NAME_LEGACY_SLASH_PARENT);
}

static void xx_trc_stream_free(void *pointer)
{
    XX_ARCHIVE_STREAM_FREE_BODY(xx_trc_stream)
}

/* Append a member, taking ownership of @p name. */
static bool xx_trc_add(xx_trc_stream *stream, const xx_trc_member *member)
{
    xx_trc_member *grown = (xx_trc_member *)xx_mem_realloc(stream->items, sizeof(*grown) * (stream->count + 1U));

    if (!grown) return false;
    stream->items = grown;
    stream->items[stream->count++] = *member;
    return true;
}

#define XX_TRC_HEADER_SIZE 0x132
#define XX_TRC_NAME_OFFSET 0x32
#define XX_TRC_NAME_SIZE 13
#define XX_TRC_MAX_MEMBERS 1
#define XX_TRC_MAX_DECODED (256 * 1024 * 1024)
#define XX_TRC_VERSION 0x0210

/* Forward declarations: the parse and the decode
 * call into each other's helpers. */
static xx_trc_stream *xx_trc_parse(Abstractformat *self, xx_pd_struct *pd);
static bool xx_trc_decode(Abstractformat *self, const xx_trc_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd);

/* XX_TRC_VERSION is defined above, with the decode that switches on it. */
/* The container holds exactly one member; the cap exists so the shape of
 * this reader matches the others, not because a directory could grow. */

static xx_trc_stream *xx_trc_parse(Abstractformat *self, xx_pd_struct *pd)
{
    static const uint8_t magic[12] = {0xb0, 0xb1, 0xb2, 'T', 'R', 'C', 'Z', 'i', 'p', 0xb2, 0xb1, 0xb0};
    static const uint8_t inner_magic[8] = {'!', '?', 'T', 'O', 'M', 'C', '?', '!'};
    xx_trc_stream *stream = NULL;
    xx_trc_member member;
    uint8_t header[XX_TRC_HEADER_SIZE];
    char *name;
    size_t name_length = 0U;
    size_t index;
    int64_t total;
    int64_t span;
    int64_t compressed;
    int64_t uncompressed;
    uint32_t crc;

    if (!self || !self->device || self->base_address < 0) return NULL;
    total = xx_io_total_size(self->device);
    if (total < self->base_address) return NULL;
    span = total - self->base_address;
    if (span < XX_TRC_HEADER_SIZE) return NULL;
    if (!xx_trc_read_at(self, self->base_address, header, sizeof(header))) {
        return NULL;
    }

    /* The magic is a palindrome of guard bytes around "TRCZip"; the trailing
     * B2 B1 B0 is as much a part of it as the leading one. */
    if (xx_rt_memcmp(header, magic, sizeof(magic)) != 0) return NULL;
    if (xx_data_get_u16(header + 0x0c, 2, 0, false) != XX_TRC_VERSION) return NULL;
    /* A literal '*' separator - cheap, but it is a fixed byte and costs a
     * further 1-in-256 to hit by chance. */
    if (header[0x12] != (uint8_t)'*') return NULL;
    /* The second magic, 0x4b bytes into the header. Together with the first
     * one this is the format's real defence against a false positive: a
     * random 0x132 byte block matching twelve bytes at 0x00 and eight more at
     * 0x4b does not happen. Do not relax either to "repair" a damaged file. */
    if (xx_rt_memcmp(header + 0x4b, inner_magic, sizeof(inner_magic)) != 0) {
        return NULL;
    }

    /* The CRC and the uncompressed size are each written twice, far apart.
     * Both copies must agree - a mismatch means this is not a TRC header. */
    crc = xx_data_get_u32(header + 0x0e, 4, 0, false);
    if (xx_data_get_u32(header + 0x57, 4, 0, false) != crc) return NULL;

    /* Signed on purpose: these are i32 fields, and a top-bit-set value is a
     * corrupt field rather than a two-gigabyte member. */
    uncompressed = (int64_t)(int32_t)xx_data_get_u32(header + 0x43, 4, 0, false);
    compressed = (int64_t)(int32_t)xx_data_get_u32(header + 0x47, 4, 0, false);
    if (uncompressed < 0 || compressed < 0) return NULL;
    if ((int64_t)(int32_t)xx_data_get_u32(header + 0x9f, 4, 0, false) != uncompressed) {
        return NULL;
    }
    /* A payload running past EOF is a rejection, not a truncated read. */
    if (!xx_trc_range_within(span, XX_TRC_HEADER_SIZE, compressed)) {
        return NULL;
    }

    /* A DOS 8.3 name in a 13 byte field: it must be NUL terminated inside the
     * field and must not be empty. A field filled edge to edge with text is
     * the signature of misparsed data. */
    while (name_length < (size_t)XX_TRC_NAME_SIZE && header[XX_TRC_NAME_OFFSET + name_length] != 0U) {
        uint8_t byte = header[XX_TRC_NAME_OFFSET + name_length];
        /* The field is a plain DOS filename; nothing outside printable ASCII
         * belongs in it. */
        if (byte < 0x20U || byte > 0x7EU) return NULL;
        ++name_length;
    }
    if (name_length == 0U || name_length >= (size_t)XX_TRC_NAME_SIZE) {
        return NULL;
    }

    stream = (xx_trc_stream *)xx_mem_alloc(sizeof(*stream));
    if (!stream) return NULL;
    xx_mem_zero(stream, sizeof(*stream));

    if (pd && xx_pd_is_stopped(pd)) goto fail;

    name = (char *)xx_mem_alloc(name_length + 1U);
    if (!name) goto fail;
    for (index = 0U; index < name_length; ++index) {
        name[index] = (char)header[XX_TRC_NAME_OFFSET + index];
    }
    name[name_length] = '\0';
    if (!xx_trc_path_safe(name)) {
        xx_str_free(name);
        goto fail;
    }

    xx_mem_zero(&member, sizeof(member));
    member.name = name;
    member.header_offset = self->base_address;
    member.header_size = XX_TRC_HEADER_SIZE;
    member.data_offset = self->base_address + XX_TRC_HEADER_SIZE;
    member.compressed_size = compressed;
    member.uncompressed_size = uncompressed;
    /* No per-member method field exists; the version word is the only value
     * the container itself supplies, and decode maps it to DCL implode. */
    member.method = (uint32_t)XX_TRC_VERSION;
    if (!xx_trc_add(stream, &member)) {
        xx_str_free(name);
        goto fail;
    }
    if (stream->count != (size_t)XX_TRC_MAX_MEMBERS) goto fail;

    /* The archive ends where its one payload ends, not at EOF: anything after
     * that is an overlay and does not belong to this format. */
    stream->archive_size = XX_TRC_HEADER_SIZE + compressed;
    return stream;

fail:
    xx_trc_stream_free(stream);
    return NULL;
}

/* A container-supplied uncompressed size is attacker controlled; refuse an
 * absurd allocation instead of attempting it. */
/* Declared here rather than with the parse constants below because decode is
 * emitted first and switches on it. */

/* Every member is PKWARE DCL imploded. The container has no per-member
 * method field, so parse stores the header's version word - the only
 * container-supplied discriminator there is - and this switch is the one
 * place that maps it onto a decoder. */
static bool xx_trc_decode(Abstractformat *self, const xx_trc_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd)
{
    uint8_t *input;
    uint8_t *output;
    size_t written = 0U;

    *out = NULL;
    *out_size = 0U;
    if (!self || !member) return false;
    if (pd && xx_pd_is_stopped(pd)) return false;
    /* An unknown version must not silently fall through to "stored": that
     * would hand the caller compressed bytes dressed up as data. */
    if (member->method != XX_TRC_VERSION) return false;
    if (member->compressed_size < 0 || member->uncompressed_size < 0) {
        return false;
    }
    if (member->uncompressed_size > XX_TRC_MAX_DECODED) return false;
    if ((uint64_t)member->compressed_size > (uint64_t)SIZE_MAX) return false;

    if (member->uncompressed_size == 0) {
        /* An empty member decodes to nothing; there is no stream to run. */
        output = (uint8_t *)xx_mem_alloc(1U);
        if (!output) return false;
        *out = output;
        *out_size = 0U;
        return true;
    }
    if (member->compressed_size == 0) return false;

    input = (uint8_t *)xx_mem_alloc((size_t)member->compressed_size);
    if (!input) return false;
    if (!xx_trc_read_at(self, member->data_offset, input, (size_t)member->compressed_size)) {
        xx_mem_free(input);
        return false;
    }
    if (pd && xx_pd_is_stopped(pd)) {
        xx_mem_free(input);
        return false;
    }

    output = (uint8_t *)xx_mem_alloc((size_t)member->uncompressed_size);
    if (!output) {
        xx_mem_free(input);
        return false;
    }
    if (!xx_dcl_decode_memory(input, (size_t)member->compressed_size, output, (size_t)member->uncompressed_size, &written)) {
        xx_mem_free(input);
        xx_mem_free(output);
        return false;
    }
    xx_mem_free(input);
    /* Short output is a failure, never a success with fewer bytes: a caller
     * cannot tell a truncated member from a genuinely small one. */
    if (written != (size_t)member->uncompressed_size) {
        xx_mem_free(output);
        return false;
    }
    *out = output;
    *out_size = written;
    return true;
}

/* ---------------------------------------------------------- lifecycle --- */

void xx_trc_init(xx_trc *archive, xx_io_device *device, int64_t base_address)
XX_ARCHIVE_INIT_BODY(archive, device, base_address, XX_ENDIAN_LITTLE, XX_FILE_TYPE_TRC,
    "application/x-apricot-image", "trc", xx_trc, archive->format.destroy = xx_trc_vtable_destroy;)

xx_trc *xx_trc_create(xx_io_device *device, int64_t base_address)
{
    xx_trc *archive = (xx_trc *)xx_mem_alloc(sizeof(*archive));

    if (!archive) return NULL;
    xx_trc_init(archive, device, base_address);
    return archive;
}

void xx_trc_destroy(xx_trc *archive)
XX_ARCHIVE_DESTROY_BODY(archive)

void xx_trc_free(xx_trc *archive)
XX_ARCHIVE_FREE_BODY(archive, xx_trc_destroy)

static void xx_trc_vtable_destroy(Abstractformat *self)
{
    xx_trc_destroy((xx_trc *)self);
}

/* -------------------------------------------------------------- format -- */

bool xx_trc_check_is_valid(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_VALID_BODY(xx_trc_stream, xx_trc_parse, xx_trc_stream_free)
}

bool xx_trc_handle_base_info(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_HANDLE_BASE_BODY(xx_trc, xx_trc_stream, xx_trc_parse, xx_trc_stream_free)
}

int64_t xx_trc_get_format_size(Abstractformat *self, xx_pd_struct *pd)
{
    return xx_archive_size_cached(self, pd, 0, true);
}

uint64_t xx_trc_get_number_of_archive_records(Abstractformat *self, xx_pd_struct *pd)
{
    if (!self || (!self->base_info_handled && !xx_format_handle_base_info(self, pd))) {
        return 0U;
    }
    return self->is_valid ? ((xx_trc *)self)->number_of_records : 0U;
}

/* ------------------------------------------------------------- records -- */

static bool xx_trc_set_record(xx_archive_record *record, const xx_trc_member *member)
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

xx_archive_record_state *xx_trc_create_archive_records_reading(Abstractformat *self, const xx_list_s *options, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_CREATE_BODY(xx_trc_stream, xx_trc_parse, xx_trc_stream_free, xx_trc_set_record)
}

const xx_archive_record *xx_trc_get_current_archive_record(Abstractformat *self, xx_archive_record_state *state)
{
    return self && state && state->format == self && state->has_record ? &state->current_record : NULL;
}

bool xx_trc_archive_record_move_to_next(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_NEXT_BODY(xx_trc_stream, xx_trc_set_record)
}

XX_ARCHIVE_DEFINE_DECODED_UNPACK_ADAPTERS(xx_trc_unpack_current_archive_record_b14, xx_trc_stream, xx_trc_member, xx_trc_decode, xx_trc_path_safe)
bool xx_trc_unpack_current_archive_record(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    return xx_archive_unpack_decoded_legacy(self, state, &xx_trc_unpack_current_archive_record_b14_ops, pd);
}

void xx_trc_free_archive_records_reading(Abstractformat *self, xx_archive_record_state *state)
{
    (void)self;
    xx_archive_record_state_free(state);
}
