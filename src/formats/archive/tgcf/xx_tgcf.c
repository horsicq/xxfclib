/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * TGCF archives.
 *
 *   volume header, 0x1c bytes at the base address:
 *     0x00  "TGCF"
 *     0x04  unused
 *     0x06  u16 BE version: only 0x0130, 0x0140 and 0x0160 exist
 *     0x08  unused
 *     0x1a  u16 BE volume-name length, 1..0x400
 *     0x1c  volume name, that many bytes, code-page text
 *           u32 BE member-list offset   <- only when version >= 0x0160
 *           u32 BE header CRC
 *
 *   member record, repeated; the fixed part is 0x24 bytes:
 *     0x00  "TGCF"         the magic is repeated on every record
 *     0x0c  u16 LE split fragment kind; 2 = continuation of a split member
 *     0x0e  u16 LE method: 0 = stored, 4 = zlib
 *     0x10  u32 BE timestamp
 *     0x14  u32 BE compressed size
 *     0x18  u32 BE uncompressed size
 *     0x1c  u32 BE member CRC
 *     0x20  u32 BE attributes
 *     0x24  short name, NUL terminated
 *           long name, NUL terminated
 *           one flag byte
 *           u32 BE payload offset       <- only when version >= 0x0160
 *           u32 BE record CRC
 *
 * The two layouts differ in where the payload lives. Before 0x0160 a member's
 * bytes follow its record immediately and the walk steps over them; from
 * 0x0160 the records form a separate list, located by the header's list
 * offset, and each record points at its payload. Mixing the two conventions
 * is the mistake this format invites, so the version decides both, once.
 *
 * A record whose split field is 2 is the tail of a member that spans volumes:
 * it is walked over for its size but never published, because its bytes are
 * only part of a file.
 *
 * Names are absolute Windows paths with a drive letter ("F:\DOCS\A.TXT").
 * They are normalised to relative paths; the long name wins when present.
 *
 * Endianness is mixed on purpose: everything is big-endian except the two
 * u16 fields at 0x0c and 0x0e of a record, which are little-endian.
 */

#include "../../xx_archive_reader_common.h"
#include "../../xx_archive_unpack_helpers.h"
#include "../../xx_archive_reader_templates.h"
#include "../../xx_archive_record_helpers.h"
#include "../../xx_archive_name_policy.h"
#include "../../xx_format_io_helpers.h"
#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/formats/archive/tgcf/xx_tgcf.h"
#include "../../common/xx_format_options.h"

#include "xxfclib/algo/store/xx_store.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/strings/xx_string.h"
#include "xxfclib/algo/deflate/xx_deflate.h"
#include "xxfclib/algo/crc/xx_crc.h"
#include <stdio.h>
#include "xxfclib/data/xx_data.h"

#define XX_TGCF_COPY_CHUNK (64 * 1024)

typedef struct xx_tgcf_member_s {
    char *name;
    int64_t header_offset;
    int64_t header_size;
    int64_t data_offset;
    int64_t compressed_size;
    int64_t uncompressed_size;
    uint32_t method;
    uint64_t timestamp;
    uint32_t crc32;
    bool has_crc; /**< crc32 is the CRC-32 of the member's plain bytes */
    bool is_folder;
} xx_tgcf_member;

typedef struct xx_tgcf_stream_s {
    xx_tgcf_member *items;
    size_t count;
    size_t index;
    int64_t archive_size;
} xx_tgcf_stream;

static void xx_tgcf_vtable_destroy(Abstractformat *self);

/* ------------------------------------------------------------- helpers -- */

static bool xx_tgcf_read_at(Abstractformat *self, int64_t offset, uint8_t *buffer, size_t size)
{
    return xx_format_read_exact_abs(self ? self->device : NULL, offset, buffer, size, SIZE_MAX);
}

static bool xx_tgcf_range_within(int64_t total, int64_t offset, int64_t size)
{
    return offset >= 0 && size >= 0 && offset <= total && size <= total - offset;
}

/* Refuse anything that would escape the extraction directory. */
static bool xx_tgcf_path_safe(const char *name)
{
    return xx_archive_name_policy_ok(name, XX_NAME_LEGACY_SLASH_PARENT);
}

static void xx_tgcf_stream_free(void *pointer)
{
    XX_ARCHIVE_STREAM_FREE_BODY(xx_tgcf_stream)
}

