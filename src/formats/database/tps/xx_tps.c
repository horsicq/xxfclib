#include "../../xx_archive_reader_common.h"
#include "../../xx_archive_unpack_helpers.h"
#include "../../xx_archive_reader_templates.h"
#include "../../xx_archive_record_helpers.h"
#include "../../xx_archive_name_policy.h"
#include "../../xx_format_io_helpers.h"
/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * TPS (Clarion / TopSpeed) archives.
 *
 *   banner, 4 bytes at the base address:  "TPS" 0x1a
 *
 * then a chain of 0x16-byte directory entries, each followed IMMEDIATELY by
 * its own payload -- there is no separate directory region:
 *
 *     +0x00  u8   entry tag; MUST be 0x02
 *     +0x01  u8   name length, 1..12
 *     +0x02  12   the name, Latin-1, NOT NUL terminated, padded
 *     +0x0e  i32  the coded length plus four, SIGNED and sometimes negative
 *     +0x12  u32  the uncompressed length, stored XOR 0x80808080
 *
 * and the chain is closed by a single 0x04 byte when one byte is left over.
 *
 * TWO FIELDS NEED CARE.
 *
 * The dword at +0x0e is signed and may be negative; the reference takes its
 * absolute value and subtracts four.  Reading it as unsigned turns a negative
 * entry into a four-gigabyte member and ends the walk there.
 *
 * The dword at +0x12 is the plaintext length XOR 0x80808080 -- and it is also,
 * un-XORed, the first four bytes fed to the member's first framing checksum,
 * which is why the codec takes it as an input rather than measuring.
 *
 * The ON-DISK length of a member is NOT stored anywhere.  It is derived:
 * the coded bytes, plus one check byte per 0x4000-byte block, plus the single
 * 0x01 end marker, with the block counter starting at four because the size
 * dword above is charged to the first block.  That arithmetic is directory
 * layout, not decompression, so it lives here; the framing it describes is
 * verified by the codec.
 */

#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/formats/database/tps/xx_tps.h"
#include "../../common/xx_format_options.h"

#include "xxfclib/algo/store/xx_store.h"
#include "xxfclib/algo/tps/xx_tps.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/strings/xx_string.h"

#include <stdio.h>
#include "xxfclib/data/xx_data.h"

typedef struct xx_tps_member_s {
    char *name;
    int64_t header_offset;
    int64_t header_size;
    int64_t data_offset;
    int64_t compressed_size;
    int64_t uncompressed_size;
    uint32_t method;
    uint64_t timestamp;
    bool is_folder;
} xx_tps_member;

typedef struct xx_tps_stream_s {
    xx_tps_member *items;
    size_t count;
    size_t index;
    int64_t archive_size;
} xx_tps_stream;

static void xx_tps_vtable_destroy(Abstractformat *self);

/* ------------------------------------------------------------- helpers -- */

static bool xx_tps_read_at(Abstractformat *self, int64_t offset, uint8_t *buffer, size_t size)
{
    return xx_format_read_exact_abs(self ? self->device : NULL, offset, buffer, size, SIZE_MAX);
}

static bool xx_tps_range_within(int64_t total, int64_t offset, int64_t size)
{
    return offset >= 0 && size >= 0 && offset <= total && size <= total - offset;
}

/* Refuse anything that would escape the extraction directory. */
static bool xx_tps_path_safe(const char *name)
{
    return xx_archive_name_policy_ok(name, XX_NAME_LEGACY_SLASH_PARENT);
}

static void xx_tps_stream_free(void *pointer)
{
    XX_ARCHIVE_STREAM_FREE_BODY(xx_tps_stream)
}

static bool xx_tps_add(xx_tps_stream *stream, const xx_tps_member *member)
{
    xx_tps_member *grown = (xx_tps_member *)xx_mem_realloc(stream->items, sizeof(*grown) * (stream->count + 1U));

    if (!grown) return false;
    stream->items = grown;
    stream->items[stream->count++] = *member;
    return true;
}

