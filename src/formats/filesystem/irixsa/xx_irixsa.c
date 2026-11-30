#include "../../xx_archive_reader_common.h"
#include "../../xx_archive_unpack_helpers.h"
#include "../../xx_archive_reader_templates.h"
#include "../../xx_archive_record_helpers.h"
#include "../../xx_archive_name_policy.h"
#include "../../xx_format_io_helpers.h"
/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * IRIX standalone tools volumes ("sa").
 *
 * One 512-byte header block, then raw payload. Everything is big-endian and
 * every offset in the volume is counted in 512-byte blocks.
 *
 *   0x00  u32 BE magic, 0xACED1234
 *   0x04  u32 BE checksum makeweight
 *   0x20  directory: 20 slots of 24 bytes each, filling the block exactly
 *           +0x00  name, 16 bytes, NUL padded
 *           +0x10  u32 BE first block of the member
 *           +0x14  u32 BE member size in bytes
 *
 * The whole 512-byte header block, read as 128 big-endian u32 words, must sum
 * to zero modulo 2^32; the word at 0x04 is the makeweight that makes it so.
 * That is what makes a mere four-byte magic safe to detect on.
 *
 * Slot 0 is always in use and always points at block 1, the block directly
 * behind the header. Later slots may be zeroed; a zeroed slot is skipped
 * rather than ending the walk, because a used slot can follow an unused one.
 *
 * Members are raw ECOFF MIPS images -- the volume never compresses -- and the
 * volume is padded out to a whole block past the last member.
 */

#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/formats/filesystem/irixsa/xx_irixsa.h"
#include "../../common/xx_format_options.h"

#include "xxfclib/algo/store/xx_store.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/strings/xx_string.h"

#include <stdio.h>
#include "xxfclib/data/xx_data.h"

#define XX_IRIXSA_COPY_CHUNK (64 * 1024)

typedef struct xx_irixsa_member_s {
    char *name;
    int64_t header_offset;
    int64_t header_size;
    int64_t data_offset;
    int64_t compressed_size;
    int64_t uncompressed_size;
    uint32_t method;
    uint64_t timestamp;
    bool is_folder;
} xx_irixsa_member;

typedef struct xx_irixsa_stream_s {
    xx_irixsa_member *items;
    size_t count;
    size_t index;
    int64_t archive_size;
} xx_irixsa_stream;

static void xx_irixsa_vtable_destroy(Abstractformat *self);

/* ------------------------------------------------------------- helpers -- */

static bool xx_irixsa_read_at(Abstractformat *self, int64_t offset, uint8_t *buffer, size_t size)
{
    return xx_format_read_exact_abs(self ? self->device : NULL, offset, buffer, size, SIZE_MAX);
}

static bool xx_irixsa_range_within(int64_t total, int64_t offset, int64_t size)
{
    return offset >= 0 && size >= 0 && offset <= total && size <= total - offset;
}

/* Refuse anything that would escape the extraction directory. */
static bool xx_irixsa_path_safe(const char *name)
{
    return xx_archive_name_policy_ok(name, XX_NAME_LEGACY_SLASH_PARENT);
}

static void xx_irixsa_stream_free(void *pointer)
{
    XX_ARCHIVE_STREAM_FREE_BODY(xx_irixsa_stream)
}

/* Append a member, taking ownership of @p name. */
static bool xx_irixsa_add(xx_irixsa_stream *stream, const xx_irixsa_member *member)
{
    xx_irixsa_member *grown = (xx_irixsa_member *)xx_mem_realloc(stream->items, sizeof(*grown) * (stream->count + 1U));

    if (!grown) return false;
    stream->items = grown;
    stream->items[stream->count++] = *member;
    return true;
}

