#include "../../xx_archive_reader_common.h"
#include "../../xx_archive_unpack_helpers.h"
#include "../../xx_archive_reader_templates.h"
#include "../../xx_archive_record_helpers.h"
#include "../../xx_archive_name_policy.h"
#include "../../xx_format_io_helpers.h"
/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * EALIB archives.
 *
 * Header, from offset 0:
 *
 *   0x00  char[5]  "EALIB"
 *   0x05  u16 LE   number of members, at least 1
 *   0x07           the directory starts here
 *
 * The directory holds member count PLUS ONE entries of 18 bytes each. The
 * extra entry is a sentinel: it carries no member, it exists only so that
 * the last real member has a next-offset to be measured against.
 *
 *   +0x00  char[13] member name, NUL padded; byte 12 is always the NUL
 *   +0x0D  u8       method
 *   +0x0E  u32 LE   absolute file offset of the member data, read signed
 *
 * A member's size is the NEXT entry's offset minus its own -- no size is
 * stored anywhere. Methods:
 *
 *   0, 3  stored; the stream is the member, size and all
 *   1     Okumura LZSS (4 KiB ring, F = 18, threshold 3, ring cleared to
 *         0x00 rather than 0x20)
 *   4     PKWARE DCL "implode"
 *
 * For methods 1 and 4 the member opens with a little-endian u32 uncompressed
 * size and the codec stream begins behind it, so the payload is four bytes
 * shorter than the entry-to-entry distance. Method 2 exists in the method
 * space but no decoder does, and the reference extractor refuses it too;
 * refusing the whole archive is better than emitting garbage for one member.
 *
 * "EALIB" is only five bytes of ordinary ASCII. What actually decides the
 * format is that the payload area tiles exactly: the first entry's offset is
 * the byte just past the directory, and the sentinel's offset is EOF. That
 * pins both ends of the file against the directory and is what makes the
 * short magic safe to detect on.
 */

#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/formats/archive/ealib/xx_ealib.h"
#include "../../common/xx_format_options.h"

#include "xxfclib/algo/store/xx_store.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/strings/xx_string.h"
#include "xxfclib/algo/ea/xx_ea.h"
#include "xxfclib/algo/dcl/xx_dcl.h"

#include <stdio.h>
#include "xxfclib/data/xx_data.h"

#define XX_EALIB_COPY_CHUNK (64 * 1024)

typedef struct xx_ealib_member_s {
    char *name;
    int64_t header_offset;
    int64_t header_size;
    int64_t data_offset;
    int64_t compressed_size;
    int64_t uncompressed_size;
    uint32_t method;
    uint64_t timestamp;
    bool is_folder;
} xx_ealib_member;

typedef struct xx_ealib_stream_s {
    xx_ealib_member *items;
    size_t count;
    size_t index;
    int64_t archive_size;
} xx_ealib_stream;

static void xx_ealib_vtable_destroy(Abstractformat *self);

/* ------------------------------------------------------------- helpers -- */

static bool xx_ealib_read_at(Abstractformat *self, int64_t offset, uint8_t *buffer, size_t size)
{
    return xx_format_read_exact_abs(self ? self->device : NULL, offset, buffer, size, SIZE_MAX);
}

static bool xx_ealib_range_within(int64_t total, int64_t offset, int64_t size)
{
    return offset >= 0 && size >= 0 && offset <= total && size <= total - offset;
}

/* Refuse anything that would escape the extraction directory. */
static bool xx_ealib_path_safe(const char *name)
{
    return xx_archive_name_policy_ok(name, XX_NAME_LEGACY_SLASH_PARENT);
}

static void xx_ealib_stream_free(void *pointer)
{
    XX_ARCHIVE_STREAM_FREE_BODY(xx_ealib_stream)
}

/* Append a member, taking ownership of @p name. */
static bool xx_ealib_add(xx_ealib_stream *stream, const xx_ealib_member *member)
{
    xx_ealib_member *grown = (xx_ealib_member *)xx_mem_realloc(stream->items, sizeof(*grown) * (stream->count + 1U));

    if (!grown) return false;
    stream->items = grown;
    stream->items[stream->count++] = *member;
    return true;
}

