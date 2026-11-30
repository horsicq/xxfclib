#include "../../xx_archive_reader_common.h"
#include "../../xx_archive_unpack_helpers.h"
#include "../../xx_archive_reader_templates.h"
#include "../../xx_archive_record_helpers.h"
#include "../../xx_archive_name_policy.h"
#include "../../xx_format_io_helpers.h"
/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * JGPAK archives (.PAK).
 *
 * Header, from offset 0:
 *
 *   0x00  char[7]  "JGPAK" 00 01 -- the literal signature, version included
 *   0x07  i32 LE   length of the description banner
 *   0x0B  char[]   description banner, that many bytes, no terminator
 *   +     i32 LE   length of the version banner
 *   +     char[]   version banner
 *   +     u8       flag byte, not interpreted by the reference reader
 *   +     i32 LE   number of members, 0 allowed
 *   +              the directory starts here
 *
 * One directory record, repeated member count times, all fields little
 * endian:
 *
 *   +0x00  u8      name length, never 0
 *   +0x01  char[]  member name, that many bytes, no terminator
 *   +n+0   u16     MS-DOS time
 *   +n+2   u16     MS-DOS date
 *   +n+4   i32     uncompressed size
 *   +n+8   i32     absolute file offset of the stream
 *   +n+12  i32     compressed size
 *   +n+16  u32     CRC-32 of the decoded member, already finalised
 *   +n+20  u8[4]   unused
 *
 * so a record is 1 + name length + 24 bytes. Every member stream is LZHUF
 * ("-lh1-" style: 4 KiB ring buffer, adaptive Huffman); the container
 * carries no method field at all, so the reader states the single method
 * itself.
 *
 * The archive ends where the last stream ends; a file may carry trailing
 * bytes beyond that and the archive size is still the tiled extent.
 *
 * The signature is only seven bytes, five of them ordinary ASCII. What
 * actually decides this format is that the payload area tiles exactly: the
 * first member's stream starts at the byte after the directory, each later
 * one starts where the previous ended, no stream is empty, and the whole
 * chain stays inside the file. That check must not be loosened into "every
 * stream lies somewhere inside the file".
 */

#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/formats/archive/jgpak/xx_jgpak.h"
#include "../../common/xx_format_options.h"

#include "xxfclib/algo/store/xx_store.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/strings/xx_string.h"
#include "xxfclib/algo/lzh/xx_lzh.h"
#include "xxfclib/algo/crc/xx_crc.h"

#include <stdio.h>
#include "xxfclib/data/xx_data.h"

#define XX_JGPAK_COPY_CHUNK (64 * 1024)

typedef struct xx_jgpak_member_s {
    char *name;
    int64_t header_offset;
    int64_t header_size;
    int64_t data_offset;
    int64_t compressed_size;
    int64_t uncompressed_size;
    uint32_t method;
    uint32_t crc32;
    uint64_t timestamp;
    bool is_folder;
} xx_jgpak_member;

typedef struct xx_jgpak_stream_s {
    xx_jgpak_member *items;
    size_t count;
    size_t index;
    int64_t archive_size;
} xx_jgpak_stream;

static void xx_jgpak_vtable_destroy(Abstractformat *self);

/* ------------------------------------------------------------- helpers -- */

static bool xx_jgpak_read_at(Abstractformat *self, int64_t offset, uint8_t *buffer, size_t size)
{
    return xx_format_read_exact_abs(self ? self->device : NULL, offset, buffer, size, SIZE_MAX);
}

static bool xx_jgpak_range_within(int64_t total, int64_t offset, int64_t size)
{
    return offset >= 0 && size >= 0 && offset <= total && size <= total - offset;
}

/* Refuse anything that would escape the extraction directory. */
static bool xx_jgpak_path_safe(const char *name)
{
    return xx_archive_name_policy_ok(name, XX_NAME_LEGACY_SLASH_PARENT);
}

static void xx_jgpak_stream_free(void *pointer)
{
    XX_ARCHIVE_STREAM_FREE_BODY(xx_jgpak_stream)
}

/* Append a member, taking ownership of @p name. */
static bool xx_jgpak_add(xx_jgpak_stream *stream, const xx_jgpak_member *member)
{
    xx_jgpak_member *grown = (xx_jgpak_member *)xx_mem_realloc(stream->items, sizeof(*grown) * (stream->count + 1U));

    if (!grown) return false;
    stream->items = grown;
    stream->items[stream->count++] = *member;
    return true;
}

