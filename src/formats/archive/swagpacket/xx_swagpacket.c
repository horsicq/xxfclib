/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * SWAG packets, as written by SWAGOLX.EXE (GDSOFT, 1993).
 *
 * The whole file is a chain of 128-byte blocks and every field in it is
 * space-padded ASCII -- there is not a single binary integer anywhere.
 *
 * Block 0 is the file header:
 *
 *   +0x00  banner, "SWAGOLX.EXE (c) 1993 GDSOFT  ALL RIGHTS RESERVED" (48)
 *   +0x30  one space
 *   +0x31  snippet count, 5 ASCII digits then spaces
 *   +0x36  nine spaces
 *   +0x3F  packet title (65)        -> 48 + 1 + 5 + 9 + 65 = 128
 *
 * Each member then starts on a 128-byte header block of its own:
 *
 *   +0x00  index, 8 bytes, the 1-based ordinal of the member
 *   +0x08  date, 8 bytes, "MM-DD-YY"
 *   +0x10  time, 5 bytes, "HH:MM"
 *   +0x15  author (25)
 *   +0x2E  contributor (25)
 *   +0x47  subject (25)
 *   +0x60  keyword (20)
 *   +0x74  block count, 7 ASCII digits then spaces
 *   +0x7B  four opaque bytes
 *   +0x7F  one space, a fixed separator
 *
 * The block count covers the member header itself, so the snippet occupies
 * the (count - 1) blocks that follow the header and the next member's header
 * begins count blocks on. The chain has to land exactly on end of file.
 *
 * SWAGOLX stores no member name, so members are numbered NNNN.pas, matching
 * the reference reader.
 *
 * The snippet is text, and the blocks are only its storage:
 *
 *   - the text ends at the first 0x1A of the region. SWAGOLX writes whole
 *     blocks, so the rest of the last block is filler (0x1A and spaces in
 *     every known packet) and is not part of the member;
 *   - spaces directly in front of that end are block padding as well and are
 *     dropped (a region without a 0x1A is trimmed the same way);
 *   - lines end with the single byte 0xE3, which is published as CR (0x0D),
 *     one byte for one byte.
 *
 * This is the reference reader's rule (XSwagPacket::trimmedTextSize and
 * decodeMember). The member's unpacked size is the text length; its packed
 * size is the block region on disk.
 */

#include "../../xx_archive_reader_common.h"
#include "../../xx_archive_unpack_helpers.h"
#include "../../xx_archive_reader_templates.h"
#include "../../xx_archive_record_helpers.h"
#include "../../xx_archive_name_policy.h"
#include "../../xx_format_io_helpers.h"
#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/formats/archive/swagpacket/xx_swagpacket.h"
#include "../../common/xx_format_options.h"

#include "xxfclib/algo/store/xx_store.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/strings/xx_string.h"

#include <stdio.h>

#define XX_SWAGPACKET_COPY_CHUNK (64 * 1024)

typedef struct xx_swagpacket_member_s {
    char *name;
    int64_t header_offset;
    int64_t header_size;
    int64_t data_offset;
    int64_t compressed_size;
    int64_t uncompressed_size;
    uint32_t method;
    uint64_t timestamp;
    bool is_folder;
} xx_swagpacket_member;

typedef struct xx_swagpacket_stream_s {
    xx_swagpacket_member *items;
    size_t count;
    size_t index;
    int64_t archive_size;
} xx_swagpacket_stream;

static void xx_swagpacket_vtable_destroy(Abstractformat *self);

/* ------------------------------------------------------------- helpers -- */

static bool xx_swagpacket_read_at(Abstractformat *self, int64_t offset, uint8_t *buffer, size_t size)
{
    return xx_format_read_exact_abs(self ? self->device : NULL, offset, buffer, size, SIZE_MAX);
}

static bool xx_swagpacket_range_within(int64_t total, int64_t offset, int64_t size)
{
    return offset >= 0 && size >= 0 && offset <= total && size <= total - offset;
}

/* Refuse anything that would escape the extraction directory. */
static bool xx_swagpacket_path_safe(const char *name)
{
    return xx_archive_name_policy_ok(name, XX_NAME_LEGACY_SLASH_PARENT);
}