#define XX_EALIB_HEADER_SIZE 7
#define XX_EALIB_ENTRY_SIZE 18
#define XX_EALIB_NAME_SIZE 13
#define XX_EALIB_METHOD_OFFSET 13
#define XX_EALIB_OFFSET_OFFSET 14
#define XX_EALIB_MAX_MEMBERS 65535
#define XX_EALIB_NAME_BUFFER 48
#define XX_EALIB_MAX_DECODED (256 * 1024 * 1024)
#define XX_EALIB_METHOD_STORED 0U
#define XX_EALIB_METHOD_LZSS 1U
#define XX_EALIB_METHOD_STORED_ALT 3U
#define XX_EALIB_METHOD_DCL 4U

/* Forward declarations: the parse and the decode
 * call into each other's helpers. */
static bool xx_ealib_raw_name_valid(const uint8_t *entry);
static void xx_ealib_name_to_string(const uint8_t *entry, size_t index, char *out);
static xx_ealib_stream *xx_ealib_parse(Abstractformat *self, xx_pd_struct *pd);
static bool xx_ealib_decode(Abstractformat *self, const xx_ealib_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd);

/* The count field is 16 bit, so this is the producer's hard limit and not a
 * policy choice; the sentinel entry rides on top of it. */
/* Worst case each of the 13 name bytes escapes to three characters. */

/* The 13-byte name field is NUL padded and byte 12 is always the terminator.
 * Every member of the reference corpus is plain printable ASCII with CLEAN
 * padding -- nothing but NULs behind the first one. Unlike the sibling EA
 * format the packer does not leave a previous name's tail here, so demanding
 * clean padding costs nothing and is one of the structural rules that stops
 * random data from parsing as a directory. */
static bool xx_ealib_raw_name_valid(const uint8_t *entry)
{
    bool padding = false;
    size_t index;

    if (entry[0] == 0U) return false;
    for (index = 0U; index < (size_t)XX_EALIB_NAME_SIZE; ++index) {
        uint8_t byte = entry[index];

        if (byte == 0U) {
            padding = true;
        } else if (padding) {
            return false;
        } else if (byte < 0x20U || byte > 0x7eU) {
            return false;
        }
    }
    return true;
}

/* Names are DOS 8.3 identifiers throughout the corpus, but the field is raw
 * bytes. Path separators and the Windows reserved punctuation are escaped as
 * %XX rather than folded to '_': escaping is reversible and, unlike folding,
 * cannot collapse two distinct members onto one output file. */
static void xx_ealib_name_to_string(const uint8_t *entry, size_t index, char *out)
{
    static const char digits[] = "0123456789ABCDEF";
    size_t length = 0U;
    size_t at;
    size_t written = 0U;

    while (length < (size_t)XX_EALIB_NAME_SIZE && entry[length] != 0U) {
        ++length;
    }
    while (length > 0U && entry[length - 1U] == ' ') --length;

    for (at = 0U; at < length; ++at) {
        uint8_t byte = entry[at];
        bool safe = byte > 0x20U && byte < 0x7fU && byte != '%' && byte != '/' && byte != '\\' && byte != ':' && byte != '*' && byte != '?' && byte != '"' &&
                    byte != '<' && byte != '>' && byte != '|';

        if (safe) {
            out[written++] = (char)byte;
        } else {
            out[written++] = '%';
            out[written++] = digits[(byte >> 4) & 0x0fU];
            out[written++] = digits[byte & 0x0fU];
        }
    }
    out[written] = '\0';
    if (written == 0U) {
        xx_rt_snprintf(out, (size_t)XX_EALIB_NAME_BUFFER, "record%u", (unsigned)index);
    }
}

/* Some LIBs leave a tiny producer trailer after the sentinel.  A CAT can
 * instead concatenate another EALIB stream immediately at that boundary.
 * Verify the latter's directory boundaries before treating a large trailer
 * as another archive rather than accepting arbitrary appended bytes. */