#define XX_JGPAK_SIGNATURE_SIZE 7
#define XX_JGPAK_TAIL_SIZE 24
#define XX_JGPAK_MAX_NAME_SIZE 255
#define XX_JGPAK_RECORD_BUFFER (XX_JGPAK_MAX_NAME_SIZE + XX_JGPAK_TAIL_SIZE)
#define XX_JGPAK_MAX_MEMBERS 65535
#define XX_JGPAK_MAX_STRING 4096
#define XX_JGPAK_MAX_DECODED (256 * 1024 * 1024)
#define XX_JGPAK_METHOD_LZH1 1U

/* Forward declarations: the parse and the decode
 * call into each other's helpers. */
static bool xx_jgpak_name_valid(const uint8_t *name, size_t size);
static xx_jgpak_stream *xx_jgpak_parse(Abstractformat *self, xx_pd_struct *pd);
static bool xx_jgpak_decode(Abstractformat *self, const xx_jgpak_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd);

/* Fixed part of a directory record, everything after the name. */
/* The count is i32, but every member costs at least 26 directory bytes plus
 * one payload byte, so the writer cannot reach anything like this. */
/* Both leading strings are short product banners in every known archive. */

/* Member names are bare DOS/Windows file names -- no directory component
 * ever appears -- so anything that could escape the output directory, or any
 * control byte, means this is not a directory record. The format genuinely
 * permits bytes above 0x7E here: the writer stores the name as the local
 * OEM code page gave it, so accented DOS file names are normal and are NOT
 * a rejection. */
static bool xx_jgpak_name_valid(const uint8_t *name, size_t size)
{
    size_t index;

    if (size == 0U) return false;
    for (index = 0U; index < size; ++index) {
        uint8_t byte = name[index];

        if (byte < 0x20U) return false;
        if (byte == '/' || byte == '\\' || byte == ':' || byte == '*' || byte == '?' || byte == '"' || byte == '<' || byte == '>' || byte == '|') {
            return false;
        }
    }
    if (size == 1U && name[0] == '.') return false;
    if (size == 2U && name[0] == '.' && name[1] == '.') return false;
    return true;
}

