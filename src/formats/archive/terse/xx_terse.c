#include "../../xx_archive_reader_common.h"
#include "../../xx_archive_unpack_helpers.h"
#include "../../xx_archive_reader_templates.h"
#include "../../xx_archive_record_helpers.h"
#include "../../xx_archive_name_policy.h"
#include "../../xx_format_io_helpers.h"
/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * IBM TERSE containers, as written by TRSMAIN and AMATERSE on MVS/z-OS.
 *
 * The container holds exactly ONE member. There is no directory, no member
 * name, no record framing, no checksum -- and, crucially, NO STORED
 * UNCOMPRESSED LENGTH. The only way to learn a member's size is to run the
 * decoder, which is what this reader does at parse time.
 *
 * Two header shapes exist, and which one is present is a detection result
 * rather than a fixed skip -- xx_terse_detect() decides:
 *
 *   4 bytes:  01 89 69 A5            (the 0xA5698901 magic read LE)
 *  12 bytes:  one of three profiles, all of them weak on their own --
 *               05 vv nn nn 00 00 00 00 00 00 00 00
 *               09 vv nn nn xx .. .. .. 00 00 00 00
 *               02 vv nn nn xx .. .. .. 00 00 00 00
 *             with vv < 2 and the nn word nonzero -- so the detector follows
 *             them with a sanity probe over the first five 12-bit codes.
 *
 * After the header comes the code stream: 12-bit codes, MSB first, driving a
 * binary pair tree with LRU node recycling. Code 0 ends the stream. There is
 * no Huffman table anywhere and no character-set translation; real data sets
 * are a mix of EBCDIC and ASCII and the bytes are emitted exactly as
 * produced.
 *
 * Because the header size is a detection result, the WHOLE FILE -- header
 * included -- is what goes to the decoder, so the member's data offset is 0
 * and its compressed size is the number of input bytes the stream actually
 * occupies, as reported by xx_terse_scan_memory().
 *
 * Only the SPACK-style stream is implemented; there is no decoder for the
 * static-Huffman PACK variant, and a PACK stream fails the code probe in
 * xx_terse_detect() rather than being decoded as nonsense.
 */

#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/formats/archive/terse/xx_terse.h"
#include "../../common/xx_format_options.h"

#include "xxfclib/algo/store/xx_store.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/strings/xx_string.h"
#include "xxfclib/algo/terse/xx_terse.h"

#include <stdio.h>

#define XX_TERSE_COPY_CHUNK (64 * 1024)

typedef struct xx_terse_member_s {
    char *name;
    int64_t header_offset;
    int64_t header_size;
    int64_t data_offset;
    int64_t compressed_size;
    int64_t uncompressed_size;
    uint32_t method;
    uint64_t timestamp;
    bool is_folder;
} xx_terse_member;

typedef struct xx_terse_stream_s {
    xx_terse_member *items;
    size_t count;
    size_t index;
    int64_t archive_size;
} xx_terse_stream;

static void xx_terse_vtable_destroy(Abstractformat *self);

/* ------------------------------------------------------------- helpers -- */

static bool xx_terse_read_at(Abstractformat *self, int64_t offset, uint8_t *buffer, size_t size)
{
    return xx_format_read_exact_abs(self ? self->device : NULL, offset, buffer, size, SIZE_MAX);
}

static XXFC_MAYBE_UNUSED bool xx_terse_range_within(int64_t total, int64_t offset, int64_t size)
{
    return offset >= 0 && size >= 0 && offset <= total && size <= total - offset;
}

/* Refuse anything that would escape the extraction directory. */
static bool xx_terse_path_safe(const char *name)
{
    return xx_archive_name_policy_ok(name, XX_NAME_LEGACY_SLASH_PARENT);
}

static void xx_terse_stream_free(void *pointer)
{
    XX_ARCHIVE_STREAM_FREE_BODY(xx_terse_stream)
}

/* Append a member, taking ownership of @p name. */
static bool xx_terse_add(xx_terse_stream *stream, const xx_terse_member *member)
{
    xx_terse_member *grown = (xx_terse_member *)xx_mem_realloc(stream->items, sizeof(*grown) * (stream->count + 1U));

    if (!grown) return false;
    stream->items = grown;
    stream->items[stream->count++] = *member;
    return true;
}

#define XX_TERSE_PROBE_SIZE 20
#define XX_TERSE_MIN_SIZE 5
#define XX_TERSE_MAX_MEMBERS 1
#define XX_TERSE_MAX_INPUT 0x20000000
#define XX_TERSE_MAX_DECODED 0x20000000
#define XX_TERSE_METHOD_SPACK 1U
#define XX_TERSE_MEMBER_NAME "terse"

/* Forward declarations: the parse and the decode
 * call into each other's helpers. */
static xx_terse_stream *xx_terse_parse(Abstractformat *self, xx_pd_struct *pd);
static bool xx_terse_decode(Abstractformat *self, const xx_terse_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd);

/* Enough for a 12-byte header plus the eight bytes the detector's code probe
 * reads; the same probe window the reference detector uses. */