static void xx_swagpacket_stream_free(void *pointer)
{
    XX_ARCHIVE_STREAM_FREE_BODY(xx_swagpacket_stream)
}

/* Append a member, taking ownership of @p name. */
static bool xx_swagpacket_add(xx_swagpacket_stream *stream, const xx_swagpacket_member *member)
{
    xx_swagpacket_member *grown = (xx_swagpacket_member *)xx_mem_realloc(stream->items, sizeof(*grown) * (stream->count + 1U));

    if (!grown) return false;
    stream->items = grown;
    stream->items[stream->count++] = *member;
    return true;
}

#define XX_SWAGPACKET_TEXT_END 0x1AU
#define XX_SWAGPACKET_TEXT_EOL 0xE3U
#define XX_SWAGPACKET_TEXT_EOL_OUT 0x0DU

/* Length of the snippet text inside its block region: up to the first 0x1A,
 * without the spaces directly in front of it. The region is read in pieces,
 * so nothing is allocated from the block count. `region` has been checked
 * against the file by the caller. */
static bool xx_swagpacket_text_size(Abstractformat *self, int64_t offset, int64_t region, uint8_t *chunk, int64_t *text_size, xx_pd_struct *pd)
{
    int64_t done = 0;
    int64_t size = 0;

    while (done < region) {
        size_t amount = (size_t)(region - done < (int64_t)XX_SWAGPACKET_COPY_CHUNK ? region - done : (int64_t)XX_SWAGPACKET_COPY_CHUNK);
        size_t i;

        if (pd && xx_pd_is_stopped(pd)) return false;
        if (!xx_swagpacket_read_at(self, offset + done, chunk, amount)) return false;
        for (i = 0U; i < amount; ++i) {
            if (chunk[i] == XX_SWAGPACKET_TEXT_END) {
                *text_size = size;
                return true;
            }
            /* `size` stays behind the last byte that is not a space. */
            if (chunk[i] != (uint8_t)' ') size = done + (int64_t)i + 1;
        }
        done += (int64_t)amount;
    }
    *text_size = size;
    return true;
}

/* The member is the snippet text: the region up to the length the parse
 * measured, with the 0xE3 line ends published as CR. */
static bool xx_swagpacket_decode(Abstractformat *self, const xx_swagpacket_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd)
{
    uint8_t *buffer;
    size_t size;
    size_t i;

    *out = NULL;
    *out_size = 0U;
    if (member->compressed_size < 0 || (uint64_t)member->compressed_size > (uint64_t)SIZE_MAX) {
        return false;
    }
    /* The text lies inside its region; the parse capped the region. */
    if (member->uncompressed_size < 0 || member->uncompressed_size > member->compressed_size) return false;
    size = (size_t)member->uncompressed_size;
    buffer = (uint8_t *)xx_mem_alloc(size != 0U ? size : 1U);
    if (!buffer) return false;
    if (size != 0U && ((pd && xx_pd_is_stopped(pd)) || !xx_swagpacket_read_at(self, member->data_offset, buffer, size))) {
        xx_mem_free(buffer);
        return false;
    }
    for (i = 0U; i < size; ++i) {
        /* The text cannot hold its own terminator: a 0x1A here means the
         * file is not the one the parse measured. */
        if (buffer[i] == XX_SWAGPACKET_TEXT_END) {
            xx_mem_free(buffer);
            return false;
        }
        if (buffer[i] == XX_SWAGPACKET_TEXT_EOL) buffer[i] = XX_SWAGPACKET_TEXT_EOL_OUT;
    }
    *out = buffer;
    *out_size = size;
    return true;
}