/* Every member is stored verbatim, so extraction is a bounded copy. */
static bool xx_irixsa_decode(Abstractformat *self, const xx_irixsa_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd)
{
    uint8_t *buffer;

    *out = NULL;
    *out_size = 0U;
    if (member->compressed_size < 0 || (uint64_t)member->compressed_size > (uint64_t)SIZE_MAX) {
        return false;
    }
    buffer = (uint8_t *)xx_mem_alloc(member->compressed_size != 0 ? (size_t)member->compressed_size : 1U);
    if (!buffer) return false;
    if (member->compressed_size != 0 && ((pd && xx_pd_is_stopped(pd)) || !xx_irixsa_read_at(self, member->data_offset, buffer, (size_t)member->compressed_size))) {
        xx_mem_free(buffer);
        return false;
    }
    *out = buffer;
    *out_size = (size_t)member->compressed_size;
    return true;
}

#define XX_IRIXSA_BLOCK_SIZE 512
#define XX_IRIXSA_HEADER_SIZE 512
#define XX_IRIXSA_DIRECTORY_OFFSET 0x20
#define XX_IRIXSA_ENTRY_SIZE 24
#define XX_IRIXSA_NAME_SIZE 16
#define XX_IRIXSA_MAGIC 0xACED1234U
/* The directory is a fixed table inside the header block, not a counted list:
 * 0x20 + 20 * 24 == 512 exactly. */
#define XX_IRIXSA_MAX_MEMBERS 20

static const char XX_IRIXSA_HEX_DIGITS[] = "0123456789ABCDEF";

static bool xx_irixsa_is_empty_slot(const uint8_t *entry)
{
    int32_t i;
    for (i = 0; i < XX_IRIXSA_ENTRY_SIZE; ++i) {
        if (entry[i] != 0U) return false;
    }
    return true;
}

/* The 16-byte name field is NUL padded. A NUL followed by a non-NUL never
 * happens in a real directory slot, and refusing that shape -- rather than
 * just stopping at the first NUL -- is one of the structural rules that stops
 * random data from parsing as a directory. */
static bool xx_irixsa_is_valid_raw_name(const uint8_t *raw)
{
    bool padding = false;
    int32_t i;

    if (raw[0] == 0U) return false;
    for (i = 0; i < XX_IRIXSA_NAME_SIZE; ++i) {
        const uint8_t character = raw[i];
        if (character == 0U) {
            padding = true;
        } else if (padding) {
            return false;
        } else if ((character < 0x20U) || (character > 0x7EU)) {
            return false;
        }
    }
    return true;
}

/* Names are plain IRIX identifiers ("sash.IP22", "fx.ARCS") in practice, but
 * the field is raw bytes: path separators and the Windows-reserved
 * punctuation are escaped as %XX rather than folded to '_', because escaping
 * is reversible and cannot collapse two distinct members onto one name. */
static char *xx_irixsa_name_dup(const uint8_t *raw, int32_t index)
{
    char buffer[(XX_IRIXSA_NAME_SIZE * 3) + 16];
    size_t length = 0U;
    int32_t used = 0;
    int32_t i;

    while ((used < XX_IRIXSA_NAME_SIZE) && (raw[used] != 0U)) ++used;
    /* Trailing blanks are padding rather than part of the name. */
    while ((used > 0) && (raw[used - 1] == 0x20U)) --used;

    for (i = 0; i < used; ++i) {
        const uint8_t character = raw[i];
        const bool safe = (character > 0x20U) && (character < 0x7FU) && (character != '%') && (character != '/') && (character != '\\') && (character != ':') &&
                          (character != '*') && (character != '?') && (character != '"') && (character != '<') && (character != '>') && (character != '|');
        if (safe) {
            buffer[length++] = (char)character;
        } else {
            buffer[length++] = '%';
            buffer[length++] = XX_IRIXSA_HEX_DIGITS[(character >> 4) & 0x0FU];
            buffer[length++] = XX_IRIXSA_HEX_DIGITS[character & 0x0FU];
        }
    }
    buffer[length] = '\0';
    /* A name of nothing but blanks survives the validity rules but escapes to
     * the empty string, which would be an unusable output name. */
    if (length == 0U) {
        xx_rt_snprintf(buffer, sizeof(buffer), "record%d", (int)index);
    }
    return xx_str_dup(buffer);
}

