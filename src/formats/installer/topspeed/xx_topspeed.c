#include "../../xx_archive_reader_common.h"
#include "../../xx_archive_unpack_helpers.h"
#include "../../xx_archive_reader_templates.h"
#include "../../xx_archive_record_helpers.h"
#include "../../xx_archive_name_policy.h"
#include "../../xx_format_io_helpers.h"
/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * TopSpeed (Clarion / JPI TopSpeed) installer members.
 *
 * THIS CONTAINER HAS NO SIGNATURE, NO HEADER AND NO DIRECTORY.  The whole
 * file is one member, and the only thing that distinguishes it from arbitrary
 * bytes is that the entire file parses as a chain of blocks:
 *
 *   +0x00  u16  additive checksum over the block payload
 *   +0x02  u16  plaintext size
 *   +0x04  u16  compressed size
 *   +0x06  min(plaintext, compressed) payload bytes
 *
 * A block whose compressed size is not smaller than its plaintext size is
 * STORED; otherwise the payload is a 12-bit LZW stream with a private
 * dictionary reset at every block.
 *
 * So validation IS the walk: xx_topspeed_scan_memory() verifies every block
 * header and every block checksum and requires the chain to land exactly on
 * the end of the file.  That is what this reader calls, and it is the reason
 * check_is_valid() is expensive here in a way it is not for a format with a
 * magic -- the whole file has to be read before anything can be claimed.  A
 * detector must therefore probe this format LAST, and only on a device, never
 * from a magic prefilter.
 *
 * The scan also produces the plaintext length, which the container does not
 * store anywhere; it is the sum of the per-block plaintext sizes.  No LZW
 * decoding happens during the scan.
 *
 * The member carries NO NAME.  The reference falls back to the archive's own
 * file name, which xx_io_device does not expose, so a fixed name is used
 * instead and the caller is expected to rename on extraction if it cares.
 */

#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/formats/installer/topspeed/xx_topspeed.h"
#include "../../common/xx_format_options.h"

#include "xxfclib/algo/store/xx_store.h"
#include "xxfclib/algo/topspeed/xx_topspeed.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/strings/xx_string.h"

#include <stdio.h>

typedef struct xx_topspeed_member_s {
    char *name;
    int64_t header_offset;
    int64_t header_size;
    int64_t data_offset;
    int64_t compressed_size;
    int64_t uncompressed_size;
    uint32_t method;
    uint64_t timestamp;
    bool is_folder;
} xx_topspeed_member;

typedef struct xx_topspeed_stream_s {
    xx_topspeed_member *items;
    size_t count;
    size_t index;
    int64_t archive_size;
} xx_topspeed_stream;

static void xx_topspeed_vtable_destroy(Abstractformat *self);

/* ------------------------------------------------------------- helpers -- */

static bool xx_topspeed_read_at(Abstractformat *self, int64_t offset, uint8_t *buffer, size_t size)
{
    return xx_format_read_exact_abs(self ? self->device : NULL, offset, buffer, size, SIZE_MAX);
}

/* Refuse anything that would escape the extraction directory. */
static bool xx_topspeed_path_safe(const char *name)
{
    return xx_archive_name_policy_ok(name, XX_NAME_LEGACY_SLASH_PARENT);
}

static void xx_topspeed_stream_free(void *pointer)
{
    XX_ARCHIVE_STREAM_FREE_BODY(xx_topspeed_stream)
}

static bool xx_topspeed_add(xx_topspeed_stream *stream, const xx_topspeed_member *member)
{
    xx_topspeed_member *grown = (xx_topspeed_member *)xx_mem_realloc(stream->items, sizeof(*grown) * (stream->count + 1U));

    if (!grown) return false;
    stream->items = grown;
    stream->items[stream->count++] = *member;
    return true;
}

/* A block header plus a full payload; anything smaller cannot be one block. */
#define XX_TOPSPEED_MIN_SIZE 7
#define XX_TOPSPEED_HEADER_SIZE 6
/* The reference's ceiling on the WHOLE FILE. It is not a limit on how much a
 * member may decode to -- that is the separate output cap below -- but on how
 * much this reader is willing to pull into memory to answer "is this one?".
 * Without it every unrecognised file on a disk would be read end to end. */
#define XX_TOPSPEED_MAX_SIZE ((int64_t)256 * 1024 * 1024)
/* Bounds what a chain of block headers may ask an extraction to allocate. */
#define XX_TOPSPEED_MAX_OUTPUT ((int64_t)256 * 1024 * 1024)
/* The container stores no name; see the file comment. */
#define XX_TOPSPEED_MEMBER_NAME "topspeed"
/* One method, published so a listing has something to show. */
#define XX_TOPSPEED_METHOD_LZW 1U

