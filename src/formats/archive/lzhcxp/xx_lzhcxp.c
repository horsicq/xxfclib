#include "../../xx_archive_reader_common.h"
#include "../../xx_archive_unpack_helpers.h"
#include "../../xx_archive_reader_templates.h"
#include "../../xx_archive_record_helpers.h"
#include "../../xx_archive_name_policy.h"
#include "../../xx_format_io_helpers.h"
/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * "LZ" single-file containers (XLZHCXP).
 *
 *   header, 2 bytes:
 *     0x00  "LZ"
 *
 *   payload, from 0x02 to EOF: a chain of BLOCKS.
 *     u8    block length, 1..0xFF; zero ends the file
 *     ....  that many bytes of LZW bit stream
 *
 * That is the whole container. There is no length field, no checksum, no
 * name and no timestamp - which is the problem this reader has to solve
 * twice over. It cannot publish an uncompressed size without decoding, and
 * it cannot tell an "LZ" file from any other two bytes spelling 'L','Z'
 * without decoding either. So parse measures the stream with
 * xx_lzhuf_lzhcxp_scan_memory() and a successful measurement IS the
 * detection.
 *
 * Before paying for that, three bit-level facts about the very first code
 * are checked, because the stream's opening is fully determined:
 *
 *   - codes are LSB-first and 10 bits wide at the start;
 *   - the first code must be CLEAR (0x200), so the first payload byte after
 *     the block length carries its low eight bits and must be 0x00, and the
 *     two bits completing it must be 0b10;
 *   - the code after CLEAR is emitted directly, so it is a literal, so the
 *     two high bits of that 10-bit code are clear.
 *
 * Together those are fourteen bits that must hold a fixed pattern, which is
 * what makes the trial decode affordable: almost every accidental "LZ" is
 * rejected before a single dictionary entry is built.
 *
 * The block framing is invisible to the codec, so a reader that hands it a
 * flat slice starting at a fixed offset decodes garbage. The codec's input
 * begins at offset 2, at the FIRST BLOCK LENGTH BYTE, and it walks the
 * chain itself.
 */

#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/formats/archive/lzhcxp/xx_lzhcxp.h"
#include "../../common/xx_format_options.h"

#include "xxfclib/algo/store/xx_store.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/strings/xx_string.h"
#include "xxfclib/algo/lzhuf/xx_lzhuf.h"

#include <stdio.h>
#include "xxfclib/data/xx_data.h"

#define XX_LZHCXP_COPY_CHUNK (64 * 1024)

typedef struct xx_lzhcxp_member_s {
    char *name;
    int64_t header_offset;
    int64_t header_size;
    int64_t data_offset;
    int64_t compressed_size;
    int64_t uncompressed_size;
    uint32_t method;
    uint64_t timestamp;
    bool is_folder;
} xx_lzhcxp_member;

typedef struct xx_lzhcxp_stream_s {
    xx_lzhcxp_member *items;
    size_t count;
    size_t index;
    int64_t archive_size;
} xx_lzhcxp_stream;

static void xx_lzhcxp_vtable_destroy(Abstractformat *self);

/* ------------------------------------------------------------- helpers -- */

static bool xx_lzhcxp_read_at(Abstractformat *self, int64_t offset, uint8_t *buffer, size_t size)
{
    return xx_format_read_exact_abs(self ? self->device : NULL, offset, buffer, size, SIZE_MAX);
}

static XXFC_MAYBE_UNUSED bool xx_lzhcxp_range_within(int64_t total, int64_t offset, int64_t size)
{
    return offset >= 0 && size >= 0 && offset <= total && size <= total - offset;
}

/* Refuse anything that would escape the extraction directory. */
static bool xx_lzhcxp_path_safe(const char *name)
{
    return xx_archive_name_policy_ok(name, XX_NAME_LEGACY_SLASH_PARENT);
}

static void xx_lzhcxp_stream_free(void *pointer)
{
    XX_ARCHIVE_STREAM_FREE_BODY(xx_lzhcxp_stream)
}

/* Append a member, taking ownership of @p name. */
static bool xx_lzhcxp_add(xx_lzhcxp_stream *stream, const xx_lzhcxp_member *member)
{
    xx_lzhcxp_member *grown = (xx_lzhcxp_member *)xx_mem_realloc(stream->items, sizeof(*grown) * (stream->count + 1U));

    if (!grown) return false;
    stream->items = grown;
    stream->items[stream->count++] = *member;
    return true;
}

