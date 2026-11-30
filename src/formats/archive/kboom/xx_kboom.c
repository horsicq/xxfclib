#include "../../xx_archive_reader_common.h"
#include "../../xx_archive_unpack_helpers.h"
#include "../../xx_archive_reader_templates.h"
#include "../../xx_archive_name_policy.h"
#include "../../xx_format_io_helpers.h"
/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * K-BOOM archives. This is a single-file compressor, not a multi-member
 * container: there is no directory, no count and no record chain, so a valid
 * file always yields exactly one record.
 *
 *   header, 12 bytes at offset 0:
 *     0x00   4  u32 LE   magic 0xA8504DA8 (bytes A8 4D 50 A8)
 *     0x04   4  u32 LE   plaintext length, read by the reference as a SIGNED
 *                        32-bit value and rejected when negative
 *     0x08   2  u16 LE   DOS date
 *     0x0a   2  u16 LE   DOS time
 *     0x0c   n  payload  K-BOOM LZW code stream, running to end-of-file
 *
 * THE ORIGINAL FILE NAME IS STORED NOWHERE. The reference reader borrows the
 * container's own file name; this reader has no access to that, so it
 * publishes a fixed placeholder instead.
 *
 * The payload codec is unlike every other LZW in the library: the dictionary
 * is an explicit trie with sibling lists, codes are a fixed 13 bits taken
 * from the top of an accumulator refilled a little-endian 16-bit word at a
 * time, a token extends the previous phrase by up to FOUR bytes, and when the
 * trie fills slots are recycled rather than the table being cleared. There is
 * no clear code and no end code, which is why the header's plaintext length
 * is load-bearing: it is the only end-of-stream signal there is.
 */

#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/formats/archive/kboom/xx_kboom.h"
#include "../../common/xx_format_options.h"

#include "xxfclib/algo/store/xx_store.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/strings/xx_string.h"
#include "xxfclib/algo/lzwvariants/xx_lzwvariants.h"
#include "../../../algo/lzwvariants/xx_kboom_internal.h"

#include <stdio.h>
#include "xxfclib/data/xx_data.h"

#define XX_KBOOM_COPY_CHUNK (64 * 1024)

typedef struct xx_kboom_member_s {
    char *name;
    int64_t header_offset;
    int64_t header_size;
    int64_t data_offset;
    int64_t compressed_size;
    int64_t uncompressed_size;
    uint32_t method;
    uint64_t timestamp;
    bool is_folder;
} xx_kboom_member;

typedef struct xx_kboom_stream_s {
    xx_kboom_member *items;
    size_t count;
    size_t index;
    int64_t archive_size;
} xx_kboom_stream;

static void xx_kboom_vtable_destroy(Abstractformat *self);

/* ------------------------------------------------------------- helpers -- */

static bool xx_kboom_read_at(Abstractformat *self, int64_t offset, uint8_t *buffer, size_t size)
{
    return xx_format_read_exact_abs(self ? self->device : NULL, offset, buffer, size, SIZE_MAX);
}

static bool xx_kboom_range_within(int64_t total, int64_t offset, int64_t size)
{
    return offset >= 0 && size >= 0 && offset <= total && size <= total - offset;
}

/* Refuse anything that would escape the extraction directory. */
static bool xx_kboom_path_safe(const char *name)
{
    return xx_archive_name_policy_ok(name, XX_NAME_LEGACY_SLASH_PARENT);
}

static void xx_kboom_stream_free(void *pointer)
{
    XX_ARCHIVE_STREAM_FREE_BODY(xx_kboom_stream)
}

/* Append a member, taking ownership of @p name. */
static bool xx_kboom_add(xx_kboom_stream *stream, const xx_kboom_member *member)
{
    xx_kboom_member *grown = (xx_kboom_member *)xx_mem_realloc(stream->items, sizeof(*grown) * (stream->count + 1U));

    if (!grown) return false;
    stream->items = grown;
    stream->items[stream->count++] = *member;
    return true;
}

#define XX_KBOOM_MIN_PACKED_SIZE 2
#define XX_KBOOM_MAX_MEMBERS 1
#define XX_KBOOM_MAX_RATIO 4096
#define XX_KBOOM_RATIO_SLACK 8192
#define XX_KBOOM_PLACEHOLDER_NAME "kboom_data"
#define XX_KBOOM_HEADER_SIZE 12
#define XX_KBOOM_MAGIC 0xA8504DA8U
#define XX_KBOOM_RAWSIZE_OFFSET 4
#define XX_KBOOM_DOSDATE_OFFSET 8
#define XX_KBOOM_DOSTIME_OFFSET 10
#define XX_KBOOM_METHOD_LZW 1U
#define XX_KBOOM_MAX_DECODED ((int64_t)256 * 1024 * 1024)

