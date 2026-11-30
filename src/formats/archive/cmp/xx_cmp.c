#include "../../xx_archive_reader_common.h"
#include "../../xx_archive_unpack_helpers.h"
#include "../../xx_archive_reader_templates.h"
#include "../../xx_archive_record_helpers.h"
#include "../../xx_archive_name_policy.h"
#include "../../xx_format_io_helpers.h"
/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Single-member ".CMP" containers, the shape used by (among others)
 * Adaptec and Cheyenne install media.
 *
 *   header, 0x3d bytes at offset 0:
 *     0x00  u16 LE   0x007f, the container magic
 *     0x02  u16 LE   0x003d, the header size - must match the real one
 *     0x04  u16 LE   compression method, 1 or 2
 *     0x06  8 bytes  unconstrained
 *     0x0e  u16 LE   container variant; 9 is the old shape, 11 the newer one
 *     0x10  0x18     unconstrained
 *     0x28  15       original name, NUL terminated inside the field
 *     0x37  u16 LE   0x1000, the block size the LZW codec frames on
 *     0x39  u32 LE   uncompressed size
 *
 *   payload: 0x3d to end-of-file, one stream.
 *
 * Method 1 is the framed LZW/stored codec. Method 2 covers TWO different
 * codecs: the original 9-bit LZSS, and - in the newer container variant - a
 * PKWARE Data Compression Library "implode" stream. The payload names itself,
 * because a DCL stream opens with a literal mode of 0 or 1 followed by a
 * dictionary size of 4, 5 or 6, and no old-LZSS member in the reference set
 * begins with such a pair (the closest starts 00 00, and a zero dictionary
 * size is not a legal DCL header). The stream decides, not the variant word:
 * the variant is recorded for reporting only.
 */

#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/formats/archive/cmp/xx_cmp.h"
#include "../../common/xx_format_options.h"

#include "xxfclib/algo/store/xx_store.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/strings/xx_string.h"
#include "xxfclib/algo/cmp/xx_cmp.h"
#include "xxfclib/algo/dcl/xx_dcl.h"

#include <stdio.h>
#include "xxfclib/data/xx_data.h"

#define XX_CMP_COPY_CHUNK (64 * 1024)

typedef struct xx_cmp_member_s {
    char *name;
    int64_t header_offset;
    int64_t header_size;
    int64_t data_offset;
    int64_t compressed_size;
    int64_t uncompressed_size;
    uint32_t method;
    uint64_t timestamp;
    bool is_folder;
} xx_cmp_member;

typedef struct xx_cmp_stream_s {
    xx_cmp_member *items;
    size_t count;
    size_t index;
    int64_t archive_size;
} xx_cmp_stream;

static void xx_cmp_vtable_destroy(Abstractformat *self);

/* ------------------------------------------------------------- helpers -- */

static bool xx_cmp_read_at(Abstractformat *self, int64_t offset, uint8_t *buffer, size_t size)
{
    return xx_format_read_exact_abs(self ? self->device : NULL, offset, buffer, size, SIZE_MAX);
}

static bool xx_cmp_range_within(int64_t total, int64_t offset, int64_t size)
{
    return offset >= 0 && size >= 0 && offset <= total && size <= total - offset;
}

/* Refuse anything that would escape the extraction directory. */
static bool xx_cmp_path_safe(const char *name)
{
    return xx_archive_name_policy_ok(name, XX_NAME_LEGACY_SLASH_PARENT);
}

static void xx_cmp_stream_free(void *pointer)
{
    XX_ARCHIVE_STREAM_FREE_BODY(xx_cmp_stream)
}

/* Append a member, taking ownership of @p name. */
static bool xx_cmp_add(xx_cmp_stream *stream, const xx_cmp_member *member)
{
    xx_cmp_member *grown = (xx_cmp_member *)xx_mem_realloc(stream->items, sizeof(*grown) * (stream->count + 1U));

    if (!grown) return false;
    stream->items = grown;
    stream->items[stream->count++] = *member;
    return true;
}