/* Append a member, taking ownership of @p name. */
static bool xx_tgcf_add(xx_tgcf_stream *stream, const xx_tgcf_member *member)
{
    xx_tgcf_member *grown = (xx_tgcf_member *)xx_mem_realloc(stream->items, sizeof(*grown) * (stream->count + 1U));

    if (!grown) return false;
    stream->items = grown;
    stream->items[stream->count++] = *member;
    return true;
}

#define XX_TGCF_MIN_SIZE 0x20
#define XX_TGCF_HEADER_SIZE 0x1c
#define XX_TGCF_RECORD_SIZE 0x24
#define XX_TGCF_TAIL_SIZE 0x0b
#define XX_TGCF_NAME_WINDOW 0x900
#define XX_TGCF_WINDOW_SIZE (XX_TGCF_RECORD_SIZE + XX_TGCF_NAME_WINDOW)
#define XX_TGCF_MAX_NAME_SIZE 1024
#define XX_TGCF_MAX_MEMBERS 200000
#define XX_TGCF_SPLIT_FRAGMENT 2
#define XX_TGCF_EXTENDED_FROM 0x0160
#define XX_TGCF_METHOD_STORE 0U
#define XX_TGCF_METHOD_ZLIB 4U
#define XX_TGCF_MAX_DECODED ((int64_t)256 * 1024 * 1024)

/* Forward declarations: the parse and the decode
 * call into each other's helpers. */
static char *xx_tgcf_make_name(const uint8_t *raw, size_t length);
static xx_tgcf_stream *xx_tgcf_parse(Abstractformat *self, xx_pd_struct *pd);
static bool xx_tgcf_decode(Abstractformat *self, const xx_tgcf_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd);

/* The shortest thing that could still be a record tail; the walk stops when
 * fewer bytes than this remain. */
/* Two names, the flag byte and the trailing offsets all live in one window
 * read after the fixed part of a record. */

/* Stored names are absolute Windows paths ("F:\DOCS\A.TXT"), which cannot be
 * recreated as such: fold the separators, drop the drive and the leading
 * separators, and the member name becomes relative. */
static char *xx_tgcf_make_name(const uint8_t *raw, size_t length)
{
    char *name = (char *)xx_mem_alloc(length + 1U);
    size_t start = 0U;
    size_t index;

    if (!name) return NULL;
    for (index = 0U; index < length; ++index) {
        name[index] = (raw[index] == (uint8_t)'\\') ? '/' : (char)raw[index];
    }
    name[length] = '\0';
    if (length >= 2U && name[1] == ':') start = 2U;
    while (start < length && name[start] == '/') ++start;
    if (start != 0U) {
        for (index = 0U; (start + index) <= length; ++index) {
            name[index] = name[start + index];
        }
    }
    return name;
}