#define XX_SWAGPACKET_BLOCK_SIZE 128
#define XX_SWAGPACKET_BANNER_SIZE 48
#define XX_SWAGPACKET_BANNER_PAD_OFFSET 0x30
#define XX_SWAGPACKET_COUNT_OFFSET 0x31
#define XX_SWAGPACKET_COUNT_SIZE 5
#define XX_SWAGPACKET_GAP_OFFSET 0x36
#define XX_SWAGPACKET_GAP_SIZE 9
#define XX_SWAGPACKET_REC_INDEX_OFFSET 0x00
#define XX_SWAGPACKET_REC_INDEX_SIZE 8
#define XX_SWAGPACKET_REC_DATE_OFFSET 0x08
#define XX_SWAGPACKET_REC_TIME_OFFSET 0x10
#define XX_SWAGPACKET_REC_BLOCKS_OFFSET 0x74
#define XX_SWAGPACKET_REC_BLOCKS_SIZE 7
#define XX_SWAGPACKET_REC_TAIL_OFFSET 0x7F
#define XX_SWAGPACKET_MAX_BLOCKS 9999999
#define XX_SWAGPACKET_MAX_REGION 0x4000000
#define XX_SWAGPACKET_MAX_MEMBERS 99999
#define XX_SWAGPACKET_NAME_SIZE 16
#define XX_SWAGPACKET_NAME_DIGITS 4

/* No little/big-endian readers are declared here on purpose: every numeric
 * field in a SWAG packet is space-padded ASCII decimal, so there is no
 * multi-byte word anywhere in the container to decode. */

static bool xx_swagpacket_is_spaces(const uint8_t *block, int32_t offset, int32_t size)
{
    int32_t i;

    for (i = 0; i < size; ++i) {
        if (block[offset + i] != (uint8_t)' ') return false;
    }
    return true;
}

/* A space-padded unsigned decimal: digits first, spaces after, nothing else.
 * An empty field fails, so a blank block count can never read as zero and
 * stall the walk. */
static bool xx_swagpacket_field_number(const uint8_t *block, int32_t offset, int32_t size, int64_t *result)
{
    int64_t value = 0;
    int32_t digits = 0;
    bool padding = false;
    int32_t i;

    for (i = 0; i < size; ++i) {
        uint8_t character = block[offset + i];

        if (character == (uint8_t)' ') {
            padding = true;
        } else if (character >= (uint8_t)'0' && character <= (uint8_t)'9' && !padding) {
            value = value * 10 + (int64_t)(character - (uint8_t)'0');
            ++digits;
            if (value > (int64_t)XX_SWAGPACKET_MAX_BLOCKS) return false;
        } else {
            return false;
        }
    }
    if (digits == 0) return false;
    *result = value;
    return true;
}

/* The index field is written with an arbitrary amount of padding on either
 * side, so it is compared trimmed. It must be the plain 1-based ordinal with
 * no leading zeros -- that is what the reference's string compare against the
 * decimal ordinal amounts to. */
static bool xx_swagpacket_index_is(const uint8_t *block, int64_t expected)
{
    int64_t value = 0;
    int32_t i = 0;
    int32_t digits = 0;

    while (i < XX_SWAGPACKET_REC_INDEX_SIZE && block[XX_SWAGPACKET_REC_INDEX_OFFSET + i] == (uint8_t)' ') {
        ++i;
    }
    while (i < XX_SWAGPACKET_REC_INDEX_SIZE) {
        uint8_t character = block[XX_SWAGPACKET_REC_INDEX_OFFSET + i];

        if (character < (uint8_t)'0' || character > (uint8_t)'9') break;
        /* A leading zero would not compare equal to the decimal ordinal. */
        if (digits == 0 && character == (uint8_t)'0') return false;
        value = value * 10 + (int64_t)(character - (uint8_t)'0');
        if (value > (int64_t)XX_SWAGPACKET_MAX_MEMBERS) return false;
        ++digits;
        ++i;
    }
    if (digits == 0) return false;
    while (i < XX_SWAGPACKET_REC_INDEX_SIZE) {
        if (block[XX_SWAGPACKET_REC_INDEX_OFFSET + i] != (uint8_t)' ') {
            return false;
        }
        ++i;
    }
    return value == expected;
}

static bool xx_swagpacket_two_digits(const uint8_t *block, int32_t offset)
{
    return block[offset] >= (uint8_t)'0' && block[offset] <= (uint8_t)'9' && block[offset + 1] >= (uint8_t)'0' && block[offset + 1] <= (uint8_t)'9';
}

/* "MM-DD-YY" at +0x08 and "HH:MM" at +0x10, both fixed width with fixed
 * separators. The reference parses the components with a permissive integer
 * conversion that would also swallow a space; SWAGOLX always zero-pads, so
 * digits are required here. Calendar validity is deliberately not enforced,
 * matching the reference walk, which only rejects an unparsable stamp. */