#define XX_CMP_MAGIC 0x007fU
#define XX_CMP_VARIANT_OFFSET 0x0e
#define XX_CMP_SIZE_OFFSET 0x39
#define XX_CMP_HEADER_SIZE 0x3d
#define XX_CMP_NAME_OFFSET 0x28
#define XX_CMP_NAME_SIZE 15
#define XX_CMP_BLOCK_SIZE_OFFSET 0x37
#define XX_CMP_BLOCK_SIZE 0x1000U
#define XX_CMP_METHOD_LZW 1U
#define XX_CMP_METHOD_LZSS 2U
#define XX_CMP_DCL_HEADER_SIZE 2
#define XX_CMP_DCL_MAX_LITERALMODE 1U
#define XX_CMP_DCL_MIN_DICTBITS 4U
#define XX_CMP_DCL_MAX_DICTBITS 6U
#define XX_CMP_MAX_MEMBERS 1
#define XX_CMP_MAX_DECODED ((int64_t)0x10000000)

/* Forward declarations: the parse and the decode
 * call into each other's helpers. */
static xx_cmp_stream *xx_cmp_parse(Abstractformat *self, xx_pd_struct *pd);
static bool xx_cmp_looks_like_dcl(const uint8_t *input, size_t input_size);
static bool xx_cmp_decode(Abstractformat *self, const xx_cmp_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd);

static xx_cmp_stream *xx_cmp_parse(Abstractformat *self, xx_pd_struct *pd)
{
    xx_cmp_stream *stream;
    xx_cmp_member member;
    uint8_t header[XX_CMP_HEADER_SIZE];
    int64_t total;
    int64_t span;
    int64_t compressed_size;
    int64_t uncompressed_size;
    uint32_t raw;
    uint32_t method;
    uint32_t name_length;
    uint32_t index;
    char *name = NULL;

    if (!self || !self->device || self->base_address < 0) return NULL;
    total = xx_io_total_size(self->device);
    if (total < self->base_address) return NULL;
    span = total - self->base_address;
    /* The payload runs to EOF, so a file that is exactly the header holds no
     * member. */
    if (span <= (int64_t)XX_CMP_HEADER_SIZE) return NULL;
    if (pd && xx_pd_is_stopped(pd)) return NULL;
    if (!xx_cmp_read_at(self, self->base_address, header, sizeof(header))) return NULL;

    /* The container has no text magic at all: 0x007f is only two bytes, so on
     * its own it would match roughly one file in 65536. What makes the
     * recognition safe is that FOUR fixed values must agree at once - the
     * magic, the header size echoed at 0x02, the method being 1 or 2, and the
     * block size 0x1000 at 0x37 - plus a printable NUL-terminated name in the
     * fixed field. Dropping any one of them, particularly the block-size
     * word, turns this into a format that matches noise. */
    if (xx_data_get_u16(header, 2, 0, false) != XX_CMP_MAGIC) return NULL;
    /* The header size is stored as well as fixed; a container that disagrees
     * with itself is not this format. */
    if (xx_data_get_u16(header + 2, 2, 0, false) != (uint16_t)XX_CMP_HEADER_SIZE) return NULL;
    method = (uint32_t)xx_data_get_u16(header + 4, 2, 0, false);
    if (method != XX_CMP_METHOD_LZW && method != XX_CMP_METHOD_LZSS) {
        return NULL;
    }
    if (xx_data_get_u16(header + XX_CMP_BLOCK_SIZE_OFFSET, 2, 0, false) != (uint16_t)XX_CMP_BLOCK_SIZE) {
        return NULL;
    }

    /* The reference reads the size as a signed 32-bit value and requires it
     * positive, so the top bit set is a rejection rather than a two-gigabyte
     * member. */
    raw = xx_data_get_u32(header + XX_CMP_SIZE_OFFSET, 4, 0, false);
    if (raw > 0x7fffffffU) return NULL;
    uncompressed_size = (int64_t)raw;
    if (uncompressed_size <= 0) return NULL;
    if (uncompressed_size > XX_CMP_MAX_DECODED) return NULL;

    /* The name occupies a fixed 15-byte field and is NUL terminated inside
     * it; a field with no NUL simply uses all 15 bytes. */
    name_length = 0U;
    while (name_length < (uint32_t)XX_CMP_NAME_SIZE && header[XX_CMP_NAME_OFFSET + name_length] != 0U) {
        ++name_length;
    }
    /* An empty name field is a rejection: every real container names its one
     * member, and an all-zero field is exactly what a coincidental 0x007f
     * match looks like. */
    if (name_length == 0U) return NULL;
    for (index = 0U; index < name_length; ++index) {
        /* Control bytes are a rejection. Bytes above 0x7e are accepted: the
         * names are DOS OEM text, where accented characters are ordinary. */
        if (header[XX_CMP_NAME_OFFSET + index] < 0x20U) return NULL;
    }

    compressed_size = span - (int64_t)XX_CMP_HEADER_SIZE;

    stream = (xx_cmp_stream *)xx_mem_alloc(sizeof(*stream));
    if (!stream) return NULL;
    xx_mem_zero(stream, sizeof(*stream));

    if (!xx_cmp_range_within(span, (int64_t)XX_CMP_HEADER_SIZE, compressed_size)) {
        goto fail;
    }
    if (stream->count >= (size_t)XX_CMP_MAX_MEMBERS) goto fail;

    name = (char *)xx_mem_alloc((size_t)name_length + 1U);
    if (!name) goto fail;
    xx_rt_memcpy(name, header + XX_CMP_NAME_OFFSET, (size_t)name_length);
    name[name_length] = '\0';

    xx_mem_zero(&member, sizeof(member));
    member.name = name;
    member.header_offset = self->base_address;
    member.header_size = (int64_t)XX_CMP_HEADER_SIZE;
    member.data_offset = self->base_address + (int64_t)XX_CMP_HEADER_SIZE;
    member.compressed_size = compressed_size;
    member.uncompressed_size = uncompressed_size;
    /* The container's own number, not a library enum. Method 2's split into
     * old LZSS and DCL is decided from the stream inside decode, which is the
     * only place that mapping belongs. */
    member.method = method;
    /* The container stores no timestamp. */
    member.timestamp = 0U;
    member.is_folder = false;

    if (!xx_cmp_add(stream, &member)) goto fail;
    name = NULL;

    stream->archive_size = span;
    return stream;

fail:
    if (name) xx_str_free(name);
    xx_cmp_stream_free(stream);
    return NULL;
}