static bool xx_ealib_tail_valid(Abstractformat *self, int64_t start, int64_t trailing_size)
{
    uint8_t header[XX_EALIB_HEADER_SIZE];
    uint8_t offset[4];
    int64_t directory_end;
    int64_t nested_end;
    uint16_t count;

    if (trailing_size == 0 || trailing_size <= 16) return true;
    if (trailing_size < XX_EALIB_HEADER_SIZE + 2 * XX_EALIB_ENTRY_SIZE || !xx_ealib_read_at(self, start, header, sizeof(header)) ||
        xx_rt_memcmp(header, "EALIB", 5U) != 0)
        return false;
    count = xx_data_get_u16(header + 5, 2, 0, false);
    if (count == 0U) return false;
    directory_end = XX_EALIB_HEADER_SIZE + (int64_t)(count + 1U) * XX_EALIB_ENTRY_SIZE;
    if (directory_end > trailing_size || !xx_ealib_read_at(self, start + XX_EALIB_HEADER_SIZE + XX_EALIB_OFFSET_OFFSET, offset, sizeof(offset)) ||
        (int64_t)(int32_t)xx_data_get_u32(offset, 4, 0, false) != directory_end)
        return false;
    if (!xx_ealib_read_at(self, start + XX_EALIB_HEADER_SIZE + (int64_t)count * XX_EALIB_ENTRY_SIZE + XX_EALIB_OFFSET_OFFSET, offset, sizeof(offset))) return false;
    nested_end = (int64_t)(int32_t)xx_data_get_u32(offset, 4, 0, false);
    return nested_end >= directory_end && nested_end <= trailing_size;
}