static xx_irixsa_stream *xx_irixsa_parse(Abstractformat *self, xx_pd_struct *pd)
{
    xx_irixsa_stream *stream;
    uint8_t header[XX_IRIXSA_HEADER_SIZE];
    uint32_t checksum = 0U;
    int64_t total;
    int64_t span;
    int64_t end_of_data;
    int64_t archive_size;
    int32_t i;

    if (!self || !self->device || self->base_address < 0) return NULL;
    total = xx_io_total_size(self->device);
    if (total < self->base_address) return NULL;
    span = total - self->base_address;
    /* The header block plus at least one block of payload. */
    if (span < (XX_IRIXSA_HEADER_SIZE + XX_IRIXSA_BLOCK_SIZE)) return NULL;
    if (!xx_irixsa_read_at(self, self->base_address, header, sizeof(header))) {
        return NULL;
    }
    if (xx_data_get_u32(header, 4, 0, true) != XX_IRIXSA_MAGIC) return NULL;

    /* The whole 512-byte header block, summed as big-endian u32 words, must
     * come to zero; the word at 0x04 is the makeweight that makes it so. This
     * is the format's real defence against a false positive -- four magic
     * bytes on their own are far too cheap to hit by chance. Do not loosen it.
     * The sum is deliberately unsigned so it wraps modulo 2^32. */
    for (i = 0; i < XX_IRIXSA_HEADER_SIZE; i += 4) {
        checksum += xx_data_get_u32(header + i, 4, 0, true);
    }
    if (checksum != 0U) return NULL;

    /* Slot 0 is always in use and its member always begins at block 1, the
     * block directly behind the header. A zeroed slot 0 fails here too. */
    if (xx_data_get_u32(header + XX_IRIXSA_DIRECTORY_OFFSET + XX_IRIXSA_NAME_SIZE, 4, 0, true) != 1U) {
        return NULL;
    }

    stream = (xx_irixsa_stream *)xx_mem_alloc(sizeof(*stream));
    if (!stream) return NULL;
    xx_mem_zero(stream, sizeof(*stream));

    end_of_data = XX_IRIXSA_HEADER_SIZE;
    for (i = 0; i < XX_IRIXSA_MAX_MEMBERS; ++i) {
        xx_irixsa_member member;
        const uint8_t *entry;
        char *name;
        uint32_t block;
        uint32_t size;
        int64_t data_offset;
        int64_t data_size;
        int64_t end;

        if (pd && xx_pd_is_stopped(pd)) goto fail;
        entry = header + XX_IRIXSA_DIRECTORY_OFFSET + (XX_IRIXSA_ENTRY_SIZE * i);
        /* Unused slots are zeroed and simply skipped; a used slot may follow
         * one, so the walk never stops early. */
        if (xx_irixsa_is_empty_slot(entry)) continue;
        if (!xx_irixsa_is_valid_raw_name(entry)) goto fail;

        block = xx_data_get_u32(entry + XX_IRIXSA_NAME_SIZE, 4, 0, true);
        size = xx_data_get_u32(entry + XX_IRIXSA_NAME_SIZE + 4, 4, 0, true);
        /* Block 0 is the header itself, so it can never hold a member, and a
         * zero-length member is not a shape this volume ever writes: both mean
         * the slot is corrupt rather than merely unused. */
        if (block == 0U) goto fail;
        if (size == 0U) goto fail;

        data_offset = (int64_t)block * XX_IRIXSA_BLOCK_SIZE;
        data_size = (int64_t)size;
        if (!xx_irixsa_range_within(span, data_offset, data_size)) goto fail;

        name = xx_irixsa_name_dup(entry, i);
        if (!name) goto fail;

        xx_mem_zero(&member, sizeof(member));
        member.name = name;
        member.header_offset = self->base_address + XX_IRIXSA_DIRECTORY_OFFSET + (XX_IRIXSA_ENTRY_SIZE * i);
        member.header_size = XX_IRIXSA_ENTRY_SIZE;
        member.data_offset = self->base_address + data_offset;
        member.compressed_size = data_size;
        member.uncompressed_size = data_size;
        if (!xx_irixsa_add(stream, &member)) {
            xx_str_free(name);
            goto fail;
        }

        end = data_offset + data_size;
        if (end > end_of_data) end_of_data = end;
    }

    if (stream->count == 0U) goto fail;

    /* The volume is padded out to a whole block past the last member. */
    archive_size = ((end_of_data + XX_IRIXSA_BLOCK_SIZE - 1) / XX_IRIXSA_BLOCK_SIZE) * XX_IRIXSA_BLOCK_SIZE;
    if (archive_size > span) archive_size = span;
    stream->archive_size = archive_size;
    return stream;

fail:
    xx_irixsa_stream_free(stream);
    return NULL;
}