#define XX_LZHCXP_HEADER_SIZE 2
#define XX_LZHCXP_GATE_SIZE 6
#define XX_LZHCXP_MAX_INPUT_SIZE 0x4000000  /* 64 MiB */
#define XX_LZHCXP_MAX_OUTPUT_SIZE 0x8000000 /* 128 MiB */
#define XX_LZHCXP_FULL_BLOCK 0xFF
#define XX_LZHCXP_METHOD_LZW 0U
#define XX_LZHCXP_MAX_MEMBERS 1
#define XX_LZHCXP_MAX_DECODED (128 * 1024 * 1024)

/* Forward declarations: the parse and the decode
 * call into each other's helpers. */
static xx_lzhcxp_stream *xx_lzhcxp_parse(Abstractformat *self, xx_pd_struct *pd);
static bool xx_lzhcxp_decode(Abstractformat *self, const xx_lzhcxp_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd);

/* Detection runs a full decode, so both ends of it have to stay bounded. */
/* A full first block means more blocks may follow; any shorter value means
 * this is the only one. */
/* The container holds exactly one member and states no method; this number
 * is synthesised so the decode switch has something to key on. */

static xx_lzhcxp_stream *xx_lzhcxp_parse(Abstractformat *self, xx_pd_struct *pd)
{
    xx_lzhcxp_stream *stream = NULL;
    xx_lzhcxp_member member;
    uint8_t header[XX_LZHCXP_GATE_SIZE];
    uint8_t terminator;
    uint8_t *payload = NULL;
    size_t produced = 0U;
    int64_t total;
    int64_t span;
    int64_t first_block_size;
    int64_t payload_size;

    if (!self || !self->device || self->base_address < 0) return NULL;
    total = xx_io_total_size(self->device);
    if (total < self->base_address) return NULL;
    span = total - self->base_address;
    /* Two magic bytes, a block length, and at least the three bytes the gate
     * below inspects. */
    if (span < XX_LZHCXP_GATE_SIZE) return NULL;
    /* Refused rather than truncated: the trial decode reads the whole
     * payload, so an unbounded file would be an unbounded allocation. */
    if (span > (int64_t)XX_LZHCXP_MAX_INPUT_SIZE) return NULL;
    if (!xx_lzhcxp_read_at(self, self->base_address, header, sizeof(header))) {
        return NULL;
    }
    if (header[0] != (uint8_t)'L' || header[1] != (uint8_t)'Z') return NULL;

    first_block_size = (int64_t)header[2];
    /* A zero length is the end-of-chain marker, so a file whose first block
     * is empty carries no stream at all. */
    if (first_block_size == 0) return NULL;

    /* The bit-level gate, and the reason a two-byte magic is survivable. The
     * first code is always CLEAR (0x200) and codes are LSB-first 10 bits, so
     * the first payload byte holds CLEAR's low eight bits - which are zero -
     * and the next two bits are 0b10. The code after CLEAR is emitted
     * literally, so its two high bits are clear as well. Fourteen bits of
     * fixed pattern: loosening any part of this turns the reader into a
     * two-byte match backed by an expensive trial decode. */
    if (header[3] != 0U) return NULL;
    if ((uint32_t)(xx_data_get_u16(header + 4, 2, 0, false) & 0xC03U) != 2U) return NULL;

    /* The first block plus the two magic bytes, its length byte and the
     * chain terminator. */
    if ((first_block_size + 4) > span) return NULL;
    if (first_block_size != (int64_t)XX_LZHCXP_FULL_BLOCK) {
        /* Only a full-size block can be followed by another, so a short
         * first block means the file ends right after it plus the zero
         * terminator - an exact length, not an upper bound. */
        if ((first_block_size + 4) != span) return NULL;
        if (!xx_lzhcxp_read_at(self, self->base_address + 3 + first_block_size, &terminator, 1U)) {
            return NULL;
        }
        if (terminator != 0U) return NULL;
    }

    if (pd && xx_pd_is_stopped(pd)) return NULL;

    payload_size = span - XX_LZHCXP_HEADER_SIZE;
    if (payload_size <= 0) return NULL;
    if ((uint64_t)payload_size > (uint64_t)SIZE_MAX) return NULL;
    payload = (uint8_t *)xx_mem_alloc((size_t)payload_size);
    if (!payload) return NULL;
    if (!xx_lzhcxp_read_at(self, self->base_address + XX_LZHCXP_HEADER_SIZE, payload, (size_t)payload_size)) {
        xx_mem_free(payload);
        return NULL;
    }
    if (pd && xx_pd_is_stopped(pd)) {
        xx_mem_free(payload);
        return NULL;
    }

    /* Nothing in the container states the decompressed size, so measuring it
     * is the only way to publish one - and running the real codec over the
     * real block chain is simultaneously the only proof that this is an LZ
     * stream rather than two bytes that happen to spell "LZ". Running out of
     * input is the ORDINARY way these streams stop, so a truncated file
     * measures successfully; that is what the reference accepts and what its
     * detection relies on, so `consumed` is deliberately not demanded to
     * cover the whole payload. */
    if (!xx_lzhuf_lzhcxp_scan_memory(payload, (size_t)payload_size, (size_t)XX_LZHCXP_MAX_OUTPUT_SIZE, NULL, &produced)) {
        xx_mem_free(payload);
        return NULL;
    }
    xx_mem_free(payload);
    /* A stream that decodes to nothing is not a member. */
    if (produced == 0U) return NULL;
    if ((uint64_t)produced > (uint64_t)XX_LZHCXP_MAX_OUTPUT_SIZE) return NULL;

    stream = (xx_lzhcxp_stream *)xx_mem_alloc(sizeof(*stream));
    if (!stream) return NULL;
    xx_mem_zero(stream, sizeof(*stream));

    xx_mem_zero(&member, sizeof(member));
    /* Nothing in the file names the member; the reference derives a name
     * from the host file and falls back to this literal, which is all that
     * is available here. */
    member.name = xx_str_dup("lzhcxp_data");
    if (!member.name) goto fail;
    member.header_offset = self->base_address;
    member.header_size = XX_LZHCXP_HEADER_SIZE;
    /* Offset 2, i.e. the first block LENGTH byte - the codec walks the block
     * chain and must see its framing. */
    member.data_offset = self->base_address + XX_LZHCXP_HEADER_SIZE;
    member.compressed_size = payload_size;
    member.uncompressed_size = (int64_t)produced;
    member.method = XX_LZHCXP_METHOD_LZW;
    member.timestamp = 0U; /* No timestamp exists in this container. */
    member.is_folder = false;

    if (!xx_lzhcxp_add(stream, &member)) {
        xx_str_free(member.name);
        goto fail;
    }

    stream->archive_size = span;
    return stream;

fail:
    xx_lzhcxp_stream_free(stream);
    return NULL;
}