static xx_tgcf_stream *xx_tgcf_parse(Abstractformat *self, xx_pd_struct *pd)
{
    static const uint8_t magic[4] = {'T', 'G', 'C', 'F'};
    xx_tgcf_stream *stream = NULL;
    uint8_t header[XX_TGCF_HEADER_SIZE];
    uint8_t pointer_field[4];
    uint8_t window[XX_TGCF_WINDOW_SIZE];
    int64_t total;
    int64_t span;
    int64_t offset;
    int64_t payload_end;
    int64_t volume_name_length;
    int64_t list_start = -1;
    uint32_t version;
    bool extended;

    if (!self || !self->device || self->base_address < 0) return NULL;
    total = xx_io_total_size(self->device);
    if (total < self->base_address) return NULL;
    span = total - self->base_address;
    if (span < XX_TGCF_MIN_SIZE) return NULL;
    if (!xx_tgcf_read_at(self, self->base_address, header, sizeof(header))) {
        return NULL;
    }
    if (xx_rt_memcmp(header, magic, sizeof(magic)) != 0) return NULL;

    /* Four ASCII bytes are cheap to hit by accident, so the magic alone
     * proves nothing. The version whitelist is the format's real defence
     * against a false positive: only three builds of the writer ever
     * existed, so an unrecognised version is noise, not a newer archive.
     * Do not relax this into a range or a minimum. */
    version = xx_data_get_u16(header + 6, 2, 0, true);
    if (version != 0x0130U && version != 0x0140U && version != 0x0160U) {
        return NULL;
    }
    /* One version bit decides two different container layouts; see below. */
    extended = version >= (uint32_t)XX_TGCF_EXTENDED_FROM;

    volume_name_length = (int64_t)xx_data_get_u16(header + 0x1a, 2, 0, true);
    if (volume_name_length == 0 || volume_name_length > 0x400) return NULL;
    if (!xx_tgcf_range_within(span, XX_TGCF_HEADER_SIZE, volume_name_length)) {
        return NULL;
    }
    /* The volume name itself is not carried on a member, so it is bounded
     * and skipped rather than read. */
    offset = XX_TGCF_HEADER_SIZE + volume_name_length;

    if (extended) {
        if (!xx_tgcf_range_within(span, offset, 4) || !xx_tgcf_read_at(self, self->base_address + offset, pointer_field, sizeof(pointer_field))) {
            return NULL;
        }
        list_start = (int64_t)xx_data_get_u32(pointer_field, 4, 0, true);
        offset += 4;
    }
    offset += 4; /* header CRC */
    if (extended) {
        /* From 0x0160 the records are a list elsewhere in the file; the
         * bytes right after the header are payload, not a record. */
        if (list_start < 0 || list_start > span) return NULL;
        offset = list_start;
    }
    if (offset > span) return NULL;

    stream = (xx_tgcf_stream *)xx_mem_alloc(sizeof(*stream));
    if (!stream) return NULL;
    xx_mem_zero(stream, sizeof(*stream));

    payload_end = offset;
    while ((span - offset) >= XX_TGCF_TAIL_SIZE) {
        xx_tgcf_member member;
        char *name;
        int64_t read_size;
        int64_t cursor;
        int64_t record_end;
        int64_t payload_offset = -1;
        int64_t compressed_size;
        int64_t uncompressed_size;
        int64_t name_start[2];
        int64_t name_length[2];
        int64_t chosen;
        uint32_t timestamp;
        uint32_t member_crc;
        uint16_t split;
        uint16_t method;
        int which;
        bool names_ok = true;

        name_start[0] = 0;
        name_start[1] = 0;
        name_length[0] = 0;
        name_length[1] = 0;

        if (pd && xx_pd_is_stopped(pd)) goto fail;
        if (stream->count >= (size_t)XX_TGCF_MAX_MEMBERS) break;
        if (!xx_tgcf_range_within(span, offset, XX_TGCF_RECORD_SIZE)) break;

        read_size = span - offset;
        if (read_size > XX_TGCF_WINDOW_SIZE) read_size = XX_TGCF_WINDOW_SIZE;
        if (!xx_tgcf_read_at(self, self->base_address + offset, window, (size_t)read_size)) {
            goto fail;
        }
        /* Every record repeats the volume magic. That is what ends the walk:
         * the container has no member count, so the chain runs until the
         * next four bytes are not "TGCF". */
        if (xx_rt_memcmp(window, magic, sizeof(magic)) != 0) break;

        split = xx_data_get_u16(window + 0x0c, 2, 0, false);
        method = xx_data_get_u16(window + 0x0e, 2, 0, false);
        timestamp = xx_data_get_u32(window + 0x10, 4, 0, true);
        compressed_size = (int64_t)xx_data_get_u32(window + 0x14, 4, 0, true);
        uncompressed_size = (int64_t)xx_data_get_u32(window + 0x18, 4, 0, true);
        /* 0x20 attributes are not carried by a member. */
        member_crc = xx_data_get_u32(window + 0x1c, 4, 0, true);

        cursor = XX_TGCF_RECORD_SIZE;
        for (which = 0; which < 2; ++which) {
            int64_t start = cursor;

            while ((cursor < read_size) && (window[cursor] != 0U)) {
                /* 0x80..0xff is deliberately allowed: these are code-page
                 * encoded Windows paths and accented names are ordinary.
                 * Control bytes never appear in one, and a run of them is
                 * the signature of a window that is not a record at all. */
                if ((window[cursor] < 0x20U) || (window[cursor] == 0x7fU)) {
                    names_ok = false;
                    break;
                }
                ++cursor;
            }
            /* The terminator must fall inside the window: a name running to
             * the end of 0x924 bytes is misparsed data, not a path. */
            if (!names_ok || (cursor >= read_size) || ((cursor - start) > XX_TGCF_MAX_NAME_SIZE)) {
                names_ok = false;
                break;
            }
            name_start[which] = start;
            name_length[which] = cursor - start;
            ++cursor; /* the NUL */
        }
        if (!names_ok) break;
        if (cursor >= read_size) break;
        ++cursor; /* the flag byte */

        if (extended) {
            if ((cursor + 4) > read_size) break;
            payload_offset = (int64_t)xx_data_get_u32(window + cursor, 4, 0, true);
            cursor += 4;
        }
        cursor += 4; /* record CRC */
        record_end = offset + cursor;
        if (record_end > span) break;
        /* Before 0x0160 there is no payload pointer: the bytes begin where
         * the record ends. */
        if (!extended) payload_offset = record_end;
        /* A member whose extent leaves the file is a rejection, not a short
         * read to be patched up later. */
        if (!xx_tgcf_range_within(span, payload_offset, compressed_size)) {
            break;
        }

        if (split != XX_TGCF_SPLIT_FRAGMENT) {
            /* The long name is authoritative when the writer stored one. */
            chosen = (name_length[1] != 0) ? 1 : 0;
            name = xx_tgcf_make_name(window + name_start[chosen], (size_t)name_length[chosen]);
            if (!name) goto fail;
            /* A bare drive ("F:\") normalises away to nothing, and a name
             * that escapes the extraction directory is not a path this
             * writer produces. Either means the window was not a record. */
            if ((name[0] == '\0') || !xx_tgcf_path_safe(name)) {
                xx_str_free(name);
                goto fail;
            }

            xx_mem_zero(&member, sizeof(member));
            member.name = name;
            member.header_offset = self->base_address + offset;
            member.header_size = cursor;
            member.data_offset = self->base_address + payload_offset;
            member.compressed_size = compressed_size;
            member.uncompressed_size = uncompressed_size;
            /* The container's own method number, unchanged, so a listing
             * shows what the archive says; decode does the mapping. */
            member.method = method;
            member.timestamp = timestamp;
            /* Before 0x0160 the member CRC is the plain CRC-32 (seed and
             * final complement of all ones) of the member's uncompressed
             * bytes, in a record that is not a split piece; it is compared
             * on extraction. The 0x0160 writer uses another convention (seed
             * zero, no complement, by the Qt reader's account) of which no
             * sample has been seen: not compared. The header CRC and the
             * record CRC follow no CRC-32 convention that could be matched
             * to the samples and are not compared either. */
            member.crc32 = member_crc;
            member.has_crc = !extended && split == 0U;
            if (!xx_tgcf_add(stream, &member)) {
                xx_str_free(name);
                goto fail;
            }
        }

        if ((payload_offset + compressed_size) > payload_end) {
            payload_end = payload_offset + compressed_size;
        }
        /* Extended volumes walk the record list; older ones step over the
         * payload that follows each record. Either way cursor is at least
         * 0x24, so the offset strictly advances and the walk terminates. */
        offset = extended ? record_end : (payload_offset + compressed_size);
        if (offset > payload_end) payload_end = offset;
    }

    /* A header alone is not an archive: something must have parsed as a
     * member, or this was four bytes that happened to spell TGCF. */
    if (stream->count == 0U) goto fail;
    if (offset > payload_end) payload_end = offset;
    stream->archive_size = (payload_end < span) ? payload_end : span;
    return stream;

fail:
    xx_tgcf_stream_free(stream);
    return NULL;
}