static bool xx_swagpacket_stamp_ok(const uint8_t *block)
{
    if (block[XX_SWAGPACKET_REC_DATE_OFFSET + 2] != (uint8_t)'-') return false;
    if (block[XX_SWAGPACKET_REC_DATE_OFFSET + 5] != (uint8_t)'-') return false;
    if (!xx_swagpacket_two_digits(block, XX_SWAGPACKET_REC_DATE_OFFSET)) {
        return false;
    }
    if (!xx_swagpacket_two_digits(block, XX_SWAGPACKET_REC_DATE_OFFSET + 3)) {
        return false;
    }
    if (!xx_swagpacket_two_digits(block, XX_SWAGPACKET_REC_DATE_OFFSET + 6)) {
        return false;
    }
    if (block[XX_SWAGPACKET_REC_TIME_OFFSET + 2] != (uint8_t)':') return false;
    if (!xx_swagpacket_two_digits(block, XX_SWAGPACKET_REC_TIME_OFFSET)) {
        return false;
    }
    if (!xx_swagpacket_two_digits(block, XX_SWAGPACKET_REC_TIME_OFFSET + 3)) {
        return false;
    }
    return true;
}

/* The format stores no member name at all, so the ordinal is the only stable
 * naming available; it is zero-padded to four digits like the reference. The
 * digits are emitted by hand rather than through a format string so the width
 * behaviour does not depend on the runtime printf subset. */
static bool xx_swagpacket_make_name(int64_t ordinal, char *buffer)
{
    char digits[24];
    int32_t count = 0;
    int32_t length = 0;
    int32_t i;

    if (ordinal <= 0) return false;
    while (ordinal > 0 && count < (int32_t)sizeof(digits)) {
        digits[count++] = (char)('0' + (int32_t)(ordinal % 10));
        ordinal /= 10;
    }
    if (ordinal != 0) return false;
    while (length < XX_SWAGPACKET_NAME_DIGITS - count) buffer[length++] = '0';
    for (i = count; i > 0; --i) buffer[length++] = digits[i - 1];
    buffer[length++] = '.';
    buffer[length++] = 'p';
    buffer[length++] = 'a';
    buffer[length++] = 's';
    buffer[length] = '\0';
    return true;
}