#define XX_TPS_MAGIC_SIZE 4
#define XX_TPS_ENTRY_SIZE 0x16
#define XX_TPS_OFFSET_NAME 0x02
#define XX_TPS_MAX_NAME 12
#define XX_TPS_OFFSET_CODED 0x0E
#define XX_TPS_OFFSET_UNCOMPRESSED 0x12
#define XX_TPS_ENTRY_TAG 0x02U
#define XX_TPS_END_TAG 0x04U
#define XX_TPS_MAX_MEMBERS 100000
/* The framing block size the check bytes are spaced at. */
#define XX_TPS_BLOCK_SIZE ((int64_t)0x4000)
/* The four bytes of the uncompressed-size dword charged to block zero. */
#define XX_TPS_SIZE_DWORD 4
/* The stored plaintext mask. */
#define XX_TPS_SIZE_MASK 0x80808080U
/* Bounds what a corrupt directory entry may ask an extraction to allocate. */
#define XX_TPS_MAX_MEMBER_SIZE ((int64_t)0x10000000)
/* One method, published so a listing has something to show. */
#define XX_TPS_METHOD_LZHUF 1U

static const uint8_t XX_TPS_MAGIC[XX_TPS_MAGIC_SIZE] = {'T', 'P', 'S', 0x1AU};

/* The on-disk length of a member whose coded payload is @p coded bytes: the
 * coded bytes themselves, one check byte per block, and the 0x01 end marker.
 * The block count is ceil((coded + 4) / 0x4000) -- the four is the
 * uncompressed-size dword, which the framing charges to block zero. */
static int64_t xx_tps_stored_size(int64_t coded)
{
    int64_t blocks;

    if (coded < 0 || coded > XX_TPS_MAX_MEMBER_SIZE) return -1;
    blocks = (coded + XX_TPS_SIZE_DWORD + (XX_TPS_BLOCK_SIZE - 1)) / XX_TPS_BLOCK_SIZE;
    return coded + blocks + 1;
}

/* The name field is fixed width and the length byte says how much of it is
 * real. The reference copies those bytes out verbatim; the character test
 * here is the addition, because a directory entry is only reached by walking
 * from the previous member's end and a name full of control bytes means the
 * walk has already drifted off the chain. */
static bool xx_tps_clean_name(const uint8_t *raw, size_t length, char *out /* [XX_TPS_MAX_NAME + 1] */)
{
    size_t index;

    if (length == 0U || length > (size_t)XX_TPS_MAX_NAME) return false;
    for (index = 0U; index < length; ++index) {
        uint8_t value = raw[index];

        if (value < 0x20U || value == 0x7FU) return false;
        /* A directory name here is a bare DOS file name; a separator in it
         * would be a path, which this format does not carry. */
        if (value == (uint8_t)'/' || value == (uint8_t)'\\' || value == (uint8_t)':') {
            return false;
        }
        out[index] = (char)value;
    }
    out[length] = '\0';
    if (out[0] == '.' && (length == 1U || (length == 2U && out[1] == '.'))) {
        return false;
    }
    return true;
}