/* The size published by parse came from a trial decode, not from the
 * container, so it cannot be inflated by an attacker directly - but the
 * scan's own ceiling is what bounds it, and the allocation is still capped
 * here so the two limits cannot drift apart. */

static bool xx_lzhcxp_decode(Abstractformat *self, const xx_lzhcxp_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd)
{
    uint8_t *packed = NULL;
    uint8_t *plain = NULL;
    size_t written = 0U;

    *out = NULL;
    *out_size = 0U;
    if (!self || !member) return false;
    if (member->compressed_size <= 0 || member->uncompressed_size <= 0) {
        return false;
    }
    if (member->uncompressed_size > (int64_t)XX_LZHCXP_MAX_DECODED || member->compressed_size > (int64_t)XX_LZHCXP_MAX_INPUT_SIZE) {
        return false;
    }
    if ((uint64_t)member->uncompressed_size > (uint64_t)SIZE_MAX || (uint64_t)member->compressed_size > (uint64_t)SIZE_MAX) {
        return false;
    }
    /* One member, one method, and it is synthesised rather than stored. A
     * value that is not the one parse writes means the member did not come
     * from this reader. */
    if (member->method != XX_LZHCXP_METHOD_LZW) return false;
    if (pd && xx_pd_is_stopped(pd)) return false;

    packed = (uint8_t *)xx_mem_alloc((size_t)member->compressed_size);
    if (!packed) return false;
    if (!xx_lzhcxp_read_at(self, member->data_offset, packed, (size_t)member->compressed_size)) {
        xx_mem_free(packed);
        return false;
    }
    if (pd && xx_pd_is_stopped(pd)) {
        xx_mem_free(packed);
        return false;
    }

    plain = (uint8_t *)xx_mem_alloc((size_t)member->uncompressed_size);
    if (!plain) {
        xx_mem_free(packed);
        return false;
    }
    /* The input starts at the first BLOCK LENGTH byte: the decoder walks the
     * block chain itself, and handing it a slice that starts inside a block
     * misaligns every code that follows. */
    if (!xx_lzhuf_lzhcxp_decode_memory(packed, (size_t)member->compressed_size, plain, (size_t)member->uncompressed_size, &written)) {
        xx_mem_free(plain);
        xx_mem_free(packed);
        return false;
    }
    xx_mem_free(packed);
    /* Parse measured this length from the same bytes with the same core, so
     * a disagreement means the device changed underneath us. Exactly the
     * promised length or nothing. */
    if (written != (size_t)member->uncompressed_size) {
        xx_mem_free(plain);
        return false;
    }
    *out = plain;
    *out_size = written;
    return true;
}