/* ---------------------------------------------------------- lifecycle --- */

void xx_irixsa_init(xx_irixsa *archive, xx_io_device *device, int64_t base_address)
XX_ARCHIVE_INIT_BODY(archive, device, base_address, XX_ENDIAN_BIG, XX_FILE_TYPE_IRIXSA,
    "application/x-irix-sa", "sa", xx_irixsa, archive->format.destroy = xx_irixsa_vtable_destroy;)

xx_irixsa *xx_irixsa_create(xx_io_device *device, int64_t base_address)
{
    xx_irixsa *archive = (xx_irixsa *)xx_mem_alloc(sizeof(*archive));

    if (!archive) return NULL;
    xx_irixsa_init(archive, device, base_address);
    return archive;
}

void xx_irixsa_destroy(xx_irixsa *archive)
XX_ARCHIVE_DESTROY_BODY(archive)

void xx_irixsa_free(xx_irixsa *archive)
{
    if (!archive) return;
    xx_irixsa_destroy(archive);
    xx_mem_free(archive);
}

static void xx_irixsa_vtable_destroy(Abstractformat *self)
{
    xx_irixsa_destroy((xx_irixsa *)self);
}

/* -------------------------------------------------------------- format -- */

bool xx_irixsa_check_is_valid(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_VALID_BODY(xx_irixsa_stream, xx_irixsa_parse, xx_irixsa_stream_free)
}

bool xx_irixsa_handle_base_info(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_HANDLE_BASE_BODY(xx_irixsa, xx_irixsa_stream, xx_irixsa_parse, xx_irixsa_stream_free)
}

int64_t xx_irixsa_get_format_size(Abstractformat *self, xx_pd_struct *pd)
{
    return xx_archive_size_cached(self, pd, 0, true);
}

uint64_t xx_irixsa_get_number_of_archive_records(Abstractformat *self, xx_pd_struct *pd)
{
    if (!self || (!self->base_info_handled && !xx_format_handle_base_info(self, pd))) {
        return 0U;
    }
    return self->is_valid ? ((xx_irixsa *)self)->number_of_records : 0U;
}

/* ------------------------------------------------------------- records -- */

static bool xx_irixsa_set_record(xx_archive_record *record, const xx_irixsa_member *member)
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

xx_archive_record_state *xx_irixsa_create_archive_records_reading(Abstractformat *self, const xx_list_s *options, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_CREATE_BODY(xx_irixsa_stream, xx_irixsa_parse, xx_irixsa_stream_free, xx_irixsa_set_record)
}

const xx_archive_record *xx_irixsa_get_current_archive_record(Abstractformat *self, xx_archive_record_state *state)
{
    return self && state && state->format == self && state->has_record ? &state->current_record : NULL;
}

bool xx_irixsa_archive_record_move_to_next(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_NEXT_BODY(xx_irixsa_stream, xx_irixsa_set_record)
}

XX_ARCHIVE_DEFINE_DECODED_UNPACK_ADAPTERS(xx_irixsa_unpack_current_archive_record_b14, xx_irixsa_stream, xx_irixsa_member, xx_irixsa_decode, xx_irixsa_path_safe)
bool xx_irixsa_unpack_current_archive_record(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    return xx_archive_unpack_decoded_legacy(self, state, &xx_irixsa_unpack_current_archive_record_b14_ops, pd);
}

void xx_irixsa_free_archive_records_reading(Abstractformat *self, xx_archive_record_state *state)
{
    (void)self;
    xx_archive_record_state_free(state);
}