static xx_tps_stream *xx_tps_parse(Abstractformat *self, xx_pd_struct *pd)
{
    xx_tps_stream *stream;
    uint8_t magic[XX_TPS_MAGIC_SIZE];
    uint8_t entry[XX_TPS_ENTRY_SIZE];
    char name[XX_TPS_MAX_NAME + 1];
    int64_t total;
    int64_t span;
    int64_t offset;

    if (!self || !self->device || self->base_address < 0) return NULL;
    total = xx_io_total_size(self->device);
    if (total < self->base_address) return NULL;
    span = total - self->base_address;
    if (span < XX_TPS_MAGIC_SIZE + XX_TPS_ENTRY_SIZE) return NULL;
    if (pd && xx_pd_is_stopped(pd)) return NULL;
    if (!xx_tps_read_at(self, self->base_address, magic, sizeof(magic)) || xx_rt_memcmp(magic, XX_TPS_MAGIC, XX_TPS_MAGIC_SIZE) != 0) {
        return NULL;
    }

    stream = (xx_tps_stream *)xx_mem_alloc(sizeof(*stream));
    if (!stream) return NULL;
    xx_mem_zero(stream, sizeof(*stream));

    offset = XX_TPS_MAGIC_SIZE;
    while (offset < span) {
        xx_tps_member member;
        int32_t raw;
        int64_t absolute;
        int64_t coded;
        int64_t stored;
        int64_t data_offset;
        uint32_t uncompressed;
        size_t name_length;

        if (pd && xx_pd_is_stopped(pd)) goto fail;
        if (stream->count >= (size_t)XX_TPS_MAX_MEMBERS) break;

        if (span - offset == 1) {
            uint8_t tail;

            if (!xx_tps_read_at(self, self->base_address + offset, &tail, 1U)) {
                goto fail;
            }
            /* The terminator is optional: a lone byte that is not it is
             * simply left as trailing data rather than failing the archive,
             * which is what the reference does. */
            if (tail == (uint8_t)XX_TPS_END_TAG) ++offset;
            break;
        }
        if (span - offset < XX_TPS_ENTRY_SIZE) break;

        if (!xx_tps_read_at(self, self->base_address + offset, entry, sizeof(entry))) {
            goto fail;
        }
        /* Anything that is not an entry tag ends the chain. It is not an
         * error: the walk has simply reached whatever follows the archive. */
        if (entry[0] != (uint8_t)XX_TPS_ENTRY_TAG) break;
        name_length = entry[1];
        if (name_length < 1U || name_length > (size_t)XX_TPS_MAX_NAME) break;
        if (!xx_tps_clean_name(entry + XX_TPS_OFFSET_NAME, name_length, name)) {
            break;
        }

        /* Signed on purpose: the field is genuinely negative in the wild and
         * the reference takes its magnitude. The cast through uint32_t keeps
         * the conversion implementation-defined-free. */
        raw = (int32_t)xx_data_get_u32(entry + XX_TPS_OFFSET_CODED, 4, 0, false);
        absolute = raw < 0 ? -(int64_t)raw : (int64_t)raw;
        coded = absolute - XX_TPS_SIZE_DWORD;
        uncompressed = xx_data_get_u32(entry + XX_TPS_OFFSET_UNCOMPRESSED, 4, 0, false) ^ XX_TPS_SIZE_MASK;
        /* A plaintext length with the top bit set is a de-masking failure,
         * not a two-gigabyte member. */
        if (coded < 0 || (uncompressed & 0x80000000U) != 0U) break;

        stored = xx_tps_stored_size(coded);
        data_offset = offset + XX_TPS_ENTRY_SIZE;
        if (stored < 0 || !xx_tps_range_within(span, data_offset, stored)) {
            break;
        }

        xx_mem_zero(&member, sizeof(member));
        member.name = xx_str_dup(name);
        if (!member.name) goto fail;
        member.header_offset = self->base_address + offset;
        member.header_size = XX_TPS_ENTRY_SIZE;
        member.data_offset = self->base_address + data_offset;
        member.compressed_size = stored;
        member.uncompressed_size = (int64_t)uncompressed;
        member.method = XX_TPS_METHOD_LZHUF;
        /* The directory carries no timestamp. */
        member.timestamp = 0U;
        member.is_folder = false;
        if (!xx_tps_add(stream, &member)) {
            xx_str_free(member.name);
            goto fail;
        }

        offset = data_offset + stored;
    }

    if (stream->count == 0U) goto fail;
    if (pd && xx_pd_is_stopped(pd)) goto fail;
    stream->archive_size = offset < span ? offset : span;
    return stream;

fail:
    xx_tps_stream_free(stream);
    return NULL;
}

/* The payload is handed to the codec exactly as stored -- XOR mask, per-block
 * check bytes and trailing marker included. The codec owns the framing; the
 * plaintext length from the directory is an input to it, because it seeds the
 * first block's checksum. */