static xx_swagpacket_stream *xx_swagpacket_parse(Abstractformat *self, xx_pd_struct *pd)
{
    xx_swagpacket_stream *stream = NULL;
    uint8_t block[XX_SWAGPACKET_BLOCK_SIZE];
    char name[XX_SWAGPACKET_NAME_SIZE];
    int64_t total;
    int64_t span;
    int64_t offset;
    int64_t count = 0;
    int64_t i;

    if (!self || !self->device || self->base_address < 0) return NULL;
    total = xx_io_total_size(self->device);
    if (total < self->base_address) return NULL;
    span = total - self->base_address;
    /* A packet needs the file header block plus at least one member block. */
    if (span < (int64_t)XX_SWAGPACKET_BLOCK_SIZE * 2) return NULL;

    if (!xx_swagpacket_read_at(self, self->base_address, block, sizeof(block))) {
        return NULL;
    }
    /* The 48-byte banner is the only magic the format has, and it is written
     * verbatim by SWAGOLX.EXE. Everything else in this function is shape, so
     * shortening this compare is what would let noise in. */
    if (xx_rt_memcmp(block, "SWAGOLX.EXE (c) 1993 GDSOFT  ALL RIGHTS RESERVED", XX_SWAGPACKET_BANNER_SIZE) != 0) {
        return NULL;
    }
    if (block[XX_SWAGPACKET_BANNER_PAD_OFFSET] != (uint8_t)' ') return NULL;
    /* Nine fixed spaces between the count and the title: a cheap check that
     * the header block really has this layout and not merely the banner. */
    if (!xx_swagpacket_is_spaces(block, XX_SWAGPACKET_GAP_OFFSET, XX_SWAGPACKET_GAP_SIZE)) {
        return NULL;
    }
    if (!xx_swagpacket_field_number(block, XX_SWAGPACKET_COUNT_OFFSET, XX_SWAGPACKET_COUNT_SIZE, &count)) {
        return NULL;
    }
    /* The field is five digits wide, so the cap is the field, not a policy. */
    if (count < 1 || count > (int64_t)XX_SWAGPACKET_MAX_MEMBERS) return NULL;

    stream = (xx_swagpacket_stream *)xx_mem_alloc(sizeof(*stream));
    if (!stream) return NULL;
    xx_mem_zero(stream, sizeof(*stream));

    offset = XX_SWAGPACKET_BLOCK_SIZE;
    for (i = 0; i < count; ++i) {
        xx_swagpacket_member member;
        int64_t blocks = 0;
        int64_t region;

        if (pd && xx_pd_is_stopped(pd)) goto fail;
        if (!xx_swagpacket_range_within(span, offset, XX_SWAGPACKET_BLOCK_SIZE)) {
            goto fail;
        }
        if (!xx_swagpacket_read_at(self, self->base_address + offset, block, sizeof(block))) {
            goto fail;
        }

        if (!xx_swagpacket_field_number(block, XX_SWAGPACKET_REC_BLOCKS_OFFSET, XX_SWAGPACKET_REC_BLOCKS_SIZE, &blocks)) {
            goto fail;
        }
        /* The block count covers the member header too, so even a payload-less
         * member is two blocks. One block means a corrupt or misidentified
         * file, and zero would never advance the walk. */
        if (blocks < 2) goto fail;
        /* The last byte of the header block is a fixed separator space -- the
         * cheapest structural cross-check the format offers, and the one that
         * catches a header block whose fields happen to parse. */
        if (block[XX_SWAGPACKET_REC_TAIL_OFFSET] != (uint8_t)' ') goto fail;
        /* The index is a plain 1-based ordinal on every member of every known
         * packet. Requiring it turns a chance banner match inside an unrelated
         * file into a reject instead of a garbage listing. */
        if (!xx_swagpacket_index_is(block, i + 1)) goto fail;
        if (!xx_swagpacket_stamp_ok(block)) goto fail;

        region = (blocks - 1) * (int64_t)XX_SWAGPACKET_BLOCK_SIZE;
        /* Per-member sanity cap: the 7-digit field can describe a gigabyte of
         * snippet, which no packet has. */
        if (region > (int64_t)XX_SWAGPACKET_MAX_REGION) goto fail;
        if (!xx_swagpacket_range_within(span, offset + XX_SWAGPACKET_BLOCK_SIZE, region)) {
            goto fail;
        }

        if (stream->count >= (size_t)XX_SWAGPACKET_MAX_MEMBERS) goto fail;
        /* Generated from the ordinal, so it is ASCII by construction; there is
         * no stored name whose bytes could need screening. */
        if (!xx_swagpacket_make_name(i + 1, name)) goto fail;

        xx_mem_zero(&member, sizeof(member));
        member.name = xx_str_dup(name);
        if (!member.name) goto fail;
        member.header_offset = self->base_address + offset;
        member.header_size = XX_SWAGPACKET_BLOCK_SIZE;
        member.data_offset = self->base_address + offset + XX_SWAGPACKET_BLOCK_SIZE;
        member.compressed_size = region;
        /* Replaced by the text length once the whole chain has been accepted. */
        member.uncompressed_size = region;
        /* The stamp is validated above but not published: the packet records
         * only "MM-DD-YY HH:MM" with a two-digit year and no zone, so there is
         * no epoch value to hand over that would not be invented here. */
        member.timestamp = 0;
        member.is_folder = false;
        if (!xx_swagpacket_add(stream, &member)) {
            xx_str_free(member.name);
            goto fail;
        }

        offset += blocks * (int64_t)XX_SWAGPACKET_BLOCK_SIZE;
        if (offset > span) goto fail;
    }

    if (stream->count == 0U) goto fail;
    /* The declared snippet count and the block chain have to agree with the
     * file size exactly. Every known packet ends on the last member's last
     * block, so a short or long tail is a reject rather than an overlay --
     * and this is the check that makes a banner embedded in a larger file fail
     * instead of listing whatever follows it. */
    if (offset != span) goto fail;
    /* Only now, with the chain accepted, are the regions read: each member is
     * as long as its text, not as its blocks. One bounded buffer serves all
     * of them, and the regions together are smaller than the file. */
    {
        uint8_t *chunk = (uint8_t *)xx_mem_alloc(XX_SWAGPACKET_COPY_CHUNK);
        size_t index;
        bool measured = chunk != NULL;

        for (index = 0U; measured && index < stream->count; ++index) {
            xx_swagpacket_member *member = &stream->items[index];
            measured = xx_swagpacket_text_size(self, member->data_offset, member->compressed_size, chunk, &member->uncompressed_size, pd);
        }
        xx_mem_free(chunk);
        if (!measured) goto fail;
    }
    stream->archive_size = span;
    return stream;

fail:
    xx_swagpacket_stream_free(stream);
    return NULL;
}