/* The 4-byte magic header plus one byte of stream. */
/* One member, always: the cap exists only so the generator-wide rule is
 * satisfied by a named constant. */
/* Mirrors the reference ceiling on both the input and the decoded size. */
/* The container carries no method field -- every stream is the same codec.
 * The value is synthesised so that 0 keeps its generator-wide meaning of
 * "stored" and a listing never claims this member is uncompressed. */
/* No name is stored anywhere in the container; the Qt reference falls back
 * to the device's file name, which is not reachable from here. */

static xx_terse_stream *xx_terse_parse(Abstractformat *self, xx_pd_struct *pd)
{
    xx_terse_stream *stream = NULL;
    uint8_t probe[XX_TERSE_PROBE_SIZE];
    uint8_t *data = NULL;
    xx_terse_member member;
    int64_t total;
    int64_t span;
    size_t probe_size;
    size_t header_size = 0U;
    size_t consumed = 0U;
    size_t produced = 0U;

    if (!self || !self->device || self->base_address < 0) return NULL;
    if (pd && xx_pd_is_stopped(pd)) return NULL;
    total = xx_io_total_size(self->device);
    if (total < self->base_address) return NULL;
    span = total - self->base_address;
    if (span < XX_TERSE_MIN_SIZE || span > XX_TERSE_MAX_INPUT) return NULL;

    probe_size = span < (int64_t)XX_TERSE_PROBE_SIZE ? (size_t)span : (size_t)XX_TERSE_PROBE_SIZE;
    if (!xx_terse_read_at(self, self->base_address, probe, probe_size)) {
        return NULL;
    }
    /* Cheap gate first: the detector recognises the 4-byte magic outright,
     * and for the three 12-byte header profiles -- which are little more
     * than a leading byte, a version below 2 and eight zero bytes -- it
     * follows up with a probe over the first five 12-bit codes. Those
     * profiles are far too weak to stand alone, which is why the full
     * measuring decode below is part of validity and not an extra. */
    if (!xx_terse_detect(probe, probe_size, &header_size)) return NULL;
    if (span <= (int64_t)header_size) return NULL;
    if ((uint64_t)span > (uint64_t)SIZE_MAX) return NULL;

    data = (uint8_t *)xx_mem_alloc((size_t)span);
    if (!data) return NULL;
    if (!xx_terse_read_at(self, self->base_address, data, (size_t)span)) {
        xx_mem_free(data);
        return NULL;
    }
    if (pd && xx_pd_is_stopped(pd)) {
        xx_mem_free(data);
        return NULL;
    }

    /* The container stores no decoded length, so the size has to be measured
     * by running the stream. Reaching the end code within the ceiling is
     * also the real proof that this is a TERSE container at all: a file that
     * merely matches one of the 12-byte header profiles will run the node
     * ring into an unreadable code and fail here. */
    if (!xx_terse_scan_memory(data, (size_t)span, (size_t)XX_TERSE_MAX_DECODED, &consumed, &produced)) {
        xx_mem_free(data);
        return NULL;
    }
    xx_mem_free(data);
    data = NULL;

    /* A stream that consumes no more than its own header, or that decodes to
     * nothing, is not a data set. */
    if (consumed <= header_size || produced == 0U) return NULL;
    if ((int64_t)consumed > span) return NULL;

    stream = (xx_terse_stream *)xx_mem_alloc(sizeof(*stream));
    if (!stream) return NULL;
    xx_mem_zero(stream, sizeof(*stream));

    xx_mem_zero(&member, sizeof(member));
    member.name = xx_str_dup(XX_TERSE_MEMBER_NAME);
    if (!member.name) goto fail;
    member.header_offset = self->base_address;
    member.header_size = (int64_t)header_size;
    /* Deliberately the start of the file and not the end of the header: the
     * header size is something xx_terse_detect() worked out, so the decoder
     * has to be handed the header back along with the codes. The member
     * therefore overlaps its own header, which is correct here. */
    member.data_offset = self->base_address;
    member.compressed_size = (int64_t)consumed;
    member.uncompressed_size = (int64_t)produced;
    member.method = XX_TERSE_METHOD_SPACK;
    member.timestamp = 0U;
    member.is_folder = false;
    if (!xx_terse_add(stream, &member)) {
        xx_str_free(member.name);
        goto fail;
    }

    /* Whole bytes still sitting in the decoder's bit cache were never part of
     * the stream, so `consumed` is the exact end of the container and
     * anything past it is overlay. */
    stream->archive_size = (int64_t)consumed;
    return stream;

fail:
    xx_terse_stream_free(stream);
    return NULL;
}

/* The measured size is re-derived by the decoder itself, but it still passes
 * through the member struct, so it is capped before it becomes an
 * allocation. */