static bool xx_tps_decode(Abstractformat *self, const xx_tps_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd)
{
    uint8_t *input;
    uint8_t *output;
    size_t written = 0U;
    bool ok;

    *out = NULL;
    *out_size = 0U;
    if (!self || !member) return false;
    if (pd && xx_pd_is_stopped(pd)) return false;
    if (member->compressed_size < 2 || member->compressed_size > XX_TPS_MAX_MEMBER_SIZE) {
        return false;
    }
    if (member->uncompressed_size < 0 || member->uncompressed_size > XX_TPS_MAX_MEMBER_SIZE) {
        return false;
    }

    input = (uint8_t *)xx_mem_alloc((size_t)member->compressed_size);
    if (!input) return false;
    if (!xx_tps_read_at(self, member->data_offset, input, (size_t)member->compressed_size)) {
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

    ok = xx_tps_decode_memory(input, (size_t)member->compressed_size, output, (size_t)member->uncompressed_size, &written);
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

void xx_tps_init(xx_tps *archive, xx_io_device *device, int64_t base_address)
XX_ARCHIVE_INIT_BODY(archive, device, base_address, XX_ENDIAN_LITTLE, XX_TPS_FILE_TYPE_ID,
    "application/x-tps", "tps", xx_tps, archive->format.destroy = xx_tps_vtable_destroy;)

xx_tps *xx_tps_create(xx_io_device *device, int64_t base_address)
{
    xx_tps *archive = (xx_tps *)xx_mem_alloc(sizeof(*archive));

    if (!archive) return NULL;
    xx_tps_init(archive, device, base_address);
    return archive;
}

void xx_tps_destroy(xx_tps *archive)
XX_ARCHIVE_DESTROY_BODY(archive)

void xx_tps_free(xx_tps *archive)
{
    if (!archive) return;
    xx_tps_destroy(archive);
    xx_mem_free(archive);
}

static void xx_tps_vtable_destroy(Abstractformat *self)
{
    xx_tps_destroy((xx_tps *)self);
}

/* -------------------------------------------------------------- format -- */

bool xx_tps_check_is_valid(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_VALID_BODY(xx_tps_stream, xx_tps_parse, xx_tps_stream_free)
}

bool xx_tps_handle_base_info(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_HANDLE_BASE_BODY(xx_tps, xx_tps_stream, xx_tps_parse, xx_tps_stream_free)
}

int64_t xx_tps_get_format_size(Abstractformat *self, xx_pd_struct *pd)
{
    return xx_archive_size_cached(self, pd, 0, true);
}

uint64_t xx_tps_get_number_of_archive_records(Abstractformat *self, xx_pd_struct *pd)
{
    if (!self || (!self->base_info_handled && !xx_format_handle_base_info(self, pd))) {
        return 0U;
    }
    return self->is_valid ? ((xx_tps *)self)->number_of_records : 0U;
}

/* ------------------------------------------------------------- records -- */

static bool xx_tps_set_record(xx_archive_record *record, const xx_tps_member *member)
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

xx_archive_record_state *xx_tps_create_archive_records_reading(Abstractformat *self, const xx_list_s *options, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_CREATE_BODY(xx_tps_stream, xx_tps_parse, xx_tps_stream_free, xx_tps_set_record)
}

const xx_archive_record *xx_tps_get_current_archive_record(Abstractformat *self, xx_archive_record_state *state)
{
    return self && state && state->format == self && state->has_record ? &state->current_record : NULL;
}

bool xx_tps_archive_record_move_to_next(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_NEXT_BODY(xx_tps_stream, xx_tps_set_record)
}

XX_ARCHIVE_DEFINE_DECODED_UNPACK_ADAPTERS(xx_tps_unpack_current_archive_record_b14, xx_tps_stream, xx_tps_member, xx_tps_decode, xx_tps_path_safe)
bool xx_tps_unpack_current_archive_record(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    return xx_archive_unpack_decoded_legacy(self, state, &xx_tps_unpack_current_archive_record_b14_ops, pd);
}

void xx_tps_free_archive_records_reading(Abstractformat *self, xx_archive_record_state *state)
{
    (void)self;
    xx_archive_record_state_free(state);
}