/* ---------------------------------------------------------- lifecycle --- */

void xx_swagpacket_init(xx_swagpacket *archive, xx_io_device *device, int64_t base_address)
XX_ARCHIVE_INIT_BODY(archive, device, base_address, XX_ENDIAN_LITTLE, XX_FILE_TYPE_SWAGPACKET,
    "application/x-swag-packet", "swg", xx_swagpacket, archive->format.destroy = xx_swagpacket_vtable_destroy;)

xx_swagpacket *xx_swagpacket_create(xx_io_device *device, int64_t base_address)
XX_ARCHIVE_CREATE_EARLY_BODY(xx_swagpacket, archive, xx_swagpacket_init, device, base_address)

void xx_swagpacket_destroy(xx_swagpacket *archive)
XX_ARCHIVE_DESTROY_BODY(archive)

void xx_swagpacket_free(xx_swagpacket *archive)
XX_ARCHIVE_FREE_BODY(archive, xx_swagpacket_destroy)

static void xx_swagpacket_vtable_destroy(Abstractformat *self)
{
    xx_swagpacket_destroy((xx_swagpacket *)self);
}

/* -------------------------------------------------------------- format -- */

bool xx_swagpacket_check_is_valid(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_VALID_BODY(xx_swagpacket_stream, xx_swagpacket_parse, xx_swagpacket_stream_free)
}

bool xx_swagpacket_handle_base_info(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_HANDLE_BASE_BODY(xx_swagpacket, xx_swagpacket_stream, xx_swagpacket_parse, xx_swagpacket_stream_free)
}

int64_t xx_swagpacket_get_format_size(Abstractformat *self, xx_pd_struct *pd)
{
    return xx_archive_size_cached(self, pd, 0, true);
}

uint64_t xx_swagpacket_get_number_of_archive_records(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_COUNT_CACHED_BODY(self, pd, ((xx_swagpacket *)self)->number_of_records, true)
}

/* ------------------------------------------------------------- records -- */

static bool xx_swagpacket_set_record(xx_archive_record *record, const xx_swagpacket_member *member)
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

xx_archive_record_state *xx_swagpacket_create_archive_records_reading(Abstractformat *self, const xx_list_s *options, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_CREATE_BODY(xx_swagpacket_stream, xx_swagpacket_parse, xx_swagpacket_stream_free, xx_swagpacket_set_record)
}

const xx_archive_record *xx_swagpacket_get_current_archive_record(Abstractformat *self, xx_archive_record_state *state)
{
    return self && state && state->format == self && state->has_record ? &state->current_record : NULL;
}

bool xx_swagpacket_archive_record_move_to_next(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_NEXT_BODY(xx_swagpacket_stream, xx_swagpacket_set_record)
}

XX_ARCHIVE_DEFINE_DECODED_UNPACK_ADAPTERS(xx_swagpacket_unpack, xx_swagpacket_stream, xx_swagpacket_member, xx_swagpacket_decode, xx_swagpacket_path_safe)
bool xx_swagpacket_unpack_current_archive_record(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    return xx_archive_unpack_decoded_legacy(self, state, &xx_swagpacket_unpack_ops, pd);
}

void xx_swagpacket_free_archive_records_reading(Abstractformat *self, xx_archive_record_state *state)
{
    (void)self;
    xx_archive_record_state_free(state);
}