/* Both size fields are attacker-controlled u32s; refuse an absurd member
 * rather than attempt the allocation it asks for. */

static bool xx_tgcf_decode(Abstractformat *self, const xx_tgcf_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd)
{
    uint8_t *packed;
    uint8_t *plain;
    size_t packed_size;
    size_t plain_size;
    size_t written = 0U;

    *out = NULL;
    *out_size = 0U;
    if (!self || !member) return false;
    if (member->compressed_size < 0 || member->uncompressed_size < 0) {
        return false;
    }
    if (member->compressed_size > XX_TGCF_MAX_DECODED || member->uncompressed_size > XX_TGCF_MAX_DECODED) {
        return false;
    }
    if (pd && xx_pd_is_stopped(pd)) return false;

    packed_size = (size_t)member->compressed_size;
    plain_size = (size_t)member->uncompressed_size;

    packed = (uint8_t *)xx_mem_alloc(packed_size != 0U ? packed_size : 1U);
    if (!packed) return false;
    if (packed_size != 0U && !xx_tgcf_read_at(self, member->data_offset, packed, packed_size)) {
        xx_mem_free(packed);
        return false;
    }
    /* The compressed read is the large one, so re-check the cancel flag. */
    if (pd && xx_pd_is_stopped(pd)) {
        xx_mem_free(packed);
        return false;
    }

    if (member->method == XX_TGCF_METHOD_STORE) {
        /* A stored member whose two size dwords disagree is not a stored
         * member: one of the two fields is being read as something it is
         * not, and handing back either length would be a guess. */
        if (plain_size != packed_size) {
            xx_mem_free(packed);
            return false;
        }
        if (member->has_crc && xx_crc32_calc(0U, packed, packed_size) != member->crc32) {
            xx_mem_free(packed);
            return false;
        }
        *out = packed;
        *out_size = packed_size;
        return true;
    }
    if (member->method != XX_TGCF_METHOD_ZLIB) {
        /* The format defines method numbers this reader does not implement.
         * Falling back to "stored" would hand the caller compressed bytes
         * labelled as the file, which nothing downstream can detect. */
        xx_mem_free(packed);
        return false;
    }

    plain = (uint8_t *)xx_mem_alloc(plain_size != 0U ? plain_size : 1U);
    if (!plain) {
        xx_mem_free(packed);
        return false;
    }
    /* The member is a whole zlib stream: its Adler-32 is verified when the
     * compressed length leaves room for it, then the member CRC. */
    if (!xx_zlib_stream_header_is_valid(packed, packed_size) || !xx_zlib_stream_decode_memory_checked(packed, packed_size, plain, plain_size, &written, NULL, 0U) ||
        written != plain_size || (member->has_crc && xx_crc32_calc(0U, plain, plain_size) != member->crc32)) {
        xx_mem_free(packed);
        xx_mem_free(plain);
        return false;
    }
    xx_mem_free(packed);
    *out = plain;
    *out_size = plain_size;
    return true;
}