static xx_ealib_stream *xx_ealib_parse(Abstractformat *self, xx_pd_struct *pd)
{
    xx_ealib_stream *stream = NULL;
    uint8_t *directory = NULL;
    uint8_t header[XX_EALIB_HEADER_SIZE];
    uint8_t prefix[4];
    char name[XX_EALIB_NAME_BUFFER];
    int64_t total;
    int64_t span;
    int64_t directory_offset;
    int64_t directory_size;
    int64_t first_offset;
    int64_t sentinel_offset;
    int32_t member_count;
    int32_t index;

    if (!self || !self->device || self->base_address < 0) return NULL;
    total = xx_io_total_size(self->device);
    if (total < self->base_address) return NULL;
    span = total - self->base_address;
    /* Header plus one member entry plus the sentinel entry. */
    if (span < XX_EALIB_HEADER_SIZE + 2 * XX_EALIB_ENTRY_SIZE) return NULL;

    if (!xx_ealib_read_at(self, self->base_address, header, (size_t)XX_EALIB_HEADER_SIZE)) {
        return NULL;
    }
    if (xx_rt_memcmp(header, "EALIB", 5U) != 0) return NULL;

    member_count = (int32_t)xx_data_get_u16(header + 5, 2, 0, false);
    /* An archive with no members is not representable: the directory would
     * be the sentinel alone and the tiling rules below would be vacuous. */
    if (member_count < 1 || member_count > XX_EALIB_MAX_MEMBERS) return NULL;

    directory_offset = XX_EALIB_HEADER_SIZE;
    directory_size = (int64_t)(member_count + 1) * XX_EALIB_ENTRY_SIZE;
    if (!xx_ealib_range_within(span, directory_offset, directory_size)) {
        return NULL;
    }

    directory = (uint8_t *)xx_mem_alloc((size_t)directory_size);
    if (!directory) return NULL;
    if (!xx_ealib_read_at(self, self->base_address + directory_offset, directory, (size_t)directory_size)) {
        xx_mem_free(directory);
        return NULL;
    }

    /* Every entry, the sentinel included, must carry the name terminator and
     * a non-negative offset; the offset is a signed 32-bit quantity in the
     * reference detector. */
    for (index = 0; index <= member_count; ++index) {
        const uint8_t *entry = directory + (size_t)index * XX_EALIB_ENTRY_SIZE;

        if (pd && xx_pd_is_stopped(pd)) {
            xx_mem_free(directory);
            return NULL;
        }
        if (entry[XX_EALIB_NAME_SIZE - 1] != 0U) {
            xx_mem_free(directory);
            return NULL;
        }
        if ((int32_t)xx_data_get_u32(entry + XX_EALIB_OFFSET_OFFSET, 4, 0, false) < 0) {
            xx_mem_free(directory);
            return NULL;
        }
    }

    first_offset = (int64_t)(int32_t)xx_data_get_u32(directory + XX_EALIB_OFFSET_OFFSET, 4, 0, false);
    sentinel_offset = (int64_t)(int32_t)xx_data_get_u32(directory + (size_t)member_count * XX_EALIB_ENTRY_SIZE + XX_EALIB_OFFSET_OFFSET, 4, 0, false);
    /* The first entry starts behind the directory.  The sentinel bounds the
     * payload; any remaining bytes must be a short trailer or the start of
     * another structurally valid EALIB archive. */
    if (first_offset != directory_offset + directory_size) {
        xx_mem_free(directory);
        return NULL;
    }
    if (sentinel_offset < first_offset || sentinel_offset > span || !xx_ealib_tail_valid(self, self->base_address + sentinel_offset, span - sentinel_offset)) {
        xx_mem_free(directory);
        return NULL;
    }

    stream = (xx_ealib_stream *)xx_mem_alloc(sizeof(*stream));
    if (!stream) {
        xx_mem_free(directory);
        return NULL;
    }
    xx_mem_zero(stream, sizeof(*stream));

    for (index = 0; index < member_count; ++index) {
        const uint8_t *entry = directory + (size_t)index * XX_EALIB_ENTRY_SIZE;
        xx_ealib_member member;
        uint32_t method;
        int64_t entry_offset;
        int64_t next_offset;
        int64_t size;

        if (pd && xx_pd_is_stopped(pd)) goto fail;
        entry_offset = (int64_t)(int32_t)xx_data_get_u32(entry + XX_EALIB_OFFSET_OFFSET, 4, 0, false);
        next_offset = (int64_t)(int32_t)xx_data_get_u32(entry + XX_EALIB_ENTRY_SIZE + XX_EALIB_OFFSET_OFFSET, 4, 0, false);
        size = next_offset - entry_offset;
        /* Offsets must not run backwards: a negative size would otherwise
         * let two members claim overlapping payloads. */
        if (size < 0) goto fail;
        if (!xx_ealib_range_within(span, entry_offset, size)) goto fail;
        /* Only the real entries are name-checked. The sentinel carries no
         * member and the corpus leaves its name field zeroed, so requiring a
         * valid name there would reject every archive. */
        if (!xx_ealib_raw_name_valid(entry)) goto fail;

        method = (uint32_t)entry[XX_EALIB_METHOD_OFFSET];
        xx_mem_zero(&member, sizeof(member));
        if (method == XX_EALIB_METHOD_STORED || method == XX_EALIB_METHOD_STORED_ALT) {
            member.data_offset = self->base_address + entry_offset;
            member.compressed_size = size;
            member.uncompressed_size = size;
        } else if (method == XX_EALIB_METHOD_LZSS || method == XX_EALIB_METHOD_DCL) {
            int64_t uncompressed;

            /* A compressed member opens with a little-endian u32
             * uncompressed size; the codec stream begins behind it. */
            if (size < 4) goto fail;
            if (!xx_ealib_read_at(self, self->base_address + entry_offset, prefix, 4U)) {
                goto fail;
            }
            uncompressed = (int64_t)(int32_t)xx_data_get_u32(prefix, 4, 0, false);
            if (uncompressed < 0) goto fail;
            member.data_offset = self->base_address + entry_offset + 4;
            member.compressed_size = size - 4;
            member.uncompressed_size = uncompressed;
        } else {
            /* Method 2 is in the method space but has no decoder anywhere,
             * and the reference extractor refuses it as well. Refusing the
             * archive beats listing a member whose bytes cannot be
             * produced. */
            goto fail;
        }
        xx_ealib_name_to_string(entry, (size_t)index, name);
        member.name = xx_str_dup(name);
        if (!member.name) goto fail;
        member.header_offset = self->base_address + directory_offset + (int64_t)index * XX_EALIB_ENTRY_SIZE;
        member.header_size = XX_EALIB_ENTRY_SIZE;
        member.method = method;
        member.timestamp = 0U;
        member.is_folder = false;
        if (!xx_ealib_add(stream, &member)) {
            xx_str_free(member.name);
            goto fail;
        }
    }

    xx_mem_free(directory);
    directory = NULL;
    if (pd && xx_pd_is_stopped(pd)) goto fail;
    stream->archive_size = sentinel_offset;
    return stream;

fail:
    xx_mem_free(directory);
    xx_ealib_stream_free(stream);
    return NULL;
}