static bool xx_terse_decode(Abstractformat *self, const xx_terse_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd)
{
    uint8_t *packed = NULL;
    uint8_t *plain = NULL;
    size_t written = 0U;
    size_t plain_size;

    *out = NULL;
    *out_size = 0U;
    if (!self || !member) return false;
    if (pd && xx_pd_is_stopped(pd)) return false;
    if (member->compressed_size <= 0 || member->uncompressed_size <= 0) {
        return false;
    }
    if (member->uncompressed_size > XX_TERSE_MAX_DECODED) return false;
    if ((uint64_t)member->compressed_size > (uint64_t)SIZE_MAX) return false;

    /* The container defines no method field, so there is exactly one value
     * the parse ever writes. Anything else means the member did not come
     * from this parse, and guessing at it would produce garbage. */
    if (member->method != XX_TERSE_METHOD_SPACK) return false;

    packed = (uint8_t *)xx_mem_alloc((size_t)member->compressed_size);
    if (!packed) return false;
    /* data_offset is the start of the container, header included: the
     * decoder re-runs xx_terse_detect() on what it is given. */
    if (!xx_terse_read_at(self, member->data_offset, packed, (size_t)member->compressed_size)) {
        xx_mem_free(packed);
        return false;
    }
    if (pd && xx_pd_is_stopped(pd)) {
        xx_mem_free(packed);
        return false;
    }

    plain_size = (size_t)member->uncompressed_size;
    plain = (uint8_t *)xx_mem_alloc(plain_size);
    if (!plain) {
        xx_mem_free(packed);
        return false;
    }

    if (!xx_terse_decode_memory(packed, (size_t)member->compressed_size, plain, plain_size, &written)) {
        xx_mem_free(packed);
        xx_mem_free(plain);
        return false;
    }
    xx_mem_free(packed);

    /* The measure and the decode run the same core over the same bytes, so
     * they cannot disagree -- but returning true with fewer bytes than the
     * member claims is the one failure a caller cannot detect, so the
     * equality is asserted rather than assumed. */
    if (written != plain_size) {
        xx_mem_free(plain);
        return false;
    }
    *out = plain;
    *out_size = written;
    return true;
}

/* ---------------------------------------------------------- lifecycle --- */

void xx_terse_init(xx_terse *archive, xx_io_device *device, int64_t base_address)
XX_ARCHIVE_INIT_BODY(archive, device, base_address, XX_ENDIAN_BIG, XX_FILE_TYPE_TERSE,
    "application/x-terse", "trs", xx_terse, archive->format.destroy = xx_terse_vtable_destroy;)

xx_terse *xx_terse_create(xx_io_device *device, int64_t base_address)
{
    xx_terse *archive = (xx_terse *)xx_mem_alloc(sizeof(*archive));

    if (!archive) return NULL;
    xx_terse_init(archive, device, base_address);
    return archive;
}

void xx_terse_destroy(xx_terse *archive)
XX_ARCHIVE_DESTROY_BODY(archive)

void xx_terse_free(xx_terse *archive)
XX_ARCHIVE_FREE_BODY(archive, xx_terse_destroy)

static void xx_terse_vtable_destroy(Abstractformat *self)
{
    xx_terse_destroy((xx_terse *)self);
}

/* -------------------------------------------------------------- format -- */

bool xx_terse_check_is_valid(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_VALID_BODY(xx_terse_stream, xx_terse_parse, xx_terse_stream_free)
}

bool xx_terse_handle_base_info(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_HANDLE_BASE_BODY(xx_terse, xx_terse_stream, xx_terse_parse, xx_terse_stream_free)
}

int64_t xx_terse_get_format_size(Abstractformat *self, xx_pd_struct *pd)
{
    return xx_archive_size_cached(self, pd, 0, true);
}

uint64_t xx_terse_get_number_of_archive_records(Abstractformat *self, xx_pd_struct *pd)
{
    if (!self || (!self->base_info_handled && !xx_format_handle_base_info(self, pd))) {
        return 0U;
    }
    return self->is_valid ? ((xx_terse *)self)->number_of_records : 0U;
}

/* ------------------------------------------------------------- records -- */

static bool xx_terse_set_record(xx_archive_record *record, const xx_terse_member *member)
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

xx_archive_record_state *xx_terse_create_archive_records_reading(Abstractformat *self, const xx_list_s *options, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_CREATE_BODY(xx_terse_stream, xx_terse_parse, xx_terse_stream_free, xx_terse_set_record)
}

const xx_archive_record *xx_terse_get_current_archive_record(Abstractformat *self, xx_archive_record_state *state)
{
    return self && state && state->format == self && state->has_record ? &state->current_record : NULL;
}

bool xx_terse_archive_record_move_to_next(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_NEXT_BODY(xx_terse_stream, xx_terse_set_record)
}

XX_ARCHIVE_DEFINE_DECODED_UNPACK_ADAPTERS(xx_terse_unpack_current_archive_record_b14, xx_terse_stream, xx_terse_member, xx_terse_decode, xx_terse_path_safe)
bool xx_terse_unpack_current_archive_record(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    return xx_archive_unpack_decoded_legacy(self, state, &xx_terse_unpack_current_archive_record_b14_ops, pd);
}

void xx_terse_free_archive_records_reading(Abstractformat *self, xx_archive_record_state *state)
{
    (void)self;
    xx_archive_record_state_free(state);
}