/* ---------------------------------------------------------- lifecycle --- */

void xx_tgcf_init(xx_tgcf *archive, xx_io_device *device, int64_t base_address)
XX_ARCHIVE_INIT_BODY(archive, device, base_address, XX_ENDIAN_BIG, XX_FILE_TYPE_TGCF,
    "application/x-tgcf", "tgcf", xx_tgcf, archive->format.destroy = xx_tgcf_vtable_destroy;)

xx_tgcf *xx_tgcf_create(xx_io_device *device, int64_t base_address)
XX_ARCHIVE_CREATE_EARLY_BODY(xx_tgcf, archive, xx_tgcf_init, device, base_address)

void xx_tgcf_destroy(xx_tgcf *archive)
XX_ARCHIVE_DESTROY_BODY(archive)

void xx_tgcf_free(xx_tgcf *archive)
XX_ARCHIVE_FREE_BODY(archive, xx_tgcf_destroy)

static void xx_tgcf_vtable_destroy(Abstractformat *self)
{
    xx_tgcf_destroy((xx_tgcf *)self);
}

/* -------------------------------------------------------------- format -- */

bool xx_tgcf_check_is_valid(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_VALID_BODY(xx_tgcf_stream, xx_tgcf_parse, xx_tgcf_stream_free)
}

bool xx_tgcf_handle_base_info(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_HANDLE_BASE_BODY(xx_tgcf, xx_tgcf_stream, xx_tgcf_parse, xx_tgcf_stream_free)
}

int64_t xx_tgcf_get_format_size(Abstractformat *self, xx_pd_struct *pd)
{
    return xx_archive_size_cached(self, pd, 0, true);
}

uint64_t xx_tgcf_get_number_of_archive_records(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_COUNT_CACHED_BODY(self, pd, ((xx_tgcf *)self)->number_of_records, true)
}

/* ------------------------------------------------------------- records -- */

static bool xx_tgcf_set_record(xx_archive_record *record, const xx_tgcf_member *member)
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

xx_archive_record_state *xx_tgcf_create_archive_records_reading(Abstractformat *self, const xx_list_s *options, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_CREATE_BODY(xx_tgcf_stream, xx_tgcf_parse, xx_tgcf_stream_free, xx_tgcf_set_record)
}

const xx_archive_record *xx_tgcf_get_current_archive_record(Abstractformat *self, xx_archive_record_state *state)
{
    return self && state && state->format == self && state->has_record ? &state->current_record : NULL;
}

bool xx_tgcf_archive_record_move_to_next(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_NEXT_BODY(xx_tgcf_stream, xx_tgcf_set_record)
}

XX_ARCHIVE_DEFINE_DECODED_UNPACK_ADAPTERS(xx_tgcf_unpack, xx_tgcf_stream, xx_tgcf_member, xx_tgcf_decode, xx_tgcf_path_safe)
bool xx_tgcf_unpack_current_archive_record(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    return xx_archive_unpack_decoded_legacy(self, state, &xx_tgcf_unpack_ops, pd);
}

void xx_tgcf_free_archive_records_reading(Abstractformat *self, xx_archive_record_state *state)
{
    (void)self;
    xx_archive_record_state_free(state);
}