/* Pull the whole span in and hand it to the codec's scanner, which is the
 * only validator this format has. The buffer is freed before returning: the
 * sizes are all a listing needs, and holding a quarter of a gigabyte for the
 * lifetime of the reader to save one re-read at extraction time is the wrong
 * trade. */
static bool xx_topspeed_scan(Abstractformat *self, int64_t span, int64_t *uncompressed, xx_pd_struct *pd)
{
    uint8_t *whole;
    size_t consumed = 0U;
    size_t produced = 0U;
    bool ok;

    *uncompressed = 0;
    whole = (uint8_t *)xx_mem_alloc((size_t)span);
    if (!whole) return false;
    if (!xx_topspeed_read_at(self, self->base_address, whole, (size_t)span)) {
        xx_mem_free(whole);
        return false;
    }
    if (pd && xx_pd_is_stopped(pd)) {
        xx_mem_free(whole);
        return false;
    }
    ok = xx_topspeed_scan_memory(whole, (size_t)span, (size_t)XX_TOPSPEED_MAX_OUTPUT, &consumed, &produced);
    xx_mem_free(whole);
    /* The scanner already requires the whole input to be consumed; the check
     * is repeated because a member that stops short would otherwise be
     * published with a plaintext length that covers only part of it. */
    if (!ok || consumed != (size_t)span) return false;
    if (produced > (size_t)XX_TOPSPEED_MAX_OUTPUT) return false;
    *uncompressed = (int64_t)produced;
    return true;
}

static xx_topspeed_stream *xx_topspeed_parse(Abstractformat *self, xx_pd_struct *pd)
{
    xx_topspeed_stream *stream;
    xx_topspeed_member member;
    int64_t total;
    int64_t span;
    int64_t uncompressed = 0;

    if (!self || !self->device || self->base_address < 0) return NULL;
    total = xx_io_total_size(self->device);
    if (total < self->base_address) return NULL;
    span = total - self->base_address;
    if (span < XX_TOPSPEED_MIN_SIZE || span > XX_TOPSPEED_MAX_SIZE) {
        return NULL;
    }
    if (pd && xx_pd_is_stopped(pd)) return NULL;
    if (!xx_topspeed_scan(self, span, &uncompressed, pd)) return NULL;

    stream = (xx_topspeed_stream *)xx_mem_alloc(sizeof(*stream));
    if (!stream) return NULL;
    xx_mem_zero(stream, sizeof(*stream));

    xx_mem_zero(&member, sizeof(member));
    member.name = xx_str_dup(XX_TOPSPEED_MEMBER_NAME);
    if (!member.name) goto fail;
    /* The first block header stands in for a container header so that a
     * region map has something to show; the stream deliberately starts at the
     * base address all the same, because the codec is handed the block chain
     * from its very first header. */
    member.header_offset = self->base_address;
    member.header_size = XX_TOPSPEED_HEADER_SIZE;
    member.data_offset = self->base_address;
    member.compressed_size = span;
    member.uncompressed_size = uncompressed;
    member.method = XX_TOPSPEED_METHOD_LZW;
    member.timestamp = 0U;
    member.is_folder = false;
    if (!xx_topspeed_add(stream, &member)) {
        xx_str_free(member.name);
        goto fail;
    }
    stream->archive_size = span;
    return stream;

fail:
    xx_topspeed_stream_free(stream);
    return NULL;
}

static bool xx_topspeed_decode(Abstractformat *self, const xx_topspeed_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd)
{
    uint8_t *input;
    uint8_t *output;
    size_t written = 0U;
    bool ok;

    *out = NULL;
    *out_size = 0U;
    if (!self || !member) return false;
    if (pd && xx_pd_is_stopped(pd)) return false;
    if (member->compressed_size < XX_TOPSPEED_MIN_SIZE || member->compressed_size > XX_TOPSPEED_MAX_SIZE) {
        return false;
    }
    if (member->uncompressed_size < 0 || member->uncompressed_size > XX_TOPSPEED_MAX_OUTPUT) {
        return false;
    }

    input = (uint8_t *)xx_mem_alloc((size_t)member->compressed_size);
    if (!input) return false;
    if (!xx_topspeed_read_at(self, member->data_offset, input, (size_t)member->compressed_size)) {
        xx_mem_free(input);
        return false;
    }
    if (pd && xx_pd_is_stopped(pd)) {
        xx_mem_free(input);
        return false;
    }

    output = (uint8_t *)xx_mem_alloc(member->uncompressed_size != 0 ? (size_t)member->uncompressed_size : 1U);
    if (!output) {
        xx_mem_free(input);
        return false;
    }

    /* The plaintext size is an input to the decoder, not a hint: it checks
     * the chain against it and refuses a mismatch. */
    ok = xx_topspeed_decode_memory(input, (size_t)member->compressed_size, output, (size_t)member->uncompressed_size, &written);
    xx_mem_free(input);
    if (!ok || written != (size_t)member->uncompressed_size) {
        xx_mem_free(output);
        return false;
    }
    *out = output;
    *out_size = (size_t)member->uncompressed_size;
    return true;
}