static xx_jgpak_stream *xx_jgpak_parse(Abstractformat *self, xx_pd_struct *pd)
{
    static const uint8_t signature[XX_JGPAK_SIGNATURE_SIZE] = {'J', 'G', 'P', 'A', 'K', 0x00U, 0x01U};
    xx_jgpak_stream *stream = NULL;
    uint8_t scratch[XX_JGPAK_RECORD_BUFFER];
    char name[XX_JGPAK_MAX_NAME_SIZE + 1];
    int64_t total;
    int64_t span;
    int64_t offset = 0;
    int64_t directory_end = 0;
    int64_t expected = 0;
    int32_t member_count;
    int32_t index;
    size_t position;

    if (!self || !self->device || self->base_address < 0) return NULL;
    total = xx_io_total_size(self->device);
    if (total < self->base_address) return NULL;
    span = total - self->base_address;
    /* Signature, two empty strings, the flag byte and the member count. */
    if (span < XX_JGPAK_SIGNATURE_SIZE + 4 + 4 + 1 + 4) return NULL;

    if (!xx_jgpak_read_at(self, self->base_address, scratch, (size_t)XX_JGPAK_SIGNATURE_SIZE)) {
        return NULL;
    }
    /* The literal signature, version byte included. Seven bytes is not much
     * on its own -- the payload tiling at the bottom is what decides. */
    if (xx_rt_memcmp(scratch, signature, (size_t)XX_JGPAK_SIGNATURE_SIZE) != 0) {
        return NULL;
    }
    offset = XX_JGPAK_SIGNATURE_SIZE;

    for (index = 0; index < 2; ++index) {
        int64_t length;

        if (!xx_jgpak_range_within(span, offset, 4)) return NULL;
        if (!xx_jgpak_read_at(self, self->base_address + offset, scratch, 4U)) {
            return NULL;
        }
        length = (int64_t)(int32_t)xx_data_get_u32(scratch, 4, 0, false);
        if (length < 0 || length > XX_JGPAK_MAX_STRING) return NULL;
        offset += 4;
        if (!xx_jgpak_range_within(span, offset, length)) return NULL;
        /* The banners are plain 8-bit text. A control byte here means the
         * file only happens to start with the signature, so this is part of
         * the detection and not cosmetic validation. Product descriptions
         * can contain tabs and CR/LF line endings (HelpScribble 4.0.5). */
        while (length > 0) {
            size_t chunk = (size_t)((length > (int64_t)sizeof(scratch)) ? (int64_t)sizeof(scratch) : length);

            if (pd && xx_pd_is_stopped(pd)) return NULL;
            if (!xx_jgpak_read_at(self, self->base_address + offset, scratch, chunk)) {
                return NULL;
            }
            for (position = 0U; position < chunk; ++position) {
                if (scratch[position] < 0x20U && scratch[position] != '\t' && scratch[position] != '\r' && scratch[position] != '\n') {
                    return NULL;
                }
            }
            offset += (int64_t)chunk;
            length -= (int64_t)chunk;
        }
    }

    if (!xx_jgpak_range_within(span, offset, 5)) return NULL;
    if (!xx_jgpak_read_at(self, self->base_address + offset, scratch, 5U)) {
        return NULL;
    }
    /* scratch[0] is a flag byte the reference reader does not interpret. */
    member_count = (int32_t)xx_data_get_u32(scratch + 1, 4, 0, false);
    if (member_count < 0 || member_count > XX_JGPAK_MAX_MEMBERS) return NULL;
    offset += 5;

    stream = (xx_jgpak_stream *)xx_mem_alloc(sizeof(*stream));
    if (!stream) return NULL;
    xx_mem_zero(stream, sizeof(*stream));

    /* An empty archive carries no payload at all, so the whole header is the
     * archive. The signature and both banners have already been checked, so
     * this is still a decision and not a guess. */
    if (member_count == 0) {
        stream->archive_size = offset;
        return stream;
    }

    for (index = 0; index < member_count; ++index) {
        xx_jgpak_member member;
        const uint8_t *tail;
        int64_t name_size;
        int64_t record_offset = offset;
        int64_t uncompressed_size;
        int64_t data_offset;
        int64_t compressed_size;

        if (pd && xx_pd_is_stopped(pd)) goto fail;
        if (!xx_jgpak_range_within(span, offset, 1)) goto fail;
        if (!xx_jgpak_read_at(self, self->base_address + offset, scratch, 1U)) {
            goto fail;
        }
        name_size = (int64_t)scratch[0];
        /* A zero-length name would make the record ambiguous with the tail
         * of the previous one. */
        if (name_size == 0) goto fail;
        offset += 1;
        if (!xx_jgpak_range_within(span, offset, name_size + XX_JGPAK_TAIL_SIZE)) {
            goto fail;
        }
        if (!xx_jgpak_read_at(self, self->base_address + offset, scratch, (size_t)(name_size + XX_JGPAK_TAIL_SIZE))) {
            goto fail;
        }
        if (!xx_jgpak_name_valid(scratch, (size_t)name_size)) goto fail;
        for (position = 0U; position < (size_t)name_size; ++position) {
            name[position] = (char)scratch[position];
        }
        name[(size_t)name_size] = '\0';

        tail = scratch + name_size;
        uncompressed_size = (int64_t)(int32_t)xx_data_get_u32(tail + 4, 4, 0, false);
        data_offset = (int64_t)(int32_t)xx_data_get_u32(tail + 8, 4, 0, false);
        compressed_size = (int64_t)(int32_t)xx_data_get_u32(tail + 12, 4, 0, false);
        /* All three are i32 in the container and the reference reader
         * refuses any of them negative. */
        if (uncompressed_size < 0 || data_offset < 0 || compressed_size < 0) {
            goto fail;
        }
        if (!xx_jgpak_range_within(span, data_offset, compressed_size)) {
            goto fail;
        }

        xx_mem_zero(&member, sizeof(member));
        member.name = xx_str_dup(name);
        if (!member.name) goto fail;
        member.header_offset = self->base_address + record_offset;
        member.header_size = 1 + name_size + XX_JGPAK_TAIL_SIZE;
        member.data_offset = self->base_address + data_offset;
        member.compressed_size = compressed_size;
        member.uncompressed_size = uncompressed_size;
        member.method = XX_JGPAK_METHOD_LZH1;
        member.crc32 = xx_data_get_u32(tail + 16, 4, 0, false);
        /* Raw MS-DOS time and date, packed time | (date << 16). */
        member.timestamp = (uint64_t)xx_data_get_u16(tail, 2, 0, false) | ((uint64_t)xx_data_get_u16(tail + 2, 2, 0, false) << 16);
        member.is_folder = false;
        if (!xx_jgpak_add(stream, &member)) {
            xx_str_free(member.name);
            goto fail;
        }

        offset += name_size + XX_JGPAK_TAIL_SIZE;
    }
    directory_end = offset;

    /* The payload area tiles exactly: the first stream starts at the byte
     * after the directory and each later one starts where the previous
     * ended. This is the structural check that makes the short signature
     * safe, so it must not be relaxed to "each stream lies inside the
     * file". */
    expected = directory_end;
    for (position = 0U; position < stream->count; ++position) {
        int64_t relative = stream->items[position].data_offset - self->base_address;

        if (relative != expected) goto fail;
        /* An empty stream cannot exist: LZHUF always emits at least one
         * byte, and a zero-length stream would let two members claim the
         * same offset. */
        if (stream->items[position].compressed_size == 0) goto fail;
        expected = relative + stream->items[position].compressed_size;
    }
    if (expected > span) goto fail;
    if (pd && xx_pd_is_stopped(pd)) goto fail;

    /* Trailing bytes past the last stream are not part of the archive. */
    stream->archive_size = expected;
    return stream;

fail:
    xx_jgpak_stream_free(stream);
    return NULL;
}