/* The four-byte prefix of a compressed member is attacker-controlled, so it
 * is capped before it becomes an allocation. */

/* The container's own method numbers, unchanged: a listing shows what the
 * directory actually says, and the mapping to a codec lives only here. */

static bool xx_ealib_decode(Abstractformat *self, const xx_ealib_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd)
{
    uint8_t *packed = NULL;
    uint8_t *plain = NULL;
    size_t plain_size;
    size_t written = 0U;
    bool stored;

    if (!out || !out_size) return false;
    *out = NULL;
    *out_size = 0U;
    if (!self || !member) return false;
    if (pd && xx_pd_is_stopped(pd)) return false;

    stored = (member->method == XX_EALIB_METHOD_STORED) || (member->method == XX_EALIB_METHOD_STORED_ALT);
    /* Method 2, and anything else the directory might carry, has no decoder.
     * Falling through to the stored path would hand back a compressed
     * bitstream dressed as file data, which nothing downstream can tell from
     * the real thing. */
    if (!stored && member->method != XX_EALIB_METHOD_LZSS && member->method != XX_EALIB_METHOD_DCL) {
        return false;
    }

    if (member->compressed_size < 0 || member->uncompressed_size < 0) {
        return false;
    }
    if (member->uncompressed_size > XX_EALIB_MAX_DECODED) return false;
    if ((uint64_t)member->compressed_size > (uint64_t)SIZE_MAX) return false;
    if (stored && member->compressed_size != member->uncompressed_size) {
        return false;
    }
    /* Both codecs emit at least one byte for at least one byte of input, so
     * an empty compressed member is malformed rather than an empty file. */
    if (!stored && (member->compressed_size == 0 || member->uncompressed_size == 0)) {
        return false;
    }

    plain_size = (size_t)member->uncompressed_size;
    if (member->compressed_size > 0) {
        packed = (uint8_t *)xx_mem_alloc((size_t)member->compressed_size);
        if (!packed) return false;
        if (!xx_ealib_read_at(self, member->data_offset, packed, (size_t)member->compressed_size)) {
            xx_mem_free(packed);
            return false;
        }
    }
    if (pd && xx_pd_is_stopped(pd)) {
        xx_mem_free(packed);
        return false;
    }

    /* xx_mem_alloc(0) returns NULL, which the caller cannot tell from a
     * failure, so an empty stored member still gets one byte. */
    plain = (uint8_t *)xx_mem_alloc(plain_size ? plain_size : (size_t)1);
    if (!plain) {
        xx_mem_free(packed);
        return false;
    }

    if (stored) {
        size_t at;

        for (at = 0U; at < plain_size; ++at) plain[at] = packed[at];
        written = plain_size;
    } else if (member->method == XX_EALIB_METHOD_LZSS) {
        if (!xx_ea_lib_decode_memory(packed, (size_t)member->compressed_size, plain, plain_size, &written)) {
            xx_mem_free(packed);
            xx_mem_free(plain);
            return false;
        }
    } else if (!xx_dcl_decode_memory(packed, (size_t)member->compressed_size, plain, plain_size, &written)) {
        xx_mem_free(packed);
        xx_mem_free(plain);
        return false;
    }
    xx_mem_free(packed);

    /* Returning true with fewer bytes than the prefix promised is the one
     * failure the caller cannot detect. It matters most here because methods
     * 1 and 4 are told apart by a single directory byte, and the wrong codec
     * on the right bytes usually stops early rather than failing outright. */
    if (written != plain_size) {
        xx_mem_free(plain);
        return false;
    }
    *out = plain;
    *out_size = written;
    return true;
}