/* ---------------------------------------------------------- lifecycle --- */

void xx_topspeed_init(xx_topspeed *archive, xx_io_device *device, int64_t base_address)
XX_ARCHIVE_INIT_BODY(archive, device, base_address, XX_ENDIAN_LITTLE, XX_TOPSPEED_FILE_TYPE_ID,
    "application/x-topspeed", "dsk", xx_topspeed, archive->format.destroy = xx_topspeed_vtable_destroy;)

xx_topspeed *xx_topspeed_create(xx_io_device *device, int64_t base_address)
{
    xx_topspeed *archive = (xx_topspeed *)xx_mem_alloc(sizeof(*archive));

    if (!archive) return NULL;
    xx_topspeed_init(archive, device, base_address);
    return archive;
}

void xx_topspeed_destroy(xx_topspeed *archive)
{
    if (!archive) return;
    /* Not xx_format_destroy: it dispatches through format.destroy, which is
     * the wrapper below, and the two would recurse. */
    if (archive->format.close) archive->format.close(&archive->format);
    xx_format_cleanup_extra_parameters(&archive->format);
    archive->number_of_records = 0U;
    archive->uncompressed_size = 0U;
}

void xx_topspeed_free(xx_topspeed *archive)
{
    if (!archive) return;
    xx_topspeed_destroy(archive);
    xx_mem_free(archive);
}

static void xx_topspeed_vtable_destroy(Abstractformat *self)
{
    xx_topspeed_destroy((xx_topspeed *)self);
}

/* -------------------------------------------------------------- format -- */

bool xx_topspeed_check_is_valid(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_VALID_BODY(xx_topspeed_stream, xx_topspeed_parse, xx_topspeed_stream_free)
}

bool xx_topspeed_handle_base_info(Abstractformat *self, xx_pd_struct *pd)
{
    xx_topspeed *archive = (xx_topspeed *)self;
    xx_topspeed_stream *stream;

    if (!self || (pd && xx_pd_is_stopped(pd))) return false;

    self->base_info_handled = true;
    stream = xx_topspeed_parse(self, pd);
    if (!stream) {
        self->is_valid = false;
        self->format_size = 0;
        return false;
    }
    self->is_valid = true;
    self->format_size = stream->archive_size;
    self->number_of_archive_records = stream->count;
    archive->number_of_records = stream->count;
    archive->uncompressed_size = stream->count != 0U ? (uint64_t)stream->items[0].uncompressed_size : 0U;
    xx_topspeed_stream_free(stream);
    return true;
}

int64_t xx_topspeed_get_format_size(Abstractformat *self, xx_pd_struct *pd)
{
    return xx_archive_size_cached(self, pd, 0, true);
}

uint64_t xx_topspeed_get_number_of_archive_records(Abstractformat *self, xx_pd_struct *pd)
{
    if (!self || (!self->base_info_handled && !xx_format_handle_base_info(self, pd))) {
        return 0U;
    }
    return self->is_valid ? ((xx_topspeed *)self)->number_of_records : 0U;
}

/* ------------------------------------------------------------- records -- */

static bool xx_topspeed_set_record(xx_archive_record *record, const xx_topspeed_member *member)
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

xx_archive_record_state *xx_topspeed_create_archive_records_reading(Abstractformat *self, const xx_list_s *options, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_CREATE_BODY(xx_topspeed_stream, xx_topspeed_parse, xx_topspeed_stream_free, xx_topspeed_set_record)
}

const xx_archive_record *xx_topspeed_get_current_archive_record(Abstractformat *self, xx_archive_record_state *state)
{
    return self && state && state->format == self && state->has_record ? &state->current_record : NULL;
}

bool xx_topspeed_archive_record_move_to_next(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_NEXT_BODY(xx_topspeed_stream, xx_topspeed_set_record)
}

XX_ARCHIVE_DEFINE_DECODED_UNPACK_ADAPTERS(xx_topspeed_unpack_current_archive_record_b14, xx_topspeed_stream, xx_topspeed_member, xx_topspeed_decode, xx_topspeed_path_safe)
bool xx_topspeed_unpack_current_archive_record(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    return xx_archive_unpack_decoded_legacy(self, state, &xx_topspeed_unpack_current_archive_record_b14_ops, pd);
}

void xx_topspeed_free_archive_records_reading(Abstractformat *self, xx_archive_record_state *state)
{
    (void)self;
    xx_archive_record_state_free(state);
}