/* The container's own numbers, published unchanged in member->method. */

/* A DCL stream names itself in its first two bytes. */

/* Exactly one member per container. */

/* The plaintext length comes from the header and is attacker-controlled. */

/* True when the stream's first two bytes are a legal PKWARE DCL header.
 * Method 2 is overloaded, and this sniff is the only thing that tells the two
 * codecs apart - the container's variant word is not reliable enough to route
 * on, and the reference implementation gets this wrong by always choosing the
 * old LZSS. */
static bool xx_cmp_looks_like_dcl(const uint8_t *input, size_t input_size)
{
    if (input_size < (size_t)XX_CMP_DCL_HEADER_SIZE) return false;
    if ((uint32_t)input[0] > XX_CMP_DCL_MAX_LITERALMODE) return false;
    if ((uint32_t)input[1] < XX_CMP_DCL_MIN_DICTBITS) return false;
    if ((uint32_t)input[1] > XX_CMP_DCL_MAX_DICTBITS) return false;
    return true;
}

static bool xx_cmp_decode(Abstractformat *self, const xx_cmp_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd)
{
    uint8_t *input;
    uint8_t *output;
    size_t written = 0U;
    bool ok;

    *out = NULL;
    *out_size = 0U;
    if (!self || !member) return false;
    if (pd && xx_pd_is_stopped(pd)) return false;
    /* Only 1 and 2 exist. Anything else must fail rather than fall through to
     * a stored copy, which would hand the caller compressed bytes. */
    if (member->method != XX_CMP_METHOD_LZW && member->method != XX_CMP_METHOD_LZSS) {
        return false;
    }
    if (member->compressed_size < 1 || member->uncompressed_size < 1) {
        return false;
    }
    if (member->compressed_size > XX_CMP_MAX_DECODED || member->uncompressed_size > XX_CMP_MAX_DECODED) {
        return false;
    }

    input = (uint8_t *)xx_mem_alloc((size_t)member->compressed_size);
    if (!input) return false;
    if (!xx_cmp_read_at(self, member->data_offset, input, (size_t)member->compressed_size)) {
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

    if (member->method == XX_CMP_METHOD_LZW) {
        ok = xx_cmp_lzw_decode_memory(input, (size_t)member->compressed_size, output, (size_t)member->uncompressed_size, &written);
    } else if (xx_cmp_looks_like_dcl(input, (size_t)member->compressed_size)) {
        ok = xx_dcl_decode_memory(input, (size_t)member->compressed_size, output, (size_t)member->uncompressed_size, &written);
    } else {
        ok = xx_cmp_lzss_decode_memory(input, (size_t)member->compressed_size, output, (size_t)member->uncompressed_size, &written);
    }

    /* Both codecs are output-driven and stop at out_size, so a short result
     * means the stream ran dry. Report that as failure: a partial member
     * returned as success is the one thing the caller cannot detect. */
    if (!ok || written != (size_t)member->uncompressed_size) {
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

void xx_cmp_init(xx_cmp *archive, xx_io_device *device, int64_t base_address)
XX_ARCHIVE_INIT_BODY(archive, device, base_address, XX_ENDIAN_LITTLE, XX_FILE_TYPE_CMP,
    "application/x-cmp", "cmp", xx_cmp, archive->format.destroy = xx_cmp_vtable_destroy;)

xx_cmp *xx_cmp_create(xx_io_device *device, int64_t base_address)
{
    xx_cmp *archive = (xx_cmp *)xx_mem_alloc(sizeof(*archive));

    if (!archive) return NULL;
    xx_cmp_init(archive, device, base_address);
    return archive;
}

void xx_cmp_destroy(xx_cmp *archive)
XX_ARCHIVE_DESTROY_BODY(archive)

void xx_cmp_free(xx_cmp *archive)
XX_ARCHIVE_FREE_BODY(archive, xx_cmp_destroy)

static void xx_cmp_vtable_destroy(Abstractformat *self)
{
    xx_cmp_destroy((xx_cmp *)self);
}

/* -------------------------------------------------------------- format -- */

bool xx_cmp_check_is_valid(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_VALID_BODY(xx_cmp_stream, xx_cmp_parse, xx_cmp_stream_free)
}

bool xx_cmp_handle_base_info(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_HANDLE_BASE_BODY(xx_cmp, xx_cmp_stream, xx_cmp_parse, xx_cmp_stream_free)
}

int64_t xx_cmp_get_format_size(Abstractformat *self, xx_pd_struct *pd)
{
    return xx_archive_size_cached(self, pd, 0, true);
}

uint64_t xx_cmp_get_number_of_archive_records(Abstractformat *self, xx_pd_struct *pd)
{
    if (!self || (!self->base_info_handled && !xx_format_handle_base_info(self, pd))) {
        return 0U;
    }
    return self->is_valid ? ((xx_cmp *)self)->number_of_records : 0U;
}

/* ------------------------------------------------------------- records -- */

static bool xx_cmp_set_record(xx_archive_record *record, const xx_cmp_member *member)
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

xx_archive_record_state *xx_cmp_create_archive_records_reading(Abstractformat *self, const xx_list_s *options, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_CREATE_BODY(xx_cmp_stream, xx_cmp_parse, xx_cmp_stream_free, xx_cmp_set_record)
}

const xx_archive_record *xx_cmp_get_current_archive_record(Abstractformat *self, xx_archive_record_state *state)
{
    return self && state && state->format == self && state->has_record ? &state->current_record : NULL;
}

bool xx_cmp_archive_record_move_to_next(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_NEXT_BODY(xx_cmp_stream, xx_cmp_set_record)
}

XX_ARCHIVE_DEFINE_DECODED_UNPACK_ADAPTERS(xx_cmp_unpack_current_archive_record_b14, xx_cmp_stream, xx_cmp_member, xx_cmp_decode, xx_cmp_path_safe)
bool xx_cmp_unpack_current_archive_record(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    return xx_archive_unpack_decoded_legacy(self, state, &xx_cmp_unpack_current_archive_record_b14_ops, pd);
}

void xx_cmp_free_archive_records_reading(Abstractformat *self, xx_archive_record_state *state)
{
    (void)self;
    xx_archive_record_state_free(state);
}