/* ---------------------------------------------------------- lifecycle --- */

void xx_ealib_init(xx_ealib *archive, xx_io_device *device, int64_t base_address)
XX_ARCHIVE_INIT_BODY(archive, device, base_address, XX_ENDIAN_LITTLE, XX_FILE_TYPE_EALIB,
    "application/x-ealib", "lib", xx_ealib, archive->format.destroy = xx_ealib_vtable_destroy;)

xx_ealib *xx_ealib_create(xx_io_device *device, int64_t base_address)
{
    xx_ealib *archive = (xx_ealib *)xx_mem_alloc(sizeof(*archive));

    if (!archive) return NULL;
    xx_ealib_init(archive, device, base_address);
    return archive;
}

void xx_ealib_destroy(xx_ealib *archive)
XX_ARCHIVE_DESTROY_BODY(archive)

void xx_ealib_free(xx_ealib *archive)
XX_ARCHIVE_FREE_BODY(archive, xx_ealib_destroy)

static void xx_ealib_vtable_destroy(Abstractformat *self)
{
    xx_ealib_destroy((xx_ealib *)self);
}

/* -------------------------------------------------------------- format -- */

bool xx_ealib_check_is_valid(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_VALID_BODY(xx_ealib_stream, xx_ealib_parse, xx_ealib_stream_free)
}

bool xx_ealib_handle_base_info(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_HANDLE_BASE_BODY(xx_ealib, xx_ealib_stream, xx_ealib_parse, xx_ealib_stream_free)
}

int64_t xx_ealib_get_format_size(Abstractformat *self, xx_pd_struct *pd)
{
    return xx_archive_size_cached(self, pd, 0, true);
}

uint64_t xx_ealib_get_number_of_archive_records(Abstractformat *self, xx_pd_struct *pd)
{
    if (!self || (!self->base_info_handled && !xx_format_handle_base_info(self, pd))) {
        return 0U;
    }
    return self->is_valid ? ((xx_ealib *)self)->number_of_records : 0U;
}

/* ------------------------------------------------------------- records -- */

static bool xx_ealib_set_record(xx_archive_record *record, const xx_ealib_member *member)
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

xx_archive_record_state *xx_ealib_create_archive_records_reading(Abstractformat *self, const xx_list_s *options, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_CREATE_BODY(xx_ealib_stream, xx_ealib_parse, xx_ealib_stream_free, xx_ealib_set_record)
}

const xx_archive_record *xx_ealib_get_current_archive_record(Abstractformat *self, xx_archive_record_state *state)
{
    return self && state && state->format == self && state->has_record ? &state->current_record : NULL;
}

bool xx_ealib_archive_record_move_to_next(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_NEXT_BODY(xx_ealib_stream, xx_ealib_set_record)
}

XX_ARCHIVE_DEFINE_DECODED_UNPACK_ADAPTERS(xx_ealib_unpack_current_archive_record_b14, xx_ealib_stream, xx_ealib_member, xx_ealib_decode, xx_ealib_path_safe)
bool xx_ealib_unpack_current_archive_record(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    return xx_archive_unpack_decoded_legacy(self, state, &xx_ealib_unpack_current_archive_record_b14_ops, pd);
}

void xx_ealib_free_archive_records_reading(Abstractformat *self, xx_archive_record_state *state)
{
    (void)self;
    xx_archive_record_state_free(state);
}