/* Forward declarations: the parse and the decode
 * call into each other's helpers. */
static xx_kboom_stream *xx_kboom_parse(Abstractformat *self, xx_pd_struct *pd);
static bool xx_kboom_decode(Abstractformat *self, const xx_kboom_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd);

/* Prefer the timestamped layout whenever its complete stream authenticates.
 * The timestamp-free variant must independently reach the declared size,
 * reference only allocated trie codes and consume its exact physical input.
 * A damaged ordinary file retains its normal layout for error reporting. */
static bool xx_kboom_pick_header(Abstractformat *self, int64_t span, size_t raw, int64_t *size, xx_pd_struct *pd)
{
    uint8_t *packed;
    size_t n;
    *size = XX_KBOOM_HEADER_SIZE;
    if (span < 10 || span - 8 > XX_KBOOM_MAX_DECODED || (pd && xx_pd_is_stopped(pd))) return false;
    n = (size_t)(span - 8);
    packed = (uint8_t *)xx_mem_alloc(n);
    if (!packed) return false;
    if (!xx_kboom_read_at(self, self->base_address + 8, packed, n)) {
        xx_mem_free(packed);
        return false;
    }
    if (!(n >= 6 && xx_kboom_decode_exact_memory(packed + 4, n - 4, NULL, raw, NULL)) && xx_kboom_decode_exact_memory(packed, n, NULL, raw, NULL)) *size = 8;
    xx_mem_free(packed);
    return !(pd && xx_pd_is_stopped(pd));
}

/* Two bytes carry enough bits for a 13-bit code plus the start of the next
 * word refill; anything shorter cannot be a stream. */
/* This container wraps exactly one payload. The cap exists because the
 * contract asks for one, not because a chain could ever grow. */
/* Decompression-bomb guard. A 13-bit code can name a phrase of at most a few
 * thousand bytes, so 4096:1 leaves ample headroom while still refusing a
 * header claiming a gigabyte behind a dozen bytes of payload. */
/* The original name is stored nowhere and this reader cannot see the
 * container's own file name, so the single record gets a fixed placeholder.
 * It is deliberately extension-less: inventing one would be a claim about
 * content the container never makes. */

static xx_kboom_stream *xx_kboom_parse(Abstractformat *self, xx_pd_struct *pd)
{
    xx_kboom_stream *stream;
    xx_kboom_member member;
    uint8_t header[XX_KBOOM_HEADER_SIZE];
    char *name;
    int64_t total;
    int64_t span;
    int64_t compressed_size;
    uint32_t raw_size;
    int64_t uncompressed_size;
    int64_t header_size;

    if (!self || !self->device || self->base_address < 0) return NULL;
    if (pd && xx_pd_is_stopped(pd)) return NULL;
    total = xx_io_total_size(self->device);
    if (total < self->base_address) return NULL;
    span = total - self->base_address;
    /* The reference demands strictly more than the header: a header with no
     * payload behind it is not an archive. */
    if (span < 10) return NULL;
    if (!xx_kboom_read_at(self, self->base_address, header, span < XX_KBOOM_HEADER_SIZE ? 8U : sizeof(header))) {
        return NULL;
    }

    /* THE ONLY STRUCTURAL GATE THIS FORMAT HAS. There is no name field, no
     * count, no directory, no checksum and no end-of-stream code - the four
     * magic bytes plus the signedness rule below are the entire defence
     * against claiming an unrelated file. They are high-entropy and
     * non-ASCII, which is what makes that just barely enough; loosening
     * either one turns this reader into a wildcard. */
    if (xx_data_get_u32(header, 4, 0, false) != XX_KBOOM_MAGIC) return NULL;

    raw_size = xx_data_get_u32(header + XX_KBOOM_RAWSIZE_OFFSET, 4, 0, false);
    /* The reference reads the length as a SIGNED 32-bit value and rejects a
     * negative one, so the top bit being set is a rejection rather than a
     * two-gigabyte member. Part of the magic's gate: it rules out half of
     * all random words at this offset. */
    if ((raw_size & 0x80000000U) != 0U) return NULL;
    uncompressed_size = (int64_t)raw_size;
    /* A zero plaintext length would make extraction write an empty file and
     * call it success, so it is a reject rather than an empty member. */
    if (uncompressed_size < 1) return NULL;
    if (uncompressed_size > XX_KBOOM_MAX_DECODED) return NULL;

    /* The payload is everything behind the header: the container stores no
     * packed size, so end-of-file is the only boundary there is. */
    if (!xx_kboom_pick_header(self, span, (size_t)uncompressed_size, &header_size, pd)) return NULL;
    compressed_size = span - header_size;
    if (compressed_size < XX_KBOOM_MIN_PACKED_SIZE) return NULL;
    if (compressed_size > XX_KBOOM_MAX_DECODED) return NULL;
    if (uncompressed_size > (compressed_size * XX_KBOOM_MAX_RATIO) + XX_KBOOM_RATIO_SLACK) {
        return NULL;
    }
    if (!xx_kboom_range_within(span, header_size, compressed_size)) {
        return NULL;
    }

    stream = (xx_kboom_stream *)xx_mem_alloc(sizeof(*stream));
    if (!stream) return NULL;
    xx_mem_zero(stream, sizeof(*stream));

    name = xx_str_dup(XX_KBOOM_PLACEHOLDER_NAME);
    if (!name) goto fail;
    if (!xx_kboom_path_safe(name)) {
        xx_str_free(name);
        goto fail;
    }

    xx_mem_zero(&member, sizeof(member));
    member.name = name;
    member.header_offset = self->base_address;
    member.header_size = header_size;
    member.data_offset = self->base_address + header_size;
    member.compressed_size = compressed_size;
    member.uncompressed_size = uncompressed_size;
    member.method = XX_KBOOM_METHOD_LZW;
    /* Published as (date << 16) | time. The header stores the date word
     * first and the time word second, the reverse of the packed DOS order,
     * and swapping them yields plausible nonsense rather than an error. */
    member.timestamp = header_size == XX_KBOOM_HEADER_SIZE ? ((uint64_t)xx_data_get_u16(header + XX_KBOOM_DOSDATE_OFFSET, 2, 0, false) << 16) |
                                                                 (uint64_t)xx_data_get_u16(header + XX_KBOOM_DOSTIME_OFFSET, 2, 0, false)
                                                           : 0;
    /* The wrapper has no directory entries and never will: it holds one
     * file. */
    member.is_folder = false;

    if (!xx_kboom_add(stream, &member)) {
        xx_str_free(name);
        goto fail;
    }
    if (stream->count != (size_t)XX_KBOOM_MAX_MEMBERS) goto fail;
    stream->archive_size = span;
    return stream;

fail:
    xx_kboom_stream_free(stream);
    return NULL;
}