/* The directory's uncompressed size is attacker-controlled; refuse rather
 * than attempt an allocation above this. */

/* The container states no method anywhere: every JGPAK stream is LZHUF.
 * parse puts this single derived value in member.method so that a future
 * variant adding a real method field cannot silently reuse it. */

static bool xx_jgpak_decode(Abstractformat *self, const xx_jgpak_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd)
{
    uint8_t *packed = NULL;
    uint8_t *plain = NULL;
    size_t alloc_size = 0U;
    size_t written = 0U;

    *out = NULL;
    *out_size = 0U;
    if (!self || !member) return false;
    if (pd && xx_pd_is_stopped(pd)) return false;
    if (member->compressed_size <= 0 || member->uncompressed_size < 0 || member->uncompressed_size > XX_JGPAK_MAX_DECODED ||
        (uint64_t)member->compressed_size > (uint64_t)SIZE_MAX) {
        return false;
    }
    /* Any other value would mean a later reader added a method and forgot
     * this switch; decoding it as LZHUF anyway produces plausible garbage. */
    if (member->method != XX_JGPAK_METHOD_LZH1) return false;

    packed = (uint8_t *)xx_mem_alloc((size_t)member->compressed_size);
    if (!packed) return false;
    if (!xx_jgpak_read_at(self, member->data_offset, packed, (size_t)member->compressed_size)) {
        xx_mem_free(packed);
        return false;
    }
    if (pd && xx_pd_is_stopped(pd)) {
        xx_mem_free(packed);
        return false;
    }

    /* An empty member is legal (the directory just states size 0), and a
     * zero-byte allocation is not something to rely on, so keep one spare
     * byte; the capacity handed to the decoder is still the stated size. */
    alloc_size = (size_t)member->uncompressed_size;
    if (alloc_size == 0U) alloc_size = 1U;
    plain = (uint8_t *)xx_mem_alloc(alloc_size);
    if (!plain) {
        xx_mem_free(packed);
        return false;
    }

    if (!xx_lzh1_decode_memory(packed, (size_t)member->compressed_size, plain, (size_t)member->uncompressed_size, &written) &&
        written != (size_t)member->uncompressed_size) {
        xx_mem_free(packed);
        xx_mem_free(plain);
        return false;
    }
    xx_mem_free(packed);

    /* A short decode reported as success is the one failure the caller
     * cannot detect, so the produced length must match the directory. */
    /* JGPAK's encoder can flush unused bytes beyond the last command. The
     * shared LH1 decoder reports a complete output even when its strict tail
     * check rejects those bytes. Only accept that output after checking the
     * container's finished CRC, never after a short or failed decode. */
    if (written != (size_t)member->uncompressed_size || xx_crc32_calc(0U, plain, written) != member->crc32) {
        xx_mem_free(plain);
        return false;
    }
    *out = plain;
    *out_size = written;
    return true;
}