/* ---------------------------------------------------------- lifecycle --- */

void xx_lzhcxp_init(xx_lzhcxp *archive, xx_io_device *device, int64_t base_address)
XX_ARCHIVE_INIT_BODY(archive, device, base_address, XX_ENDIAN_LITTLE, XX_FILE_TYPE_LZHCXP,
    "application/x-lzhcxp", "lz", xx_lzhcxp, archive->format.destroy = xx_lzhcxp_vtable_destroy;)

xx_lzhcxp *xx_lzhcxp_create(xx_io_device *device, int64_t base_address)
{
    xx_lzhcxp *archive = (xx_lzhcxp *)xx_mem_alloc(sizeof(*archive));

    if (!archive) return NULL;
    xx_lzhcxp_init(archive, device, base_address);
    return archive;
}

void xx_lzhcxp_destroy(xx_lzhcxp *archive)
XX_ARCHIVE_DESTROY_BODY(archive)

void xx_lzhcxp_free(xx_lzhcxp *archive)
XX_ARCHIVE_FREE_BODY(archive, xx_lzhcxp_destroy)

static void xx_lzhcxp_vtable_destroy(Abstractformat *self)
{
    xx_lzhcxp_destroy((xx_lzhcxp *)self);
}

/* -------------------------------------------------------------- format -- */

bool xx_lzhcxp_check_is_valid(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_VALID_BODY(xx_lzhcxp_stream, xx_lzhcxp_parse, xx_lzhcxp_stream_free)
}

bool xx_lzhcxp_handle_base_info(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_HANDLE_BASE_BODY(xx_lzhcxp, xx_lzhcxp_stream, xx_lzhcxp_parse, xx_lzhcxp_stream_free)
}

int64_t xx_lzhcxp_get_format_size(Abstractformat *self, xx_pd_struct *pd)
{
    return xx_archive_size_cached(self, pd, 0, true);
}

uint64_t xx_lzhcxp_get_number_of_archive_records(Abstractformat *self, xx_pd_struct *pd)
{
    if (!self || (!self->base_info_handled && !xx_format_handle_base_info(self, pd))) {
        return 0U;
    }
    return self->is_valid ? ((xx_lzhcxp *)self)->number_of_records : 0U;
}

/* ------------------------------------------------------------- records -- */

static bool xx_lzhcxp_set_record(xx_archive_record *record, const xx_lzhcxp_member *member)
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

xx_archive_record_state *xx_lzhcxp_create_archive_records_reading(Abstractformat *self, const xx_list_s *options, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_CREATE_BODY(xx_lzhcxp_stream, xx_lzhcxp_parse, xx_lzhcxp_stream_free, xx_lzhcxp_set_record)
}

const xx_archive_record *xx_lzhcxp_get_current_archive_record(Abstractformat *self, xx_archive_record_state *state)
{
    return self && state && state->format == self && state->has_record ? &state->current_record : NULL;
}

bool xx_lzhcxp_archive_record_move_to_next(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_NEXT_BODY(xx_lzhcxp_stream, xx_lzhcxp_set_record)
}

XX_ARCHIVE_DEFINE_DECODED_UNPACK_ADAPTERS(xx_lzhcxp_unpack_current_archive_record_b14, xx_lzhcxp_stream, xx_lzhcxp_member, xx_lzhcxp_decode, xx_lzhcxp_path_safe)
bool xx_lzhcxp_unpack_current_archive_record(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    return xx_archive_unpack_decoded_legacy(self, state, &xx_lzhcxp_unpack_current_archive_record_b14_ops, pd);
}

void xx_lzhcxp_free_archive_records_reading(Abstractformat *self, xx_archive_record_state *state)
{
    (void)self;
    xx_archive_record_state_free(state);
}