/* The container carries no method field at all - the magic is the codec - so
 * parse stamps this one synthetic value and decode refuses anything else.
 * Treating an unrecognised value as stored would hand the caller garbage
 * that looks exactly like data. */

/* The plaintext length is attacker-controlled, so the allocation it drives
 * is capped. */

/* The single payload is a complete K-BOOM LZW stream whose plaintext length
 * only the header knows: the codec has no end code, so it stops because the
 * declared length was reached and for no other reason. */
static bool xx_kboom_decode(Abstractformat *self, const xx_kboom_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd)
{
    uint8_t *input;
    uint8_t *output;
    size_t written = 0U;

    *out = NULL;
    *out_size = 0U;
    if (!self || !member) return false;
    if (pd && xx_pd_is_stopped(pd)) return false;
    if (member->method != XX_KBOOM_METHOD_LZW) return false;
    if (member->compressed_size < 1 || member->uncompressed_size < 1) {
        return false;
    }
    if (member->compressed_size > XX_KBOOM_MAX_DECODED || member->uncompressed_size > XX_KBOOM_MAX_DECODED) {
        return false;
    }

    input = (uint8_t *)xx_mem_alloc((size_t)member->compressed_size);
    if (!input) return false;
    if (!xx_kboom_read_at(self, member->data_offset, input, (size_t)member->compressed_size)) {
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
    /* Exactly the declared plaintext length, or nothing. The format carries
     * no checksum, so this equality is the whole of extraction's correctness
     * check, and a short decode reported as success is the one failure the
     * caller cannot detect.
     *
     * The codec itself already absorbs the reference's one quirk - a final
     * phrase that runs past the declared size is truncated, not failed - so
     * a `false` here is a genuinely broken stream, never that quirk. */
    if (!(member->header_size == 8 ? xx_kboom_decode_exact_memory(input, (size_t)member->compressed_size, output, (size_t)member->uncompressed_size, &written)
                                   : xx_lzwvariants_kboom_decode_memory(input, (size_t)member->compressed_size, output, (size_t)member->uncompressed_size, &written)) ||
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

void xx_kboom_init(xx_kboom *archive, xx_io_device *device, int64_t base_address)
XX_ARCHIVE_INIT_BODY(archive, device, base_address, XX_ENDIAN_LITTLE, XX_FILE_TYPE_KBOOM,
    "application/x-kboom", "kbm", xx_kboom, archive->format.destroy = xx_kboom_vtable_destroy;)

xx_kboom *xx_kboom_create(xx_io_device *device, int64_t base_address)
{
    xx_kboom *archive = (xx_kboom *)xx_mem_alloc(sizeof(*archive));

    if (!archive) return NULL;
    xx_kboom_init(archive, device, base_address);
    return archive;
}

void xx_kboom_destroy(xx_kboom *archive)
XX_ARCHIVE_DESTROY_BODY(archive)

void xx_kboom_free(xx_kboom *archive)
XX_ARCHIVE_FREE_BODY(archive, xx_kboom_destroy)

static void xx_kboom_vtable_destroy(Abstractformat *self)
{
    xx_kboom_destroy((xx_kboom *)self);
}

/* -------------------------------------------------------------- format -- */

bool xx_kboom_check_is_valid(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_VALID_BODY(xx_kboom_stream, xx_kboom_parse, xx_kboom_stream_free)
}

bool xx_kboom_handle_base_info(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_HANDLE_BASE_BODY(xx_kboom, xx_kboom_stream, xx_kboom_parse, xx_kboom_stream_free)
}

int64_t xx_kboom_get_format_size(Abstractformat *self, xx_pd_struct *pd)
{
    return xx_archive_size_cached(self, pd, 0, true);
}

uint64_t xx_kboom_get_number_of_archive_records(Abstractformat *self, xx_pd_struct *pd)
{
    if (!self || (!self->base_info_handled && !xx_format_handle_base_info(self, pd))) {
        return 0U;
    }
    return self->is_valid ? ((xx_kboom *)self)->number_of_records : 0U;
}

/* ------------------------------------------------------------- records -- */

static bool xx_kboom_set_record(xx_archive_record *record, const xx_kboom_member *member)
{
    xx_archive_record_cleanup(record);
    xx_archive_record_init(record);
    record->header_offset = member->header_offset;
    record->header_size = member->header_size;
    record->data_offset = member->data_offset;
    record->compressed_size = member->compressed_size;
    return xx_archive_record_set_original_name(record, member->name) &&
           xx_archive_record_set_meta_u64(record, XX_META_ID_COMPRESSED_SIZE, (uint64_t)member->compressed_size) &&
           xx_archive_record_set_meta_u64(record, XX_META_ID_UNCOMPRESSED_SIZE, (uint64_t)member->uncompressed_size) &&
           xx_archive_record_set_meta_u64(record, XX_META_ID_COMPRESSION_METHOD, member->method) &&
           (member->header_size != XX_KBOOM_HEADER_SIZE || xx_archive_record_set_meta_u64(record, XX_META_ID_TIMESTAMP, member->timestamp)) &&
           /* Also the packed DOS words: the listing reads TIMESTAMP as Unix seconds. */
           (member->header_size != XX_KBOOM_HEADER_SIZE || (xx_archive_record_set_meta_u64(record, XX_META_ID_LAST_MOD_DATE, (member->timestamp >> 16) & 0xFFFFU) &&
                                                            xx_archive_record_set_meta_u64(record, XX_META_ID_LAST_MOD_TIME, member->timestamp & 0xFFFFU))) &&
           xx_archive_record_set_meta_bool(record, XX_META_ID_IS_FOLDER, member->is_folder) && xx_archive_record_set_meta_bool(record, XX_META_ID_IS_ENCRYPTED, false);
}

xx_archive_record_state *xx_kboom_create_archive_records_reading(Abstractformat *self, const xx_list_s *options, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_CREATE_BODY(xx_kboom_stream, xx_kboom_parse, xx_kboom_stream_free, xx_kboom_set_record)
}

const xx_archive_record *xx_kboom_get_current_archive_record(Abstractformat *self, xx_archive_record_state *state)
{
    return self && state && state->format == self && state->has_record ? &state->current_record : NULL;
}

bool xx_kboom_archive_record_move_to_next(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_NEXT_BODY(xx_kboom_stream, xx_kboom_set_record)
}

XX_ARCHIVE_DEFINE_DECODED_UNPACK_ADAPTERS(xx_kboom_unpack_current_archive_record_b14, xx_kboom_stream, xx_kboom_member, xx_kboom_decode, xx_kboom_path_safe)
bool xx_kboom_unpack_current_archive_record(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    return xx_archive_unpack_decoded_legacy(self, state, &xx_kboom_unpack_current_archive_record_b14_ops, pd);
}

void xx_kboom_free_archive_records_reading(Abstractformat *self, xx_archive_record_state *state)
{
    (void)self;
    xx_archive_record_state_free(state);
}