/* ---------------------------------------------------------- lifecycle --- */

void xx_jgpak_init(xx_jgpak *archive, xx_io_device *device, int64_t base_address)
XX_ARCHIVE_INIT_BODY(archive, device, base_address, XX_ENDIAN_LITTLE, XX_FILE_TYPE_JGPAK,
    "application/x-jgpak", "pak", xx_jgpak, archive->format.destroy = xx_jgpak_vtable_destroy;)

xx_jgpak *xx_jgpak_create(xx_io_device *device, int64_t base_address)
{
    xx_jgpak *archive = (xx_jgpak *)xx_mem_alloc(sizeof(*archive));

    if (!archive) return NULL;
    xx_jgpak_init(archive, device, base_address);
    return archive;
}

void xx_jgpak_destroy(xx_jgpak *archive)
XX_ARCHIVE_DESTROY_BODY(archive)

void xx_jgpak_free(xx_jgpak *archive)
XX_ARCHIVE_FREE_BODY(archive, xx_jgpak_destroy)

static void xx_jgpak_vtable_destroy(Abstractformat *self)
{
    xx_jgpak_destroy((xx_jgpak *)self);
}

/* -------------------------------------------------------------- format -- */

bool xx_jgpak_check_is_valid(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_VALID_BODY(xx_jgpak_stream, xx_jgpak_parse, xx_jgpak_stream_free)
}

bool xx_jgpak_handle_base_info(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_HANDLE_BASE_BODY(xx_jgpak, xx_jgpak_stream, xx_jgpak_parse, xx_jgpak_stream_free)
}

int64_t xx_jgpak_get_format_size(Abstractformat *self, xx_pd_struct *pd)
{
    return xx_archive_size_cached(self, pd, 0, true);
}

uint64_t xx_jgpak_get_number_of_archive_records(Abstractformat *self, xx_pd_struct *pd)
{
    if (!self || (!self->base_info_handled && !xx_format_handle_base_info(self, pd))) {
        return 0U;
    }
    return self->is_valid ? ((xx_jgpak *)self)->number_of_records : 0U;
}

/* ------------------------------------------------------------- records -- */

static bool xx_jgpak_set_record(xx_archive_record *record, const xx_jgpak_member *member)
{
    const xx_archive_record_fields fields = {
        member->name,
        member->header_offset, member->header_size, member->data_offset,
        member->compressed_size,
        (uint64_t)member->uncompressed_size,
        member->method,
        member->timestamp, 0U, member->is_folder, false
    };
    return xx_archive_record_from_fields(record, &fields, XX_RECORD_TIMESTAMP | XX_RECORD_DOS_WORDS);
}

xx_archive_record_state *xx_jgpak_create_archive_records_reading(Abstractformat *self, const xx_list_s *options, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_CREATE_BODY(xx_jgpak_stream, xx_jgpak_parse, xx_jgpak_stream_free, xx_jgpak_set_record)
}

const xx_archive_record *xx_jgpak_get_current_archive_record(Abstractformat *self, xx_archive_record_state *state)
{
    return self && state && state->format == self && state->has_record ? &state->current_record : NULL;
}

bool xx_jgpak_archive_record_move_to_next(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_NEXT_BODY(xx_jgpak_stream, xx_jgpak_set_record)
}

XX_ARCHIVE_DEFINE_DECODED_UNPACK_ADAPTERS(xx_jgpak_unpack_current_archive_record_b14, xx_jgpak_stream, xx_jgpak_member, xx_jgpak_decode, xx_jgpak_path_safe)
bool xx_jgpak_unpack_current_archive_record(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    return xx_archive_unpack_decoded_legacy(self, state, &xx_jgpak_unpack_current_archive_record_b14_ops, pd);
}

void xx_jgpak_free_archive_records_reading(Abstractformat *self, xx_archive_record_state *state)
{
    (void)self;
    xx_archive_record_state_free(state);
}
