/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * SPIS archives.
 *
 * The file opens with a 21-byte archive header:
 *
 *   0x00  5 bytes magic "SPIS\x1a"
 *   0x05  3 bytes method tag: "NON", "RLE", "LZH", "CUS" or "LH5"
 *   0x08  u32 LE total uncompressed size of this segment
 *   0x0c  u8  archive type: 0 = single payload, 1 = member directory
 *   0x0d  u32 LE byte-sum checksum (type 0 only; unused in type 1)
 *   0x11  u32 LE flags, 0..2 (2 = payloads are XOR masked)
 *
 * Type 0 is one member: everything after the header is its payload, the
 * method tag in the header is its method, and the header's size field is its
 * uncompressed length. It carries no name, so the reader synthesises
 * "payload.<ext>" from a sniff of the first decoded bytes.
 *
 * Type 1 is a chain of 25-byte record headers, each followed by its name and
 * then its payload:
 *
 *   0x00  u16 LE name length, 1..4096
 *   0x02  u32 LE packed DOS date/time, date in the high word
 *   0x06  u16 LE DOS attributes
 *   0x08  u32 LE uncompressed size
 *   0x0c  u32 LE compressed size
 *   0x10  u8  method: 0 NON, 1 RLE, 2 LZH, 3 CUS, 4 LH5
 *   0x11  u32 LE byte-sum checksum over the DECOMPRESSED member
 *   0x15  u32 LE flags, 0..2
 *   0x19  name, exactly nameLen bytes, "\dir\file" with a LEADING separator
 *
 * A type-1 chain may be interrupted by a REPEATED 21-byte archive header,
 * which starts a new segment: every header states the uncompressed total of
 * its OWN segment, so the running sum is closed and restarted at each one.
 * The magic can never be mistaken for a record header, because it would mean
 * a name length of 0x5053 bytes, far over the cap.
 */

#include "../../xx_archive_reader_common.h"
#include "../../xx_extract_names.h"
#include "../../xx_archive_reader_templates.h"
#include "../../xx_archive_record_helpers.h"
#include "../../xx_archive_name_policy.h"
#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/formats/archive/spis/xx_spis.h"
#include "../../common/xx_format_options.h"

#include "xxfclib/algo/store/xx_store.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/strings/xx_string.h"
#include "xxfclib/algo/lzh/xx_lzh.h"
#include "../../../algo/lzh/xx_lzh5_internal.h"
#include "xx_spis_key_internal.h"

#include <stdio.h>
#include "xxfclib/data/xx_data.h"

#define XX_SPIS_COPY_CHUNK (64 * 1024)

typedef struct xx_spis_member_s {
    char *name;
    int64_t header_offset;
    int64_t header_size;
    int64_t data_offset;
    int64_t compressed_size;
    int64_t uncompressed_size;
    uint32_t method;
    uint64_t timestamp;
    bool is_folder;
} xx_spis_member;

typedef struct xx_spis_small_context_s {
    uint8_t *snapshot;
    size_t size;
    int64_t base;
    uint32_t key;
    /* Byte offset within @snapshot of the little-endian stored checksum that the
     * recovered mask is verified against. The type-1 single-member path sets it
     * to the record header's field (XX_SPIS_HEADER_SIZE + 17); the type-0
     * single-member path sets it to the archive header's field (13). */
    size_t stored_off;
} xx_spis_small_context;

typedef struct xx_spis_stream_s {
    xx_spis_member *items;
    size_t count;
    size_t index;
    int64_t archive_size;
    uint32_t key;
    bool key_ready;
    bool truncated_tail;
    xx_spis_small_context *small;
    xx_spis_small_context *multi;
} xx_spis_stream;

static void xx_spis_vtable_destroy(Abstractformat *self);

/* ------------------------------------------------------------- helpers -- */

static bool xx_spis_read_at(Abstractformat *self, int64_t offset, uint8_t *buffer, size_t size)
{
    size_t completed = 0U;
    int64_t cursor;
    bool result = false;
    if (!self || !self->device || offset < 0 || (cursor = xx_io_tell(self->device)) < 0) return false;
    if (xx_io_seek64(self->device, offset, SEEK_SET) != 0) goto done;
    while (completed < size) {
        ssize_t received = xx_io_read(self->device, buffer + completed, size - completed);
        if (received <= 0 || (size_t)received > size - completed) goto done;
        completed += (size_t)received;
    }
    result = true;
done:
    if (xx_io_seek64(self->device, cursor, SEEK_SET) != 0) result = false;
    return result;
}

static bool xx_spis_range_within(int64_t total, int64_t offset, int64_t size)
{
    return offset >= 0 && size >= 0 && offset <= total && size <= total - offset;
}

/* Refuse anything that would escape the extraction directory. */
static bool xx_spis_path_safe(const char *name)
{
    return xx_archive_name_policy_ok(name, XX_NAME_LEGACY_SLASH_PARENT);
}

static void xx_spis_stream_free(void *pointer)
{
    xx_spis_stream *stream = (xx_spis_stream *)pointer;
    size_t index;

    if (!stream) return;
    for (index = 0U; index < stream->count; ++index) {
        xx_str_free(stream->items[index].name);
    }
    if (stream->small) {
        xx_mem_free(stream->small->snapshot);
        xx_mem_free(stream->small);
    }
    if (stream->multi) {
        xx_mem_free(stream->multi->snapshot);
        xx_mem_free(stream->multi);
    }
    xx_mem_free(stream->items);
    xx_mem_free(stream);
}

/* Append a member, taking ownership of @p name. */
static bool xx_spis_add(xx_spis_stream *stream, const xx_spis_member *member)
{
    xx_spis_member *grown = (xx_spis_member *)xx_mem_realloc(stream->items, sizeof(*grown) * (stream->count + 1U));

    if (!grown) return false;
    stream->items = grown;
    stream->items[stream->count++] = *member;
    return true;
}

#define XX_SPIS_MAX_MEMBERS 100000
#define XX_SPIS_SNIFF_PACKED 512
#define XX_SPIS_SNIFF_SIZE 64
#define XX_SPIS_HEADER_SIZE 21
#define XX_SPIS_RECORD_HEADER_SIZE 25
#define XX_SPIS_MAX_MEMBER_SIZE ((int64_t)512 * 1024 * 1024)
#define XX_SPIS_MAX_NAME 4096
#define XX_SPIS_MAX_DECODED ((int64_t)256 * 1024 * 1024)
#define XX_SPIS_METHOD_NON 0U
#define XX_SPIS_METHOD_RLE 1U
#define XX_SPIS_METHOD_LZH 2U
#define XX_SPIS_METHOD_CUS 3U
#define XX_SPIS_METHOD_LH5 4U
#define XX_SPIS_METHOD_INVALID 5U
#define XX_SPIS_FLAG_MAX 2U
#define XX_SPIS_FLAG_OBFUSCATED 2U
#define XX_SPIS_FLAG_KEY 0x01f4410bU
#define XX_SPIS_KEY_PROBE_MAX_RAW 256U
#define XX_SPIS_KEY_PROBE_MAX_PACKED (64U * 1024U)
#define XX_SPIS_RLE_ESCAPE 0x94U

/* Forward declarations: the parse and the decode
 * call into each other's helpers. */
static uint32_t xx_spis_tag_method(const uint8_t *tag);
static char *xx_spis_make_name(const uint8_t *raw, size_t size);
static bool xx_spis_parse_single(Abstractformat *self, int64_t span, uint32_t method, uint32_t total_raw, uint32_t checksum, xx_spis_stream *stream);
static xx_spis_stream *xx_spis_parse(Abstractformat *self, xx_pd_struct *pd);
static bool xx_spis_rle_decode(const uint8_t *input, size_t input_size, uint8_t *output, size_t output_size, size_t *written, bool partial);
static bool xx_spis_checksum_matches(uint32_t method, uint32_t flags, uint32_t stored, uint32_t sum, uint32_t key);
static bool xx_spis_member_guard(Abstractformat *self, const xx_spis_member *member, uint32_t *flags, uint32_t *checksum);
static bool xx_spis_prepare_key(Abstractformat *self, xx_spis_stream *stream, xx_pd_struct *pd);
static bool xx_spis_decode(Abstractformat *self, const xx_spis_member *member, uint32_t key, uint8_t **out, size_t *out_size, xx_pd_struct *pd);

/* No member count is stored, so this is a runaway guard rather than a format
 * limit; it matches the reference implementation's bound. */
/* How many payload bytes the type-0 extension sniff may look at, and how many
 * decoded bytes it needs. */

/* Maps the 3-byte header tag to the same method numbers the record headers
 * use, so a listing shows one vocabulary. */
/* Keep all records when DOS/Windows filenames collide, including names
 * that differ only in case. Reserve original names before choosing suffixes;
 * a later real "(0)file" must not be overwritten by an earlier duplicate. */
static unsigned char xx_spis_fold(unsigned char c)
{
    return c >= 'A' && c <= 'Z' ? (unsigned char)(c + ('a' - 'A')) : c;
}
static size_t xx_spis_name_slot(char **slots, size_t capacity, const char *name)
{
    const unsigned char *p = (const unsigned char *)name;
    uint32_t hash = UINT32_C(2166136261);
    size_t slot;
    while (*p) {
        hash ^= xx_spis_fold(*p++);
        hash *= UINT32_C(16777619);
    }
    slot = (size_t)hash & (capacity - 1U);
    while (slots[slot]) {
        const unsigned char *a = (const unsigned char *)slots[slot], *b = (const unsigned char *)name;
        while (*a && *b && xx_spis_fold(*a) == xx_spis_fold(*b)) {
            ++a;
            ++b;
        }
        if (!*a && !*b) break;
        slot = (slot + 1U) & (capacity - 1U);
    }
    return slot;
}
static bool xx_spis_unique_names(xx_spis_stream *stream, xx_pd_struct *pd)
{
    size_t capacity = 8U, i;
    char **reserved, **used;
    bool ok = false;
    while (capacity < stream->count * 2U) capacity *= 2U;
    reserved = (char **)xx_mem_calloc(capacity * 2U, sizeof(*reserved));
    if (!reserved) return false;
    used = reserved + capacity;
    for (i = 0U; i < stream->count; ++i) {
        size_t slot = xx_spis_name_slot(reserved, capacity, stream->items[i].name);
        if (!reserved[slot]) reserved[slot] = stream->items[i].name;
    }
    for (i = 0U; i < stream->count; ++i) {
        char *name = stream->items[i].name;
        size_t slot = xx_spis_name_slot(used, capacity, name);
        if (pd && xx_pd_is_stopped(pd)) goto done;
        if (used[slot]) {
            size_t length = xx_rt_strlen(name), prefix = 0U, j;
            unsigned serial;
            char *candidate = (char *)xx_mem_alloc(length + 32U);
            if (!candidate) goto done;
            for (j = 0U; j < length; ++j)
                if (name[j] == '/') prefix = j + 1U;
            for (serial = 0U; serial <= stream->count; ++serial) {
                xx_rt_snprintf(candidate, length + 32U, "%.*s(%u)%s", (int)prefix, name, serial, name + prefix);
                slot = xx_spis_name_slot(used, capacity, candidate);
                if (!used[slot] && !reserved[xx_spis_name_slot(reserved, capacity, candidate)]) break;
            }
            if (serial > stream->count) {
                xx_mem_free(candidate);
                goto done;
            }
            stream->items[i].name = candidate;
            xx_str_free(name);
            name = candidate;
        }
        used[slot] = name;
    }
    ok = true;
done:
    xx_mem_free(reserved);
    return ok;
}

static uint32_t xx_spis_tag_method(const uint8_t *tag)
{
    if (xx_rt_memcmp(tag, "NON", 3) == 0) return XX_SPIS_METHOD_NON;
    if (xx_rt_memcmp(tag, "RLE", 3) == 0) return XX_SPIS_METHOD_RLE;
    if (xx_rt_memcmp(tag, "LZH", 3) == 0) return XX_SPIS_METHOD_LZH;
    if (xx_rt_memcmp(tag, "CUS", 3) == 0) return XX_SPIS_METHOD_CUS;
    if (xx_rt_memcmp(tag, "LH5", 3) == 0) return XX_SPIS_METHOD_LH5;
    return XX_SPIS_METHOD_INVALID;
}

/*
 * Member names are stored DOS-style with a LEADING separator ("\dir\file").
 * The reference strips it rather than treating the name as absolute, so this
 * does too; everything else - empty, "." or ".." components, a drive colon -
 * is a refusal.
 *
 * The reference decodes the raw bytes as Latin-1, but a name outside printable
 * ASCII is far more likely to be payload bytes read as a header than a real
 * member, and that is exactly the false positive this format has least other
 * defence against. Printable ASCII only.
 */
static char *xx_spis_make_name(const uint8_t *raw, size_t size)
{
    char *name;
    size_t index;
    size_t start = 0U;
    size_t length;
    size_t part;

    if (size == 0U || size > (size_t)XX_SPIS_MAX_NAME) return NULL;
    for (index = 0U; index < size; ++index) {
        if (raw[index] < 0x20U || raw[index] > 0x7EU) return NULL;
        if (!xx_extract_maps_names() && raw[index] == ':') return NULL;
    }
    name = (char *)xx_mem_alloc(size + 1U);
    if (!name) return NULL;
    for (index = 0U; index < size; ++index) {
        name[index] = (raw[index] == '\\') ? '/' : (char)raw[index];
    }
    name[size] = 0;
    while (start < size && name[start] == '/') ++start;
    length = size - start;
    if (length == 0U) {
        xx_str_free(name);
        return NULL;
    }
    for (index = 0U; index < length; ++index) name[index] = name[start + index];
    name[length] = 0;

    /* Every path component must be a real name: an empty one means a doubled
     * separator, and "." or ".." would escape the extraction directory. */
    part = 0U;
    for (index = 0U; index <= length; ++index) {
        if (index == length || name[index] == '/') {
            size_t component = index - part;

            if (component == 0U) {
                xx_str_free(name);
                return NULL;
            }
            if (component == 1U && name[part] == '.') {
                xx_str_free(name);
                return NULL;
            }
            if (component == 2U && name[part] == '.' && name[part + 1] == '.') {
                xx_str_free(name);
                return NULL;
            }
            part = index + 1U;
        }
    }
    if (!xx_spis_path_safe(name)) {
        xx_str_free(name);
        return NULL;
    }
    return name;
}

/* A type-0 archive carries no member name at all, so the extension is sniffed
 * from the first decoded bytes the way the reference does. Nothing depends on
 * getting this right: an unrecognised payload is simply ".bin". */
static const char *xx_spis_payload_ext(const uint8_t *prefix, size_t size)
{
    if (size >= 2U && prefix[0] == 'B' && prefix[1] == 'M') return "bmp";
    if (size >= 2U && prefix[0] == 'M' && prefix[1] == 'Z') return "exe";
    if (size >= 4U && xx_rt_memcmp(prefix, "PK\x03\x04", 4) == 0) return "zip";
    if (size >= 6U && (xx_rt_memcmp(prefix, "GIF87a", 6) == 0 || xx_rt_memcmp(prefix, "GIF89a", 6) == 0)) {
        return "gif";
    }
    if (size >= 8U && xx_rt_memcmp(prefix, "\x89PNG\x0d\x0a\x1a\x0a", 8) == 0) {
        return "png";
    }
    if (size >= 12U && xx_rt_memcmp(prefix, "RIFF", 4) == 0 && xx_rt_memcmp(prefix + 8, "WAVE", 4) == 0) {
        return "wav";
    }
    return "bin";
}

/* The single-payload layout: the whole file behind the 21-byte header is one
 * member whose method and size come from that header. */
static bool xx_spis_parse_single(Abstractformat *self, int64_t span, uint32_t method, uint32_t total_raw, uint32_t checksum, xx_spis_stream *stream)
{
    uint8_t packed[XX_SPIS_SNIFF_PACKED];
    uint8_t prefix[XX_SPIS_SNIFF_SIZE];
    uint8_t name_buffer[32];
    const char *extension;
    size_t prefix_size = 0U;
    size_t sniff_packed;
    size_t index;
    int64_t packed_size;
    xx_spis_member member;

    (void)checksum;
    packed_size = span - XX_SPIS_HEADER_SIZE;
    /* A type-0 archive with no payload at all is not a format this reader
     * recognises - it is a bare header, which any file may happen to start
     * with. */
    if (packed_size <= 0) return false;
    if (total_raw == 0U || (int64_t)total_raw > XX_SPIS_MAX_MEMBER_SIZE) {
        return false;
    }
    /* The one place a type-0 header states both sizes for the same bytes. */
    if (method == XX_SPIS_METHOD_NON && packed_size != (int64_t)total_raw) {
        return false;
    }

    sniff_packed = (size_t)((packed_size < (int64_t)XX_SPIS_SNIFF_PACKED) ? packed_size : (int64_t)XX_SPIS_SNIFF_PACKED);
    if (!xx_spis_read_at(self, self->base_address + XX_SPIS_HEADER_SIZE, packed, sniff_packed)) {
        return false;
    }
    if (method == XX_SPIS_METHOD_NON) {
        prefix_size = (sniff_packed < (size_t)XX_SPIS_SNIFF_SIZE) ? sniff_packed : (size_t)XX_SPIS_SNIFF_SIZE;
        for (index = 0U; index < prefix_size; ++index) prefix[index] = packed[index];
    } else if (method == XX_SPIS_METHOD_RLE) {
        /* Partial expansion: the sniff window almost never ends on a token
         * boundary, so a truncated tail here is expected, not an error. */
        if (!xx_spis_rle_decode(packed, sniff_packed, prefix, (size_t)XX_SPIS_SNIFF_SIZE, &prefix_size, true)) {
            prefix_size = 0U;
        }
    }
    extension = xx_spis_payload_ext(prefix, prefix_size);

    name_buffer[0] = 'p';
    name_buffer[1] = 'a';
    name_buffer[2] = 'y';
    name_buffer[3] = 'l';
    name_buffer[4] = 'o';
    name_buffer[5] = 'a';
    name_buffer[6] = 'd';
    name_buffer[7] = '.';
    for (index = 0U; index < 3U && extension[index]; ++index) {
        name_buffer[8U + index] = (uint8_t)extension[index];
    }
    name_buffer[8U + index] = 0U;

    xx_mem_zero(&member, sizeof(member));
    member.name = xx_str_dup((const char *)name_buffer);
    if (!member.name) return false;
    member.header_offset = self->base_address;
    member.header_size = XX_SPIS_HEADER_SIZE;
    member.data_offset = self->base_address + XX_SPIS_HEADER_SIZE;
    member.compressed_size = packed_size;
    member.uncompressed_size = (int64_t)total_raw;
    member.method = method;
    member.is_folder = false;
    if (!xx_spis_add(stream, &member)) {
        xx_str_free(member.name);
        return false;
    }
    return true;
}

static xx_spis_stream *xx_spis_parse(Abstractformat *self, xx_pd_struct *pd)
{
    xx_spis_stream *stream = NULL;
    uint8_t header[XX_SPIS_RECORD_HEADER_SIZE];
    uint8_t *name_bytes = NULL;
    int64_t total;
    int64_t span;
    int64_t offset;
    uint32_t method;
    uint32_t total_raw;
    uint32_t checksum;
    uint32_t flags;
    uint8_t archive_type;
    uint64_t segment_sum = 0U;
    uint64_t segment_total;
    int64_t inner_headers = 0;

    if (!self || !self->device || self->base_address < 0) return NULL;
    total = xx_io_total_size(self->device);
    if (total < self->base_address) return NULL;
    span = total - self->base_address;
    if (span < XX_SPIS_HEADER_SIZE) return NULL;
    if (!xx_spis_read_at(self, self->base_address, header, (size_t)XX_SPIS_HEADER_SIZE)) {
        return NULL;
    }
    /* The five-byte magic plus a known method tag plus a type of 0 or 1 plus
     * a flags word of 0..2 is the whole of this format's identity. TCompress
     * lets an application replace the ID, so only the default form is
     * recognised - a looser magic here would claim files at random. */
    if (xx_rt_memcmp(header, "SPIS\x1a", 5) != 0) return NULL;
    method = xx_spis_tag_method(header + 5);
    total_raw = xx_data_get_u32(header + 8, 4, 0, false);
    archive_type = header[12];
    checksum = xx_data_get_u32(header + 13, 4, 0, false);
    flags = xx_data_get_u32(header + 17, 4, 0, false);
    /* The word at +17 is a FLAGS field, not a reserved zero. */
    if (method == XX_SPIS_METHOD_INVALID || archive_type > 1U || flags > XX_SPIS_FLAG_MAX || total_raw == 0U || (int64_t)total_raw > XX_SPIS_MAX_MEMBER_SIZE) {
        return NULL;
    }

    stream = (xx_spis_stream *)xx_mem_alloc(sizeof(*stream));
    if (!stream) return NULL;
    xx_mem_zero(stream, sizeof(*stream));
    stream->key = XX_SPIS_FLAG_KEY;

    if (archive_type == 0U) {
        if (!xx_spis_parse_single(self, span, method, total_raw, checksum, stream)) {
            goto fail;
        }
        stream->archive_size = span;
        return stream;
    }

    segment_total = (uint64_t)total_raw;
    offset = XX_SPIS_HEADER_SIZE;
    while (offset < span) {
        uint16_t name_size;
        uint32_t raw_size;
        uint32_t packed_size;
        uint32_t record_flags;
        uint32_t record_method;
        int64_t available;
        xx_spis_member member;

        if (pd && xx_pd_is_stopped(pd)) goto fail;
        if (stream->count >= (size_t)XX_SPIS_MAX_MEMBERS) goto fail;

        if (span - offset >= XX_SPIS_HEADER_SIZE) {
            if (!xx_spis_read_at(self, self->base_address + offset, header, (size_t)XX_SPIS_HEADER_SIZE)) {
                goto fail;
            }
            if (xx_rt_memcmp(header, "SPIS\x1a", 5) == 0) {
                uint32_t inner_method = xx_spis_tag_method(header + 5);
                uint32_t inner_total = xx_data_get_u32(header + 8, 4, 0, false);
                uint32_t inner_flags = xx_data_get_u32(header + 17, 4, 0, false);

                if (inner_headers >= XX_SPIS_MAX_MEMBERS) goto fail;
                /* A segment holding only empty members declares a total of
                 * zero, so zero is legal here even though the outermost
                 * header's total may not be zero. */
                if (inner_method == XX_SPIS_METHOD_INVALID || header[12] != 1U || inner_flags > XX_SPIS_FLAG_MAX || (int64_t)inner_total > XX_SPIS_MAX_MEMBER_SIZE) {
                    goto fail;
                }
                /* The segment that just ended must account for exactly the
                 * uncompressed bytes its own header declared. This sum is the
                 * format's only end-to-end structural check, and loosening it
                 * would let a chain of plausible-looking records through. */
                if (segment_sum != segment_total) goto fail;
                segment_sum = 0U;
                segment_total = (uint64_t)inner_total;
                ++inner_headers;
                offset += XX_SPIS_HEADER_SIZE;
                continue;
            }
        }

        if (span - offset < XX_SPIS_RECORD_HEADER_SIZE) goto partial;
        if (!xx_spis_read_at(self, self->base_address + offset, header, (size_t)XX_SPIS_RECORD_HEADER_SIZE)) {
            goto fail;
        }
        name_size = xx_data_get_u16(header, 2, 0, false);
        raw_size = xx_data_get_u32(header + 8, 4, 0, false);
        packed_size = xx_data_get_u32(header + 12, 4, 0, false);
        record_method = (uint32_t)header[16];
        record_flags = xx_data_get_u32(header + 21, 4, 0, false);

        /* A zero-length member is real: GP-Install setups ship placeholder
         * data files with no bytes at all. Both sizes are then zero - either
         * one alone is a malformed record and is still refused. */
        if (name_size == 0U || (int64_t)name_size > XX_SPIS_MAX_NAME || record_method >= XX_SPIS_METHOD_INVALID || record_flags > XX_SPIS_FLAG_MAX ||
            (int64_t)raw_size > XX_SPIS_MAX_MEMBER_SIZE) {
            goto fail;
        }
        if (!((raw_size == 0U && packed_size == 0U) || (raw_size != 0U && packed_size != 0U))) {
            goto fail;
        }
        /* The one place a record states both sizes for the same bytes. */
        if (record_method == XX_SPIS_METHOD_NON && packed_size != raw_size) {
            goto fail;
        }
        if (!xx_spis_range_within(span, offset + XX_SPIS_RECORD_HEADER_SIZE, (int64_t)name_size)) {
            goto partial;
        }
        available = span - offset - XX_SPIS_RECORD_HEADER_SIZE - (int64_t)name_size;
        /* The reference salvages a final member cut short by EOF, but every
         * member is authenticated by a sum over its DECOMPRESSED bytes, so
         * there is nothing to check a prefix against: an extent past EOF is a
         * rejection here. */
        if ((int64_t)packed_size > available) goto partial;

        name_bytes = (uint8_t *)xx_mem_alloc((size_t)name_size);
        if (!name_bytes) goto fail;
        if (!xx_spis_read_at(self, self->base_address + offset + XX_SPIS_RECORD_HEADER_SIZE, name_bytes, (size_t)name_size)) {
            goto fail;
        }

        xx_mem_zero(&member, sizeof(member));
        member.name = xx_spis_make_name(name_bytes, (size_t)name_size);
        xx_mem_free(name_bytes);
        name_bytes = NULL;
        if (!member.name) goto fail;

        member.header_offset = self->base_address + offset;
        member.header_size = XX_SPIS_RECORD_HEADER_SIZE + (int64_t)name_size;
        member.data_offset = member.header_offset + member.header_size;
        member.compressed_size = (int64_t)packed_size;
        member.uncompressed_size = (int64_t)raw_size;
        member.method = record_method;
        /* Already packed date-high / time-low by the container, so it is
         * stored verbatim rather than re-assembled. */
        member.timestamp = (uint64_t)xx_data_get_u32(header + 2, 4, 0, false);
        /* The format is flat: directories are implied by the names alone. */
        member.is_folder = false;
        if (!xx_spis_add(stream, &member)) {
            xx_str_free(member.name);
            goto fail;
        }

        segment_sum += (uint64_t)raw_size;
        if (segment_sum > segment_total) goto fail;
        offset = (member.data_offset - self->base_address) + member.compressed_size;
    }

    /* The chain has to end exactly at EOF, hold at least one member, and
     * close the last segment's declared total. */
    if (offset != span || stream->count == 0U || segment_sum != segment_total) {
        goto fail;
    }
    stream->archive_size = span;
    if (!xx_spis_unique_names(stream, pd)) goto fail;
    return stream;

partial:
    /* No bytes from the short member are published. Earlier records still
     * undergo their complete decode and byte-sum checks at extraction. */
    if (stream->count != 0U && !(pd && xx_pd_is_stopped(pd))) {
        stream->truncated_tail = true;
        stream->archive_size = offset;
        if (!xx_spis_unique_names(stream, pd)) goto fail;
        return stream;
    }
fail:
    xx_mem_free(name_bytes);
    xx_spis_stream_free(stream);
    return NULL;
}

/* The grammar's own ceiling on any single member, taken from the reference. */
/* Separate from the grammar bound above: this one guards the two allocations
 * decode makes from a container-stated, attacker-controlled length. */

/* "CUS" is the format's escape hatch for an application-supplied codec. It is
 * a defined method with no defined bitstream, so it is refused rather than
 * guessed at. */

/* The flags word accepts only 0, 1 and 2. */
/* Literal in the reference expander. Flags 1 and 2 bias the stored checksum
 * by this constant, and under flag 2 its four little-endian bytes are ALSO
 * the repeating XOR mask over each non-stored payload, cycling from that
 * member's data offset. Stored members are never masked. */

/* The escape byte of the format's RLE. */

/*
 * The SPIS RLE. This is not a general-purpose codec with a library entry
 * point of its own: it is a dozen lines of escape-byte run expansion that
 * exist only inside this container, so it lives here rather than in
 * xxfclib/algo.
 *
 * 0x94 escapes the next byte: n >= 2 repeats the last emitted byte n - 1 more
 * times, n == 0 emits a literal 0x94, and n == 1 emits nothing at all. The
 * original expander assigns "last = b" after EVERY token, so a repeat token
 * leaves 0x94 as the next repeatable byte - a run longer than 255 has to
 * restart with a fresh literal. Reproducing that quirk is what keeps this
 * byte-for-byte with the producer.
 *
 * With partial = true the expansion stops once out_size bytes exist and a
 * truncated tail is not an error; that mode only ever feeds the type-0
 * extension sniff, never an extraction.
 */
static bool xx_spis_rle_decode(const uint8_t *input, size_t input_size, uint8_t *output, size_t output_size, size_t *written, bool partial)
{
    size_t index;
    size_t produced = 0U;
    bool escape = false;
    uint8_t last = 0U;

    if (written) *written = 0U;
    if (!input || (!output && output_size != 0U)) return false;
    for (index = 0U; index < input_size; ++index) {
        uint8_t value = input[index];

        if (!escape) {
            if (value == (uint8_t)XX_SPIS_RLE_ESCAPE) {
                escape = true;
                continue;
            }
            if (produced >= output_size) {
                if (partial) break;
                /* More output than the container promised: the stream and the
                 * declared size disagree, which is a refusal, never a clamp. */
                return false;
            }
            output[produced++] = value;
            last = value;
            continue;
        }
        escape = false;
        if (value >= 2U) {
            size_t repeat = (size_t)value - 1U;
            while (repeat > 0U) {
                if (produced >= output_size) {
                    if (partial) break;
                    return false;
                }
                output[produced++] = last;
                --repeat;
            }
            if (partial && produced >= output_size) break;
        } else if (value == 0U) {
            if (produced >= output_size) {
                if (partial) break;
                return false;
            }
            output[produced++] = (uint8_t)XX_SPIS_RLE_ESCAPE;
        }
        /* value == 1 emits nothing, and every token - repeat included - leaves
         * the escape byte as the next repeatable value. */
        last = (uint8_t)XX_SPIS_RLE_ESCAPE;
    }
    if (!partial) {
        /* A stream ending mid-escape is truncated, and a short expansion means
         * the member is not the length the container claims. */
        if (escape || produced != output_size) return false;
    }
    if (written) *written = produced;
    return true;
}

/*
 * The reference's four-case checksum rule. Honouring only the plain equality
 * drops members from archives that otherwise extract cleanly: a stored member
 * whose stored value is zero is not verified at all, and the two obfuscation
 * flags bias the sum by the key.
 */
static bool xx_spis_checksum_matches(uint32_t method, uint32_t flags, uint32_t stored, uint32_t sum, uint32_t key)
{
    if (method == XX_SPIS_METHOD_NON && stored == 0U) return true;
    if (sum == stored) return true;
    if (flags == 0U) return false;
    if (method == XX_SPIS_METHOD_NON) sum = 0U;
    return (uint32_t)(sum + key) == stored;
}

/*
 * The member struct carries no room for the flags and the checksum, so decode
 * recovers them by re-reading the header it was told about. Which layout that
 * is follows from the magic: "SPIS\x1a" means the single-payload archive
 * header (checksum at +13, flags at +17), anything else is a record header
 * (checksum at +17, flags at +21).
 */
static bool xx_spis_member_guard(Abstractformat *self, const xx_spis_member *member, uint32_t *flags, uint32_t *checksum)
{
    uint8_t header[XX_SPIS_RECORD_HEADER_SIZE];

    if (!self || !member || !flags || !checksum) return false;
    if (member->header_size < XX_SPIS_HEADER_SIZE) return false;
    if (!xx_spis_read_at(self, member->header_offset, header, (size_t)XX_SPIS_HEADER_SIZE)) {
        return false;
    }
    if (xx_rt_memcmp(header, "SPIS\x1a", 5) == 0) {
        *checksum = xx_data_get_u32(header + 13, 4, 0, false);
        *flags = xx_data_get_u32(header + 17, 4, 0, false);
        return true;
    }
    if (member->header_size < XX_SPIS_RECORD_HEADER_SIZE) return false;
    if (!xx_spis_read_at(self, member->header_offset, header, (size_t)XX_SPIS_RECORD_HEADER_SIZE)) {
        return false;
    }
    *checksum = xx_data_get_u32(header + 17, 4, 0, false);
    *flags = xx_data_get_u32(header + 21, 4, 0, false);
    return true;
}

typedef struct xx_spis_key_probe_s {
    uint8_t *packed;
    uint8_t *unmasked;
    uint8_t *plain;
    size_t packed_size;
    size_t plain_size;
    uint32_t checksum;
} xx_spis_key_probe;

static void xx_spis_key_probe_free(xx_spis_key_probe *probe)
{
    if (!probe) return;
    xx_mem_free(probe->packed);
    xx_mem_free(probe->unmasked);
    xx_mem_free(probe->plain);
    xx_mem_zero(probe, sizeof(*probe));
}

static bool xx_spis_key_probe_load(Abstractformat *self, const xx_spis_member *member, xx_spis_key_probe *probe)
{
    uint32_t flags;
    if (!self || !member || !probe || !xx_spis_member_guard(self, member, &flags, &probe->checksum) || flags != XX_SPIS_FLAG_OBFUSCATED) return false;
    probe->packed_size = (size_t)member->compressed_size;
    probe->plain_size = (size_t)member->uncompressed_size;
    probe->packed = (uint8_t *)xx_mem_alloc(probe->packed_size);
    probe->unmasked = (uint8_t *)xx_mem_alloc(probe->packed_size);
    probe->plain = (uint8_t *)xx_mem_alloc(probe->plain_size);
    return probe->packed && probe->unmasked && probe->plain && xx_spis_read_at(self, member->data_offset, probe->packed, probe->packed_size);
}

static bool xx_spis_key_probe_matches(xx_spis_key_probe *probe, uint32_t key)
{
    size_t index;
    size_t written = 0U;
    uint32_t sum = 0U;
    if (!probe || !probe->packed || !probe->unmasked || !probe->plain) return false;
    for (index = 0U; index < probe->packed_size; ++index) {
        probe->unmasked[index] = (uint8_t)(probe->packed[index] ^ (uint8_t)((key >> (8U * (index & 3U))) & 0xffU));
    }
    if (!xx_lzh1_decode_memory(probe->unmasked, probe->packed_size, probe->plain, probe->plain_size, &written) || written != probe->plain_size) return false;
    for (index = 0U; index < written; ++index) sum += probe->plain[index];
    return (uint32_t)(sum + key) == probe->checksum;
}

/* ----------------------------------------------- fast flag-2 key recovery -- */

/* A flag-2 archive masks every compressed payload with a 4-byte key the format
 * does not store; checksum = sum(decoded bytes) + key. The bounded recoveries
 * above try every key of the checksum domain with a full decode, which only
 * suits tiny members. The paths below find the key of a member of any size:
 *
 *  - LH5: the first block header is known structure. Bits 16.. hold the
 *    code-length table of the "T" alphabet (5-bit count, 3-bit lengths with
 *    unary extension, a 2-bit skip after the third), and a real encoder always
 *    writes a complete prefix code there. Key bytes are tried in the order
 *    the bit stream needs them (2, 3, 0, 1) and a branch is dropped as soon as
 *    the table overflows; the few keys with a complete T table are checked
 *    against the complete C and P tables, and the survivors by a full decode
 *    and the checksum. Keys run from stored downwards, i.e. by ascending
 *    byte sum, over at most min(255 * raw, XX_SPIS_FAST_MAX_DOMAIN) values.
 *  - LZH (LH1): the adaptive Huffman model starts from a fixed tree, so a
 *    known file signature gives the first 32+ stream bits and with them the
 *    key; it is accepted only after the full decode and checksum.
 *  - a stored flag-2 member carries the key itself in its checksum field; it
 *    is accepted only when it authenticates a compressed member.
 *
 * Nothing here weakens extraction: the recovered key only replaces the
 * historical default, and every member still has to pass xx_spis_decode's
 * checksum. */
#define XX_SPIS_FAST_MIN_PACKED 16U
#define XX_SPIS_FAST_MAX_PACKED ((int64_t)64 * 1024 * 1024)
#define XX_SPIS_FAST_MAX_DOMAIN 0x7fffffffU
#define XX_SPIS_FAST_SCAN_MEMBERS 4096U
#define XX_SPIS_FAST_LZH_PROBES 8U
#define XX_SPIS_FAST_LEAKS 4U
#define XX_SPIS_FAST_VERIFY_MAX 4096U
#define XX_SPIS_PT_WORDS 6U /* 48 bytes: 16 + 5 + 2 + 19 * 16 bits always fit */
#define XX_SPIS_PT_END (XX_SPIS_PT_WORDS * 64U - 64U)
#define XX_SPIS_LH5_NC 510U
#define XX_SPIS_LH5_NT 19U
#define XX_SPIS_LH5_NP 14U

typedef struct xx_spis_fast_probe_s {
    uint8_t *packed;
    uint8_t *unmasked;
    uint8_t *plain;
    size_t packed_size;
    size_t plain_size;
    uint32_t stored;
    uint32_t method;
} xx_spis_fast_probe;

static void xx_spis_fast_probe_free(xx_spis_fast_probe *probe)
{
    xx_mem_free(probe->packed);
    xx_mem_free(probe->unmasked);
    xx_mem_free(probe->plain);
    xx_mem_zero(probe, sizeof(*probe));
}

static bool xx_spis_fast_member_ok(const xx_spis_member *member)
{
    return !member->is_folder && member->uncompressed_size > 0 && member->uncompressed_size <= XX_SPIS_MAX_DECODED && member->compressed_size > 0 &&
           member->compressed_size <= XX_SPIS_FAST_MAX_PACKED;
}

static bool xx_spis_fast_probe_load(Abstractformat *self, const xx_spis_member *member, xx_spis_fast_probe *probe)
{
    uint32_t flags;
    xx_mem_zero(probe, sizeof(*probe));
    if (!xx_spis_fast_member_ok(member) || !xx_spis_member_guard(self, member, &flags, &probe->stored) || flags != XX_SPIS_FLAG_OBFUSCATED) return false;
    probe->method = member->method;
    probe->packed_size = (size_t)member->compressed_size;
    probe->plain_size = (size_t)member->uncompressed_size;
    probe->packed = (uint8_t *)xx_mem_alloc(probe->packed_size);
    probe->unmasked = (uint8_t *)xx_mem_alloc(probe->packed_size);
    probe->plain = (uint8_t *)xx_mem_alloc(probe->plain_size);
    if (!probe->packed || !probe->unmasked || !probe->plain || !xx_spis_read_at(self, member->data_offset, probe->packed, probe->packed_size)) {
        xx_spis_fast_probe_free(probe);
        return false;
    }
    return true;
}

/* Full authentication of one candidate: decode the whole member and require
 * the keyed checksum. The bare-sum acceptance of the ordinary path is not
 * used to authorise a recovered key. */
static bool xx_spis_fast_probe_matches(xx_spis_fast_probe *probe, uint32_t key)
{
    size_t index;
    size_t written = 0U;
    uint32_t sum = 0U;
    for (index = 0U; index < probe->packed_size; ++index) {
        probe->unmasked[index] = (uint8_t)(probe->packed[index] ^ (uint8_t)((key >> (8U * (index & 3U))) & 0xffU));
    }
    if (probe->method == XX_SPIS_METHOD_LH5) {
        if (!xx_lzh5_decode_memory(probe->unmasked, probe->packed_size, probe->plain, probe->plain_size, 5, &written)) return false;
    } else if (probe->method == XX_SPIS_METHOD_LZH) {
        if (!xx_lzh1_decode_memory(probe->unmasked, probe->packed_size, probe->plain, probe->plain_size, &written)) return false;
    } else if (probe->method == XX_SPIS_METHOD_RLE) {
        if (!xx_spis_rle_decode(probe->unmasked, probe->packed_size, probe->plain, probe->plain_size, &written, false)) return false;
    } else {
        return false;
    }
    if (written != probe->plain_size) return false;
    for (index = 0U; index < written; ++index) sum += probe->plain[index];
    return (uint32_t)(sum + key) == probe->stored;
}

/* --- LH5 first-block structure ------------------------------------------- */

typedef struct xx_spis_pt_state_s {
    unsigned pos;
    unsigned mode;
    unsigned n;
    unsigned i;
    unsigned c;
    uint32_t sum;
} xx_spis_pt_state;

enum { XX_SPIS_PT_COUNT = 0, XX_SPIS_PT_LEN = 1, XX_SPIS_PT_EXT = 2, XX_SPIS_PT_SKIP = 3 };

/* @words holds the first 48 masked payload bytes as big-endian 64-bit words
 * and @mask the key repeated over one word; callers keep pos + count inside
 * XX_SPIS_PT_END, so words[index + 1] always exists. */
static inline unsigned xx_spis_pt_bits(const uint64_t *words, uint64_t mask, unsigned pos, unsigned count)
{
    unsigned index = pos >> 6;
    unsigned shift = pos & 63U;
    uint64_t value = (words[index] ^ mask) << shift;
    if (shift + count > 64U) value |= (words[index + 1U] ^ mask) >> (64U - shift);
    return (unsigned)(value >> (64U - count));
}

/* Advance the T-table parse while every bit it needs lies below @limit.
 * Returns 1 = complete table (or the single-code form), 0 = impossible,
 * 2 = paused in front of @limit with the state saved. */
static int xx_spis_pt_run(xx_spis_pt_state *state, const uint64_t *words, uint64_t mask, unsigned limit)
{
    unsigned pos = state->pos, n = state->n, i = state->i, c = state->c, mode = state->mode;
    uint32_t sum = state->sum;
    for (;;) {
        if (mode == XX_SPIS_PT_COUNT) {
            if (pos + 5U > limit) break;
            n = xx_spis_pt_bits(words, mask, pos, 5U);
            pos += 5U;
            if (n > XX_SPIS_LH5_NT) return 0;
            if (n == 0U) return 1; /* single T code: the caller checks what follows */
            mode = XX_SPIS_PT_LEN;
        } else if (mode == XX_SPIS_PT_LEN) {
            if (i >= n) return sum == 65536U;
            if (pos + 3U > limit) break;
            c = xx_spis_pt_bits(words, mask, pos, 3U);
            pos += 3U;
            if (c == 7U) {
                mode = XX_SPIS_PT_EXT;
                continue;
            }
            goto commit;
        } else if (mode == XX_SPIS_PT_EXT) {
            if (pos + 1U > limit) break;
            if (xx_spis_pt_bits(words, mask, pos++, 1U)) {
                if (++c > 16U) return 0;
                continue;
            }
            mode = XX_SPIS_PT_LEN;
        commit:
            if (c) {
                sum += 65536U >> c;
                if (sum > 65536U) return 0;
            }
            if (++i == 3U) mode = XX_SPIS_PT_SKIP;
        } else {
            if (pos + 2U > limit) break;
            c = xx_spis_pt_bits(words, mask, pos, 2U);
            pos += 2U;
            if (i + c > XX_SPIS_LH5_NT) return 0;
            i += c;
            mode = XX_SPIS_PT_LEN;
        }
    }
    state->pos = pos;
    state->n = n;
    state->i = i;
    state->c = c;
    state->mode = mode;
    state->sum = sum;
    return 2;
}

typedef struct xx_spis_lh5_bits_s {
    const uint8_t *data;
    size_t size;
    size_t pos; /* in bits */
    uint32_t key;
} xx_spis_lh5_bits;

/* Bits past the end read as zero, as the decoder's final fill does; callers
 * reject a header that runs past the payload. */
static unsigned xx_spis_lh5_get(xx_spis_lh5_bits *bits, unsigned count)
{
    unsigned value = 0U;
    while (count--) {
        size_t at = bits->pos >> 3;
        unsigned byte = at < bits->size ? (unsigned)(bits->data[at] ^ (uint8_t)(bits->key >> (8U * (at & 3U)))) : 0U;
        value = (value << 1) | ((byte >> (7U - (unsigned)(bits->pos & 7U))) & 1U);
        ++bits->pos;
    }
    return value;
}

/* One T/P style length table. 0 = reject, 1 = complete code in @lengths,
 * 2 = single-code form with the code in @single. */
static int xx_spis_lh5_small_table(xx_spis_lh5_bits *bits, unsigned capacity, unsigned count_bits, unsigned special, uint8_t *lengths, unsigned *single)
{
    unsigned n = xx_spis_lh5_get(bits, count_bits), i = 0U;
    uint32_t sum = 0U;
    xx_mem_zero(lengths, capacity);
    if (n == 0U) {
        *single = xx_spis_lh5_get(bits, count_bits);
        return 2;
    }
    if (n > capacity) return 0;
    while (i < n) {
        unsigned c = xx_spis_lh5_get(bits, 3U);
        if (c == 7U) {
            while (xx_spis_lh5_get(bits, 1U)) {
                if (++c > 16U) return 0;
            }
        }
        if (c) {
            sum += 65536U >> c;
            if (sum > 65536U) return 0;
        }
        lengths[i++] = (uint8_t)c;
        if (i == special) {
            unsigned skip = xx_spis_lh5_get(bits, 2U);
            if (i + skip > capacity) return 0;
            i += skip;
        }
    }
    return sum == 65536U ? 1 : 0;
}

/* The whole first block header under @key: block size, T table, C table and
 * P table must all be well formed and complete. No decode tables are built;
 * the T code is walked canonically, bit by bit. */
static bool xx_spis_lh5_header_ok(const uint8_t *data, size_t size, uint32_t key)
{
    xx_spis_lh5_bits bits;
    uint8_t t_lengths[XX_SPIS_LH5_NT], p_lengths[XX_SPIS_LH5_NP], sorted[XX_SPIS_LH5_NT];
    uint16_t count[17], first[17], offset[17], next[17];
    unsigned single = 0U, nc, i = 0U, length;
    uint32_t sum = 0U;
    int t_kind;
    bits.data = data;
    bits.size = size;
    bits.pos = 0U;
    bits.key = key;
    if (xx_spis_lh5_get(&bits, 16U) == 0U) return false;
    t_kind = xx_spis_lh5_small_table(&bits, XX_SPIS_LH5_NT, 5U, 3U, t_lengths, &single);
    if (t_kind == 0) return false;
    nc = xx_spis_lh5_get(&bits, 9U);
    if (nc == 0U) {
        (void)xx_spis_lh5_get(&bits, 9U);
    } else if (t_kind == 2) {
        /* One T code: every C length is single-2, which is a complete code
         * only for exactly 2^length symbols. */
        if (single < 3U || single > 10U || nc != (1U << (single - 2U))) return false;
    } else {
        unsigned code = 0U, at = 0U;
        if (nc > XX_SPIS_LH5_NC) return false;
        xx_mem_zero(count, sizeof(count));
        for (i = 0U; i < XX_SPIS_LH5_NT; ++i) ++count[t_lengths[i]];
        count[0] = 0U;
        for (length = 1U; length <= 16U; ++length) {
            first[length] = (uint16_t)code;
            offset[length] = next[length] = (uint16_t)at;
            code = (code + count[length]) << 1;
            at += count[length];
        }
        for (i = 0U; i < XX_SPIS_LH5_NT; ++i) {
            if (t_lengths[i]) sorted[next[t_lengths[i]]++] = (uint8_t)i;
        }
        i = 0U;
        while (i < nc) {
            unsigned symbol = XX_SPIS_LH5_NT;
            code = 0U;
            for (length = 1U; length <= 16U; ++length) {
                code = (code << 1) | xx_spis_lh5_get(&bits, 1U);
                if (code - first[length] < count[length]) {
                    symbol = sorted[offset[length] + code - first[length]];
                    break;
                }
            }
            if (symbol >= XX_SPIS_LH5_NT) return false;
            if (symbol <= 2U) {
                unsigned run = symbol == 0U ? 1U : symbol == 1U ? xx_spis_lh5_get(&bits, 4U) + 3U : xx_spis_lh5_get(&bits, 9U) + 20U;
                if (i + run > XX_SPIS_LH5_NC) return false;
                i += run;
            } else {
                sum += 65536U >> (symbol - 2U);
                if (sum > 65536U) return false;
                ++i;
            }
            if ((bits.pos >> 3) > size) return false;
        }
        if (sum != 65536U) return false;
    }
    if (xx_spis_lh5_small_table(&bits, XX_SPIS_LH5_NP, 4U, XX_SPIS_LH5_NP + 1U, p_lengths, &single) == 0) return false;
    return (bits.pos >> 3) <= size;
}

/* 1 = key found, 0 = no key in the domain, -1 = cancelled. */
static int xx_spis_lh5_key_search(xx_spis_fast_probe *probe, xx_pd_struct *pd, uint32_t *key)
{
    uint8_t head[XX_SPIS_PT_WORDS * 8U];
    uint64_t words[XX_SPIS_PT_WORDS];
    uint64_t domain64 = (uint64_t)probe->plain_size * 255U;
    uint32_t domain = domain64 > XX_SPIS_FAST_MAX_DOMAIN ? XX_SPIS_FAST_MAX_DOMAIN : (uint32_t)domain64;
    uint32_t stored = probe->stored, hi_last = stored >> 16, hi_count, step;
    unsigned block_max = 65535U, verified = 0U;
    size_t index;
    if (probe->method != XX_SPIS_METHOD_LH5 || probe->packed_size < XX_SPIS_FAST_MIN_PACKED) return 0;
    /* The first block holds at least one code and at most one per decoded
     * byte; every code of a real (non single-code) block costs a bit. */
    if (probe->plain_size < block_max) block_max = (unsigned)probe->plain_size;
    if (probe->packed_size < 8192U && probe->packed_size * 8U < block_max) block_max = (unsigned)(probe->packed_size * 8U);
    xx_mem_zero(head, sizeof(head));
    for (index = 0U; index < sizeof(head) && index < probe->packed_size; ++index) head[index] = probe->packed[index];
    for (index = 0U; index < XX_SPIS_PT_WORDS; ++index) {
        unsigned k;
        words[index] = 0U;
        for (k = 0U; k < 8U; ++k) words[index] = (words[index] << 8) | head[index * 8U + k];
    }
    hi_count = ((hi_last - ((stored - domain) >> 16)) & 0xffffU) + 1U;
    for (step = 0U; step < hi_count; ++step) {
        uint32_t hi = (hi_last - step) & 0xffffU;
        uint64_t mask2 = ((uint64_t)(hi & 255U) * UINT64_C(0x0000010000000100)) | ((uint64_t)(hi >> 8) * UINT64_C(0x0000000100000001));
        xx_spis_pt_state state2;
        unsigned m0, m1;
        int run2;
        if (pd && xx_pd_is_stopped(pd)) return -1;
        xx_mem_zero(&state2, sizeof(state2));
        state2.pos = 16U;
        state2.mode = XX_SPIS_PT_COUNT;
        run2 = xx_spis_pt_run(&state2, words, mask2, 32U);
        if (run2 == 0) continue;
        for (m0 = 0U; m0 < 256U; ++m0) {
            xx_spis_pt_state state0 = state2;
            uint64_t mask0 = mask2 | ((uint64_t)m0 * UINT64_C(0x0100000001000000));
            int run0 = run2;
            if ((((unsigned)head[0] ^ m0) << 8) > block_max) continue;
            if (run2 == 2) {
                run0 = xx_spis_pt_run(&state0, words, mask0, 40U);
                if (run0 == 0) continue;
            } else {
                unsigned single = xx_spis_pt_bits(words, mask0, 21U, 5U), nc = xx_spis_pt_bits(words, mask0, 26U, 9U);
                if (nc != 0U && (single < 3U || single > 10U || nc != (1U << (single - 2U)))) continue;
            }
            for (m1 = 0U; m1 < 256U; ++m1) {
                uint32_t candidate = (hi << 16) | (m1 << 8) | m0;
                unsigned block = (((unsigned)head[0] ^ m0) << 8) | ((unsigned)head[1] ^ m1);
                if ((uint32_t)(stored - candidate) > domain || block == 0U || block > block_max) continue;
                if (run0 == 2) {
                    xx_spis_pt_state state1 = state0;
                    if (xx_spis_pt_run(&state1, words, mask0 | ((uint64_t)m1 * UINT64_C(0x0001000000010000)), XX_SPIS_PT_END) != 1) continue;
                }
                if (!xx_spis_lh5_header_ok(probe->packed, probe->packed_size, candidate)) continue;
                /* A complete first header under a wrong key is already rare;
                 * the cap only bounds full decodes on crafted input. */
                if (++verified > XX_SPIS_FAST_VERIFY_MAX) return 0;
                if (xx_spis_fast_probe_matches(probe, candidate)) {
                    *key = candidate;
                    return 1;
                }
            }
        }
    }
    return 0;
}

/* --- LH1 known first bytes ------------------------------------------------ */

#define XX_SPIS_LH1_N_CHAR 314
#define XX_SPIS_LH1_T (XX_SPIS_LH1_N_CHAR * 2 - 1)
#define XX_SPIS_LH1_R (XX_SPIS_LH1_T - 1)
#define XX_SPIS_LH1_KNOWN_MAX 8U

typedef struct xx_spis_lh1_model_s {
    uint16_t freq[XX_SPIS_LH1_T + 1];
    int16_t parent[XX_SPIS_LH1_T + XX_SPIS_LH1_N_CHAR];
    int16_t child[XX_SPIS_LH1_T];
} xx_spis_lh1_model;

static void xx_spis_lh1_model_start(xx_spis_lh1_model *model)
{
    int i, j;
    for (i = 0; i < XX_SPIS_LH1_N_CHAR; ++i) {
        model->freq[i] = 1U;
        model->child[i] = (int16_t)(i + XX_SPIS_LH1_T);
        model->parent[i + XX_SPIS_LH1_T] = (int16_t)i;
    }
    i = 0;
    j = XX_SPIS_LH1_N_CHAR;
    while (j <= XX_SPIS_LH1_R) {
        model->freq[j] = (uint16_t)(model->freq[i] + model->freq[i + 1]);
        model->child[j] = (int16_t)i;
        model->parent[i] = model->parent[i + 1] = (int16_t)j;
        i += 2;
        ++j;
    }
    model->freq[XX_SPIS_LH1_T] = 0xffffU;
    model->parent[XX_SPIS_LH1_R] = 0;
}

/* The classic sibling-property update. Only a handful of symbols are ever
 * fed in, so frequencies stay far below the rebuild threshold. */
static void xx_spis_lh1_model_update(xx_spis_lh1_model *model, int symbol)
{
    int c = model->parent[symbol + XX_SPIS_LH1_T];
    do {
        unsigned k = ++model->freq[c];
        int l = c + 1;
        if (k > model->freq[l]) {
            int i, j;
            while (k > model->freq[++l]) {
            }
            --l;
            model->freq[c] = model->freq[l];
            model->freq[l] = (uint16_t)k;
            i = model->child[c];
            model->parent[i] = (int16_t)l;
            if (i < XX_SPIS_LH1_T) model->parent[i + 1] = (int16_t)l;
            j = model->child[l];
            model->child[l] = (int16_t)i;
            model->parent[j] = (int16_t)c;
            if (j < XX_SPIS_LH1_T) model->parent[j + 1] = (int16_t)c;
            model->child[c] = (int16_t)j;
            c = l;
        }
    } while ((c = model->parent[c]) != 0);
}

/* The stream bits of @size literal bytes at the very start of an LH1 stream,
 * MSB first into @bits (16 bytes). Returns the bit count, 0 if they do not fit. */
static unsigned xx_spis_lh1_known_bits(const uint8_t *known, size_t size, uint8_t *bits)
{
    xx_spis_lh1_model model;
    unsigned total = 0U;
    size_t index;
    xx_mem_zero(bits, 16U);
    xx_spis_lh1_model_start(&model);
    for (index = 0U; index < size; ++index) {
        unsigned code = 0U, length = 0U, bit;
        int k = model.parent[known[index] + XX_SPIS_LH1_T];
        do {
            code >>= 1;
            if (k & 1) code |= 0x80000000U;
            if (++length > 32U) return 0U;
        } while ((k = model.parent[k]) != XX_SPIS_LH1_R);
        if (total + length > 128U) return 0U;
        for (bit = 0U; bit < length; ++bit, ++total) {
            if ((code >> (31U - bit)) & 1U) bits[total >> 3] |= (uint8_t)(0x80U >> (total & 7U));
        }
        xx_spis_lh1_model_update(&model, known[index]);
    }
    return total;
}

static bool xx_spis_lh1_key_search(xx_spis_fast_probe *probe, uint32_t *key)
{
    /* Signatures of at least four literal bytes: four 8/9-bit codes cover the
     * 32 key bits. A file that starts with something else is not recovered. */
    static const struct {
        uint8_t size;
        uint8_t bytes[XX_SPIS_LH1_KNOWN_MAX];
    } known[] = {
        {6, {'G', 'I', 'F', '8', '9', 'a'}},
        {6, {'G', 'I', 'F', '8', '7', 'a'}},
        {4, {0xff, 0xd8, 0xff, 0xe0}},
        {4, {0xff, 0xd8, 0xff, 0xe1}},
        {4, {0xff, 0xd8, 0xff, 0xdb}},
        {4, {0xff, 0xd8, 0xff, 0xee}},
        {8, {0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a}},
        {4, {'M', 'Z', 0x90, 0x00}},
        {4, {'M', 'Z', 0x50, 0x00}},
        {4, {'P', 'K', 0x03, 0x04}},
        {5, {'<', 'h', 't', 'm', 'l'}},
        {5, {'<', 'H', 'T', 'M', 'L'}},
        {5, {'<', '!', 'D', 'O', 'C'}},
        {5, {'<', '!', 'd', 'o', 'c'}},
        {4, {'<', '!', '-', '-'}},
        {5, {'<', '?', 'x', 'm', 'l'}},
        {6, {'<', 'h', 'e', 'a', 'd', '>'}},
        {6, {'<', 'H', 'E', 'A', 'D', '>'}},
        {4, {'R', 'I', 'F', 'F'}},
        {5, {'%', 'P', 'D', 'F', '-'}},
        {5, {'{', '\\', 'r', 't', 'f'}},
        {8, {0xd0, 0xcf, 0x11, 0xe0, 0xa1, 0xb1, 0x1a, 0xe1}},
        {4, {0x00, 0x00, 0x01, 0x00}},
        {4, {0x00, 0x00, 0x02, 0x00}},
        {4, {'I', 'I', '*', 0x00}},
        {4, {'M', 'M', 0x00, '*'}},
        {4, {'M', 'T', 'h', 'd'}},
        {4, {'I', 'D', '3', 0x03}},
        {4, {'T', 'P', 'F', '0'}},
        {4, {0x3f, 0x5f, 0x03, 0x00}},
        {4, {'I', 'T', 'S', 'F'}},
        {5, {'S', 'P', 'I', 'S', 0x1a}},
    };
    size_t entry;
    if (probe->method != XX_SPIS_METHOD_LZH || probe->packed_size < XX_SPIS_FAST_MIN_PACKED) return false;
    for (entry = 0U; entry < sizeof(known) / sizeof(known[0]); ++entry) {
        uint8_t bits[16];
        unsigned total, bit;
        uint32_t candidate;
        bool same = true;
        if (known[entry].size > probe->plain_size) continue;
        total = xx_spis_lh1_known_bits(known[entry].bytes, known[entry].size, bits);
        if (total < 32U || (size_t)((total + 7U) / 8U) > probe->packed_size) continue;
        candidate = (uint32_t)(probe->packed[0] ^ bits[0]) | ((uint32_t)(probe->packed[1] ^ bits[1]) << 8) | ((uint32_t)(probe->packed[2] ^ bits[2]) << 16) |
                    ((uint32_t)(probe->packed[3] ^ bits[3]) << 24);
        for (bit = 32U; bit < total && same; ++bit) {
            unsigned at = bit >> 3;
            unsigned byte = (unsigned)(probe->packed[at] ^ (uint8_t)(candidate >> (8U * (at & 3U))));
            same = (((byte ^ bits[at]) >> (7U - (bit & 7U))) & 1U) == 0U;
        }
        if (same && xx_spis_fast_probe_matches(probe, candidate)) {
            *key = candidate;
            return true;
        }
    }
    return false;
}

/* Called once per archive, the first time a member is extracted and no
 * bounded recovery above produced a key. false only on cancellation. */
static bool xx_spis_fast_key(Abstractformat *self, xx_spis_stream *stream, xx_pd_struct *pd)
{
    size_t lh5 = SIZE_MAX, witness = SIZE_MAX, lzh[XX_SPIS_FAST_LZH_PROBES], lzh_count = 0U, leak_count = 0U, index, scan;
    uint32_t leaks[XX_SPIS_FAST_LEAKS], recovered = 0U;
    xx_spis_fast_probe probe;
    bool found = false, masked_stored = false;
    scan = stream->count < XX_SPIS_FAST_SCAN_MEMBERS ? stream->count : XX_SPIS_FAST_SCAN_MEMBERS;
    for (index = 0U; index < scan; ++index) {
        const xx_spis_member *member = &stream->items[index];
        uint32_t flags, checksum;
        if (pd && xx_pd_is_stopped(pd)) return false;
        if (!xx_spis_fast_member_ok(member) || !xx_spis_member_guard(self, member, &flags, &checksum) || flags != XX_SPIS_FLAG_OBFUSCATED) continue;
        if (member->method == XX_SPIS_METHOD_NON) {
            size_t k;
            masked_stored = true;
            for (k = 0U; k < leak_count && leaks[k] != checksum; ++k) {
            }
            if (checksum != 0U && k == leak_count && leak_count < XX_SPIS_FAST_LEAKS) leaks[leak_count++] = checksum;
            continue;
        }
        if (member->method != XX_SPIS_METHOD_LH5 && member->method != XX_SPIS_METHOD_LZH && member->method != XX_SPIS_METHOD_RLE) continue;
        if (witness == SIZE_MAX || member->uncompressed_size < stream->items[witness].uncompressed_size) witness = index;
        if (member->compressed_size < (int64_t)XX_SPIS_FAST_MIN_PACKED) continue;
        if (member->method == XX_SPIS_METHOD_LH5) {
            if (lh5 == SIZE_MAX || member->uncompressed_size < stream->items[lh5].uncompressed_size) lh5 = index;
        } else if (member->method == XX_SPIS_METHOD_LZH && lzh_count < XX_SPIS_FAST_LZH_PROBES) {
            lzh[lzh_count++] = index;
        }
    }
    if (witness == SIZE_MAX) {
        /* Only stored members are flagged: their bytes are not masked and the
         * checksum field is the key itself, so one agreed value is adopted. */
        if (masked_stored && leak_count == 1U) stream->key = leaks[0];
        return true;
    }
    if (lh5 != SIZE_MAX) witness = lh5;
    if (!xx_spis_fast_probe_load(self, &stream->items[witness], &probe)) return !(pd && xx_pd_is_stopped(pd));
    if (xx_spis_fast_probe_matches(&probe, stream->key)) {
        xx_spis_fast_probe_free(&probe);
        return true;
    }
    for (index = 0U; index < leak_count && !found; ++index) {
        if (xx_spis_fast_probe_matches(&probe, leaks[index])) {
            recovered = leaks[index];
            found = true;
        }
    }
    if (!found && lh5 != SIZE_MAX) {
        int outcome = xx_spis_lh5_key_search(&probe, pd, &recovered);
        if (outcome < 0) {
            xx_spis_fast_probe_free(&probe);
            return false;
        }
        found = outcome > 0;
    }
    xx_spis_fast_probe_free(&probe);
    for (index = 0U; index < lzh_count && !found; ++index) {
        if (pd && xx_pd_is_stopped(pd)) return false;
        if (!xx_spis_fast_probe_load(self, &stream->items[lzh[index]], &probe)) continue;
        found = xx_spis_lh1_key_search(&probe, &recovered);
        xx_spis_fast_probe_free(&probe);
    }
    if (found) stream->key = recovered;
    return !(pd && xx_pd_is_stopped(pd));
}

/* TCompress uses a caller-selected key for flag-2 archives.  The checksum is
 * the decoded byte sum plus that same key, so a small member bounds the key
 * search to at most 255 times its raw size.  Two independent LZH members must
 * both decode and satisfy their checksums before selecting a recovered key.
 * The conservative size caps bound work on untrusted archives. */
static bool xx_spis_prepare_key(Abstractformat *self, xx_spis_stream *stream, xx_pd_struct *pd)
{
    xx_spis_key_probe probes[2];
    size_t selected[2] = {SIZE_MAX, SIZE_MAX};
    size_t index;
    uint32_t delta;
    uint32_t bound;
    bool result = false;
    bool fallback = false;
    if (!self || !stream) return false;
    if (stream->key_ready) return true;
    for (index = 0U; index < stream->count; ++index) {
        const xx_spis_member *member = &stream->items[index];
        uint32_t flags;
        uint32_t checksum;
        if (member->method != XX_SPIS_METHOD_LZH || member->uncompressed_size <= 0 || member->uncompressed_size > XX_SPIS_KEY_PROBE_MAX_RAW ||
            member->compressed_size <= 0 || member->compressed_size > XX_SPIS_KEY_PROBE_MAX_PACKED)
            continue;
        if (!xx_spis_member_guard(self, member, &flags, &checksum)) return false;
        if (flags != XX_SPIS_FLAG_OBFUSCATED) continue;
        if (selected[0] == SIZE_MAX || member->uncompressed_size < stream->items[selected[0]].uncompressed_size) {
            selected[1] = selected[0];
            selected[0] = index;
        } else if (selected[1] == SIZE_MAX || member->uncompressed_size < stream->items[selected[1]].uncompressed_size) {
            selected[1] = index;
        }
    }
    if (selected[1] == SIZE_MAX) {
        /* No pair of tiny LZH members: use the structural recovery. */
        if (!xx_spis_fast_key(self, stream, pd)) return false;
        stream->key_ready = true;
        return true;
    }
    xx_mem_zero(probes, sizeof(probes));
    if (!xx_spis_key_probe_load(self, &stream->items[selected[0]], &probes[0]) || !xx_spis_key_probe_load(self, &stream->items[selected[1]], &probes[1])) goto done;
    if (xx_spis_key_probe_matches(&probes[0], stream->key) && xx_spis_key_probe_matches(&probes[1], stream->key)) {
        result = true;
        goto done;
    }
    bound = (uint32_t)(probes[0].plain_size * 255U);
    for (delta = 0U; delta <= bound; ++delta) {
        uint32_t candidate = probes[0].checksum - delta;
        if ((delta & 255U) == 0U && pd && xx_pd_is_stopped(pd)) goto done;
        if (candidate == stream->key) continue;
        if (xx_spis_key_probe_matches(&probes[0], candidate) && xx_spis_key_probe_matches(&probes[1], candidate)) {
            stream->key = candidate;
            result = true;
            break;
        }
    }
    /* No recovered key leaves the historical default available for a later
     * member. Its normal checksum gate still prevents bad bytes escaping.
     * The structural recovery gets its chance first. */
    if (!result) {
        result = true;
        fallback = true;
    }
done:
    xx_spis_key_probe_free(&probes[0]);
    xx_spis_key_probe_free(&probes[1]);
    if (result && fallback && !xx_spis_fast_key(self, stream, pd)) result = false;
    if (result) stream->key_ready = true;
    return result;
}

static bool xx_spis_decode(Abstractformat *self, const xx_spis_member *member, uint32_t key, uint8_t **out, size_t *out_size, xx_pd_struct *pd)
{
    uint8_t *input = NULL;
    uint8_t *output = NULL;
    size_t written = 0U;
    size_t index;
    uint32_t flags = 0U;
    uint32_t stored = 0U;
    uint32_t sum = 0U;

    *out = NULL;
    *out_size = 0U;
    if (!self || !member) return false;
    if (pd && xx_pd_is_stopped(pd)) return false;
    if (member->compressed_size < 0 || member->uncompressed_size < 0) {
        return false;
    }
    if (member->compressed_size > XX_SPIS_MAX_DECODED || member->uncompressed_size > XX_SPIS_MAX_DECODED) {
        return false;
    }
    /* "CUS" is defined by the format but has no bitstream this reader can
     * read; treating it as stored would publish garbage that looks like data. */
    if (member->method != XX_SPIS_METHOD_NON && member->method != XX_SPIS_METHOD_RLE && member->method != XX_SPIS_METHOD_LZH && member->method != XX_SPIS_METHOD_LH5) {
        return false;
    }

    if (member->uncompressed_size == 0) {
        /* A zero-length member is real, not malformed: GP-Install setups ship
         * placeholder data files carrying no bytes at all. There is nothing
         * for the codec to read and nothing for the byte sum to cover, so the
         * empty output is published without consulting the checksum. */
        if (member->compressed_size != 0) return false;
        output = (uint8_t *)xx_mem_alloc(1U);
        if (!output) return false;
        *out = output;
        *out_size = 0U;
        return true;
    }
    if (member->compressed_size == 0) return false;
    if (!xx_spis_member_guard(self, member, &flags, &stored)) return false;
    if (flags > XX_SPIS_FLAG_MAX) return false;

    input = (uint8_t *)xx_mem_alloc((size_t)member->compressed_size);
    if (!input) return false;
    if (!xx_spis_read_at(self, member->data_offset, input, (size_t)member->compressed_size)) {
        goto fail;
    }
    if (pd && xx_pd_is_stopped(pd)) goto fail;

    /* Under flag 2 the payload is XOR masked and the codec must never see it
     * that way. The mask cycles from the member's data offset, so index 0 here
     * is the first payload byte. Stored members are not masked. */
    if (flags == XX_SPIS_FLAG_OBFUSCATED && member->method != XX_SPIS_METHOD_NON) {
        for (index = 0U; index < (size_t)member->compressed_size; ++index) {
            input[index] = (uint8_t)(input[index] ^ (uint8_t)((key >> (8U * (index & 3U))) & 0xFFU));
        }
    }

    output = (uint8_t *)xx_mem_alloc((size_t)member->uncompressed_size);
    if (!output) goto fail;

    if (member->method == XX_SPIS_METHOD_NON) {
        if (member->compressed_size != member->uncompressed_size) goto fail;
        for (index = 0U; index < (size_t)member->uncompressed_size; ++index) {
            output[index] = input[index];
        }
        written = (size_t)member->uncompressed_size;
    } else if (member->method == XX_SPIS_METHOD_RLE) {
        if (!xx_spis_rle_decode(input, (size_t)member->compressed_size, output, (size_t)member->uncompressed_size, &written, false)) {
            goto fail;
        }
    } else if (member->method == XX_SPIS_METHOD_LZH) {
        if (!xx_lzh1_decode_memory(input, (size_t)member->compressed_size, output, (size_t)member->uncompressed_size, &written)) {
            goto fail;
        }
    } else {
        /* The 5 is the LHA method digit "LH5" names: it selects the 13-bit
         * window. 4, 6 or 7 would decode the same bytes into plausible
         * garbage instead of failing. */
        if (!xx_lzh5_decode_memory(input, (size_t)member->compressed_size, output, (size_t)member->uncompressed_size, 5, &written)) {
            goto fail;
        }
    }
    /* Exactly the container's length, or nothing: a short decode reported as
     * success is the one failure the caller cannot detect. */
    if (written != (size_t)member->uncompressed_size) goto fail;
    if (pd && xx_pd_is_stopped(pd)) goto fail;

    /* The format authenticates every member by a plain 32-bit sum of its
     * DECOMPRESSED bytes. This is the only check that a wrong codec, a wrong
     * LZH window or a wrong XOR mask cannot pass. */
    for (index = 0U; index < (size_t)member->uncompressed_size; ++index) {
        sum += (uint32_t)output[index];
    }
    if (!xx_spis_checksum_matches(member->method, flags, stored, sum, key)) {
        goto fail;
    }

    xx_mem_free(input);
    *out = output;
    *out_size = (size_t)member->uncompressed_size;
    return true;

fail:
    xx_mem_free(output);
    xx_mem_free(input);
    return false;
}

/* ---------------------------------------------------------- lifecycle --- */

void xx_spis_init(xx_spis *archive, xx_io_device *device, int64_t base_address)
XX_ARCHIVE_INIT_BODY(archive, device, base_address, XX_ENDIAN_LITTLE, XX_FILE_TYPE_SPIS,
    "application/x-spis", "spis", xx_spis, archive->format.destroy = xx_spis_vtable_destroy;)

xx_spis *xx_spis_create(xx_io_device *device, int64_t base_address)
XX_ARCHIVE_CREATE_EARLY_BODY(xx_spis, archive, xx_spis_init, device, base_address)

void xx_spis_destroy(xx_spis *archive)
XX_ARCHIVE_DESTROY_BODY(archive)

void xx_spis_free(xx_spis *archive)
XX_ARCHIVE_FREE_BODY(archive, xx_spis_destroy)

static void xx_spis_vtable_destroy(Abstractformat *self)
{
    xx_spis_destroy((xx_spis *)self);
}

/* -------------------------------------------------------------- format -- */

bool xx_spis_check_is_valid(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_VALID_BODY(xx_spis_stream, xx_spis_parse, xx_spis_stream_free)
}

bool xx_spis_handle_base_info(Abstractformat *self, xx_pd_struct *pd)
{
    xx_spis *archive = (xx_spis *)self;
    xx_spis_stream *stream;

    if (!self || (pd && xx_pd_is_stopped(pd))) return false;

    self->base_info_handled = true;
    stream = xx_spis_parse(self, pd);
    if (!stream) {
        self->is_valid = false;
        self->format_size = 0;
        return false;
    }
    self->is_valid = true;
    self->format_size = stream->archive_size;
    self->number_of_archive_records = stream->count;
    archive->number_of_records = stream->count;
    archive->is_complete = !stream->truncated_tail;
    xx_spis_stream_free(stream);
    return true;
}

int64_t xx_spis_get_format_size(Abstractformat *self, xx_pd_struct *pd)
{
    return xx_archive_size_cached(self, pd, 0, true);
}

uint64_t xx_spis_get_number_of_archive_records(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_COUNT_CACHED_BODY(self, pd, ((xx_spis *)self)->number_of_records, true)
}

/* ------------------------------------------------------------- records -- */

static bool xx_spis_set_record(xx_archive_record *record, const xx_spis_member *member)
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

/* A single tiny flag-2 LH5 member can bound the caller's numeric key through
 * checksum = sum(decoded bytes) + key. This is format-key recovery, not a
 * general password search. Ordinary/default and two-LZH paths remain separate.
 * The scan domain is <=65281 keys; charged byte work is <=32 MiB. */
#define XX_SPIS_SMALL_RAW 256U
#define XX_SPIS_SMALL_PACKED 4096U
#define XX_SPIS_SMALL_NAME 256U
#define XX_SPIS_SMALL_WORK (32U * 1024U * 1024U)
/* Includes conservative codec stack/workspace and resident iterator/name/
 * context overhead. Snapshot, unmasked input and output are charged separately. */
#define XX_SPIS_SMALL_FIXED_MEMORY 32768U

static bool xx_spis_small_name_safe(const char *name)
{
    const char *p = name;
    if (!xx_spis_path_safe(name)) return false;
    while (*p) {
        const char *end = p, *trim;
        while (*end && *end != '/') ++end;
        trim = end;
        while (trim > p && (trim[-1] == '.' || trim[-1] == ' ')) --trim;
        /* Win32 trims component endings; all-dot/space aliases must never
         * authorize this new extraction route. Legacy naming is unchanged. */
        if (trim == p) return false;
        p = *end ? end + 1 : end;
    }
    return true;
}

static bool xx_spis_small_limits(Abstractformat *self, xx_archive_record_state *state, const xx_spis_stream *stream)
{
    const xx_spis_member *m = &stream->items[0];
    uint64_t charge = XX_SPIS_SMALL_FIXED_MEMORY + (uint64_t)stream->archive_size + (uint64_t)m->compressed_size + (uint64_t)m->uncompressed_size;
    const xx_var *v;
    /* An operation may tighten, but never raise, a format-level budget. */
    v = xx_format_resolve_extra_parameter(self, NULL, XX_META_ID_OPT_MEMORY_LIMIT);
    if (v && charge > xx_var_get_u64(v)) return false;
    v = xx_format_find_option(&state->options, XX_META_ID_OPT_MEMORY_LIMIT);
    if (v && charge > xx_var_get_u64(v)) return false;
    v = xx_format_resolve_extra_parameter(self, NULL, XX_META_ID_OPT_MAX_MEMBER_SIZE);
    if (v && (uint64_t)m->uncompressed_size > xx_var_get_u64(v)) return false;
    v = xx_format_find_option(&state->options, XX_META_ID_OPT_MAX_MEMBER_SIZE);
    return !v || (uint64_t)m->uncompressed_size <= xx_var_get_u64(v);
}

static bool xx_spis_small_unchanged(Abstractformat *self, const xx_spis_small_context *context, xx_pd_struct *pd)
{
    uint8_t chunk[256];
    size_t at = 0U;
    int64_t total = xx_io_total_size(self->device);
    if (self->base_address != context->base || total < context->base || (uint64_t)(total - context->base) != context->size) return false;
    while (at < context->size) {
        size_t n = context->size - at;
        if (n > sizeof(chunk)) n = sizeof(chunk);
        if ((pd && xx_pd_is_stopped(pd)) || !xx_spis_read_at(self, context->base + (int64_t)at, chunk, n) || xx_rt_memcmp(chunk, context->snapshot + at, n) != 0)
            return false;
        at += n;
    }
    return !(pd && xx_pd_is_stopped(pd));
}

static bool xx_spis_small_shape(Abstractformat *self, const xx_spis_stream *stream, const uint8_t *header)
{
    const xx_spis_member *m = &stream->items[0];
    const uint8_t *h = header + XX_SPIS_HEADER_SIZE;
    return xx_rt_memcmp(header, "SPIS\x1aLH5", 8U) == 0 && header[12] == 1U && xx_data_get_u32(header + 8, 4, 0, false) == (uint32_t)m->uncompressed_size &&
           xx_data_get_u32(header + 17, 4, 0, false) == 2U && xx_data_get_u16(h, 2, 0, false) == (uint16_t)(m->header_size - XX_SPIS_RECORD_HEADER_SIZE) &&
           xx_data_get_u32(h + 2, 4, 0, false) == m->timestamp && xx_data_get_u32(h + 8, 4, 0, false) == (uint32_t)m->uncompressed_size &&
           xx_data_get_u32(h + 12, 4, 0, false) == (uint32_t)m->compressed_size && h[16] == XX_SPIS_METHOD_LH5 && xx_data_get_u32(h + 21, 4, 0, false) == 2U &&
           m->header_offset == self->base_address + XX_SPIS_HEADER_SIZE && m->data_offset == m->header_offset + m->header_size &&
           m->data_offset - self->base_address + m->compressed_size == stream->archive_size;
}

static bool xx_spis_small_candidate(const uint8_t *packed, size_t packed_size, uint8_t *input, uint8_t *plain, size_t raw_size, uint32_t stored, uint32_t key)
{
    size_t i, written = 0U;
    uint32_t sum = 0U;
    for (i = 0U; i < packed_size; ++i) input[i] = packed[i] ^ (uint8_t)(key >> (8U * (i & 3U)));
    if (!xx_lzh5_decode_exact_memory(input, packed_size, plain, raw_size, 5, &written) || written != raw_size) return false;
    for (i = 0U; i < raw_size; ++i) sum += plain[i];
    /* The ordinary checksum's alternative bare-sum acceptance is deliberately
     * not used to authorize a recovered key. */
    return (uint32_t)(sum + key) == stored;
}

static bool xx_spis_small_prepare(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    xx_spis_stream *stream = (xx_spis_stream *)state->internal_state;
    const xx_spis_member *m;
    xx_spis_small_context *context = NULL;
    uint8_t header[XX_SPIS_HEADER_SIZE + XX_SPIS_RECORD_HEADER_SIZE];
    uint8_t *input = NULL, *plain = NULL, *legacy = NULL;
    size_t legacy_size = 0U;
    uint32_t stored, bound, delta;
    xx_spis_key_selection selection = {0U, 0U};
    bool result = true;
    char *name = NULL;
    if (pd && xx_pd_is_stopped(pd)) return false;
    if (stream->count != 1U || stream->truncated_tail) return true;
    m = &stream->items[0];
    if (m->is_folder || m->method != XX_SPIS_METHOD_LH5 || m->uncompressed_size <= 0 || m->uncompressed_size > XX_SPIS_SMALL_RAW || m->compressed_size <= 0 ||
        m->compressed_size > XX_SPIS_SMALL_PACKED || m->header_size <= XX_SPIS_RECORD_HEADER_SIZE || m->header_size > XX_SPIS_RECORD_HEADER_SIZE + XX_SPIS_SMALL_NAME ||
        self->base_address < 0 || self->base_address > INT64_MAX - XX_SPIS_HEADER_SIZE ||
        stream->archive_size != XX_SPIS_HEADER_SIZE + m->header_size + m->compressed_size || xx_io_total_size(self->device) - self->base_address != stream->archive_size)
        return true;
    bound = (uint32_t)m->uncompressed_size * 255U;
    if ((uint64_t)(bound + 1U) * (uint64_t)(m->compressed_size + m->uncompressed_size) > XX_SPIS_SMALL_WORK || !xx_spis_small_limits(self, state, stream)) return true;
    if (!xx_spis_read_at(self, self->base_address, header, sizeof(header))) return false;
    if (!xx_spis_small_shape(self, stream, header)) return true;
    if (!xx_spis_small_name_safe(m->name)) return true;
    context = (xx_spis_small_context *)xx_mem_calloc(1U, sizeof(*context));
    if (!context) return false;
    context->base = self->base_address;
    context->size = (size_t)stream->archive_size;
    context->stored_off = XX_SPIS_HEADER_SIZE + 17U;
    context->snapshot = (uint8_t *)xx_mem_alloc(context->size);
    if (!context->snapshot || !xx_spis_read_at(self, context->base, context->snapshot, context->size) || xx_rt_memcmp(header, context->snapshot, sizeof(header)) != 0) {
        result = false;
        goto done;
    }
    name = xx_spis_make_name(context->snapshot + sizeof(header), (size_t)m->header_size - XX_SPIS_RECORD_HEADER_SIZE);
    if (!name || xx_rt_strcmp(name, m->name) != 0) {
        result = false;
        goto done;
    }
    xx_str_free(name);
    name = NULL;
    /* Preserve historical default-key acceptance, including its tolerant LH5
     * boundaries. Failed recovery never blocks an otherwise valid default. */
    if (xx_spis_decode(self, m, XX_SPIS_FLAG_KEY, &legacy, &legacy_size, pd)) goto done;
    if (pd && xx_pd_is_stopped(pd)) {
        result = false;
        goto done;
    }
    input = (uint8_t *)xx_mem_alloc((size_t)m->compressed_size);
    plain = (uint8_t *)xx_mem_alloc((size_t)m->uncompressed_size);
    if (!input || !plain) {
        result = false;
        goto done;
    }
    stored = xx_data_get_u32(context->snapshot + XX_SPIS_HEADER_SIZE + 17U, 4, 0, false);
    for (delta = 0U; delta <= bound; ++delta) {
        uint32_t candidate = stored - delta;
        if ((pd && xx_pd_is_stopped(pd)) || !xx_spis_small_limits(self, state, stream)) {
            result = false;
            goto done;
        }
        if (xx_spis_small_candidate(context->snapshot + (size_t)(m->data_offset - self->base_address), (size_t)m->compressed_size, input, plain,
                                    (size_t)m->uncompressed_size, stored, candidate))
            xx_spis_key_selection_add(&selection, candidate);
    }
    /* Complete the entire domain even after a match, and reject ambiguity. */
    if (!xx_spis_small_unchanged(self, context, pd)) {
        result = false;
        goto done;
    }
    if (xx_spis_key_selection_unique(&selection)) {
        context->key = selection.key;
        stream->small = context;
        context = NULL;
    }
done:
    xx_str_free(name);
    xx_mem_free(legacy);
    xx_mem_free(input);
    xx_mem_free(plain);
    if (context) {
        xx_mem_free(context->snapshot);
        xx_mem_free(context);
    }
    return result;
}

static bool xx_spis_small_decode(Abstractformat *self, xx_archive_record_state *state, uint8_t **out, size_t *out_size, xx_pd_struct *pd)
{
    xx_spis_stream *s = (xx_spis_stream *)state->internal_state;
    const xx_spis_member *m = &s->items[0];
    xx_spis_small_context *c = s->small;
    uint8_t *input = NULL, *plain = NULL;
    uint32_t stored;
    bool result = false;
    *out = NULL;
    *out_size = 0U;
    if (!c || !xx_spis_small_name_safe(m->name) || !xx_spis_small_limits(self, state, s) || !xx_spis_small_unchanged(self, c, pd)) return false;
    input = (uint8_t *)xx_mem_alloc((size_t)m->compressed_size);
    plain = (uint8_t *)xx_mem_alloc((size_t)m->uncompressed_size);
    if (!input || !plain) goto done;
    stored = xx_data_get_u32(c->snapshot + c->stored_off, 4, 0, false);
    if (!xx_spis_small_candidate(c->snapshot + (size_t)(m->data_offset - c->base), (size_t)m->compressed_size, input, plain, (size_t)m->uncompressed_size, stored,
                                 c->key) ||
        !xx_spis_small_unchanged(self, c, pd))
        goto done;
    *out = plain;
    *out_size = (size_t)m->uncompressed_size;
    plain = NULL;
    result = true;
done:
    xx_mem_free(input);
    xx_mem_free(plain);
    return result;
}

/* A type-0 single-payload archive carries its mask flag and stored checksum in
 * the 21-byte archive header (flags at +17, checksum at +13); the whole file
 * behind the header is one LH5 member and there is no record header. The
 * type-1 small path above cannot cover it, so this is a parallel, equally
 * bounded recovery for that layout. It reuses the pure helpers
 * (xx_spis_small_candidate / _unchanged / _limits / _publish) and only differs
 * in how the member header is validated and where the stored checksum lives.
 *
 * Raw cap is 4096 (the type-0 corpus runs ~1.5-4 KiB). This stays a strict DoS
 * ceiling: the search is at most 255*raw candidates, capped below, and memory
 * is charged through xx_spis_small_limits exactly as the type-1 path is. */
#define XX_SPIS_SINGLE0_RAW 4096U
#define XX_SPIS_SINGLE0_PACKED 8192U
/* Candidate ceiling for the mask search: at most 255*raw masks are tried, each
 * one a single bounded LH5 attempt that aborts on the first inconsistent token.
 * The ceiling caps that count directly; memory stays governed by
 * xx_spis_small_limits (snapshot + one input + one output buffer). */
#define XX_SPIS_SINGLE0_MAX_CANDIDATES (255U * XX_SPIS_SINGLE0_RAW)

static bool xx_spis_single0_shape(Abstractformat *self, const xx_spis_stream *stream, const uint8_t *header)
{
    const xx_spis_member *m = &stream->items[0];
    return xx_rt_memcmp(header, "SPIS\x1aLH5", 8U) == 0 && header[12] == 0U &&
           xx_data_get_u32(header + 8, 4, 0, false) == (uint32_t)m->uncompressed_size && xx_data_get_u32(header + 17, 4, 0, false) == 2U &&
           m->header_offset == self->base_address && m->header_size == XX_SPIS_HEADER_SIZE && m->data_offset == self->base_address + XX_SPIS_HEADER_SIZE &&
           m->data_offset - self->base_address + m->compressed_size == stream->archive_size;
}

static bool xx_spis_single0_prepare(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    xx_spis_stream *stream = (xx_spis_stream *)state->internal_state;
    const xx_spis_member *m;
    xx_spis_small_context *context = NULL;
    uint8_t header[XX_SPIS_HEADER_SIZE];
    uint8_t *input = NULL, *plain = NULL, *legacy = NULL;
    size_t legacy_size = 0U;
    uint32_t stored, bound, delta;
    xx_spis_key_selection selection = {0U, 0U};
    bool result = true;
    if (pd && xx_pd_is_stopped(pd)) return false;
    /* Only engage when the type-1 small/multi paths have NOT already produced a
     * context, and only for the exact single type-0 LH5 layout. */
    if (stream->small || stream->multi || stream->count != 1U || stream->truncated_tail) return true;
    m = &stream->items[0];
    if (m->is_folder || m->method != XX_SPIS_METHOD_LH5 || m->uncompressed_size <= 0 || m->uncompressed_size > XX_SPIS_SINGLE0_RAW || m->compressed_size <= 0 ||
        m->compressed_size > XX_SPIS_SINGLE0_PACKED || m->header_size != XX_SPIS_HEADER_SIZE || self->base_address < 0 ||
        self->base_address > INT64_MAX - XX_SPIS_HEADER_SIZE || stream->archive_size != XX_SPIS_HEADER_SIZE + m->compressed_size ||
        xx_io_total_size(self->device) - self->base_address != stream->archive_size)
        return true;
    bound = (uint32_t)m->uncompressed_size * 255U;
    if (bound > XX_SPIS_SINGLE0_MAX_CANDIDATES || !xx_spis_small_limits(self, state, stream)) return true;
    if (!xx_spis_read_at(self, self->base_address, header, sizeof(header))) return false;
    if (!xx_spis_single0_shape(self, stream, header)) return true;
    if (!xx_spis_small_name_safe(m->name)) return true;
    context = (xx_spis_small_context *)xx_mem_calloc(1U, sizeof(*context));
    if (!context) return false;
    context->base = self->base_address;
    context->size = (size_t)stream->archive_size;
    context->stored_off = 13U;
    context->snapshot = (uint8_t *)xx_mem_alloc(context->size);
    if (!context->snapshot || !xx_spis_read_at(self, context->base, context->snapshot, context->size) || xx_rt_memcmp(header, context->snapshot, sizeof(header)) != 0) {
        result = false;
        goto done;
    }
    /* Preserve the historical default-key acceptance first: a type-0 member
     * that already decodes under the default mask is left to the ordinary
     * decode path, exactly as the type-1 small path does. */
    if (xx_spis_decode(self, m, XX_SPIS_FLAG_KEY, &legacy, &legacy_size, pd)) goto done;
    if (pd && xx_pd_is_stopped(pd)) {
        result = false;
        goto done;
    }
    input = (uint8_t *)xx_mem_alloc((size_t)m->compressed_size);
    plain = (uint8_t *)xx_mem_alloc((size_t)m->uncompressed_size);
    if (!input || !plain) {
        result = false;
        goto done;
    }
    stored = xx_data_get_u32(context->snapshot + context->stored_off, 4, 0, false);
    for (delta = 0U; delta <= bound; ++delta) {
        uint32_t candidate = stored - delta;
        if ((pd && xx_pd_is_stopped(pd)) || !xx_spis_small_limits(self, state, stream)) {
            result = false;
            goto done;
        }
        if (xx_spis_small_candidate(context->snapshot + (size_t)(m->data_offset - self->base_address), (size_t)m->compressed_size, input, plain,
                                    (size_t)m->uncompressed_size, stored, candidate))
            xx_spis_key_selection_add(&selection, candidate);
    }
    if (!xx_spis_small_unchanged(self, context, pd)) {
        result = false;
        goto done;
    }
    /* Reject ambiguity: only a single distinct recovered mask is trusted. */
    if (xx_spis_key_selection_unique(&selection)) {
        context->key = selection.key;
        stream->small = context;
        context = NULL;
    }
done:
    xx_mem_free(legacy);
    xx_mem_free(input);
    xx_mem_free(plain);
    if (context) {
        xx_mem_free(context->snapshot);
        xx_mem_free(context);
    }
    return result;
}

/* A separate bounded, single-segment multi-LH5 policy. It never changes the
 * existing single-member or two-LZH/default key policies. */
#define XX_SPIS_MULTI_MEMBERS 16U
#define XX_SPIS_MULTI_MEMBER 65536U
#define XX_SPIS_MULTI_PACKED (256U * 1024U)
#define XX_SPIS_MULTI_RAW (1024U * 1024U)
#define XX_SPIS_MULTI_SPAN (1024U * 1024U)
#define XX_SPIS_MULTI_CANDIDATES 16U
typedef struct xx_spis_multi_bounds_s {
    size_t seed, max_packed, max_raw;
    uint64_t packed, raw;
} xx_spis_multi_bounds;

static bool xx_spis_multi_bounds_get(Abstractformat *self, const xx_spis_stream *s, xx_spis_multi_bounds *b)
{
    size_t i;
    uint64_t at = XX_SPIS_HEADER_SIZE, seed_work = UINT64_MAX;
    xx_mem_zero(b, sizeof(*b));
    b->seed = SIZE_MAX;
    if (s->count < 2U || s->count > XX_SPIS_MULTI_MEMBERS || s->truncated_tail || s->archive_size <= 0 || s->archive_size > XX_SPIS_MULTI_SPAN ||
        self->base_address < 0 || self->base_address > INT64_MAX - s->archive_size)
        return false;
    for (i = 0U; i < s->count; ++i) {
        const xx_spis_member *m = &s->items[i];
        uint64_t work;
        if (m->is_folder || m->method != XX_SPIS_METHOD_LH5 || m->uncompressed_size <= 0 || m->uncompressed_size > XX_SPIS_MULTI_MEMBER || m->compressed_size <= 0 ||
            m->compressed_size > XX_SPIS_MULTI_MEMBER || m->header_size <= XX_SPIS_RECORD_HEADER_SIZE ||
            m->header_size > XX_SPIS_RECORD_HEADER_SIZE + XX_SPIS_SMALL_NAME || m->header_offset != self->base_address + (int64_t)at ||
            m->data_offset != m->header_offset + m->header_size)
            return false;
        at += (uint64_t)m->header_size + (uint64_t)m->compressed_size;
        if (at > (uint64_t)s->archive_size) return false;
        b->packed += (uint64_t)m->compressed_size;
        b->raw += (uint64_t)m->uncompressed_size;
        if ((size_t)m->compressed_size > b->max_packed) b->max_packed = (size_t)m->compressed_size;
        if ((size_t)m->uncompressed_size > b->max_raw) b->max_raw = (size_t)m->uncompressed_size;
        if (m->uncompressed_size <= XX_SPIS_SMALL_RAW && m->compressed_size <= XX_SPIS_SMALL_PACKED) {
            work = ((uint64_t)m->uncompressed_size * 255U + 1U) * (uint64_t)(m->compressed_size + m->uncompressed_size);
            if (work < seed_work) {
                seed_work = work;
                b->seed = i;
            }
        }
    }
    /* Reserve one complete historical-default pass plus at most sixteen
     * authenticated seed candidates checked against every member. */
    return at == (uint64_t)s->archive_size && b->seed != SIZE_MAX && b->packed <= XX_SPIS_MULTI_PACKED && b->raw <= XX_SPIS_MULTI_RAW &&
           seed_work + (XX_SPIS_MULTI_CANDIDATES + 1U) * (b->packed + b->raw) <= XX_SPIS_SMALL_WORK;
}

static bool xx_spis_multi_limits(Abstractformat *self, xx_archive_record_state *state, const xx_spis_stream *s)
{
    xx_spis_multi_bounds b;
    const xx_var *v;
    uint64_t charge;
    if (!xx_spis_multi_bounds_get(self, s, &b)) return false;
    charge = XX_SPIS_SMALL_FIXED_MEMORY + (uint64_t)s->archive_size + b.max_packed + b.max_raw;
    v = xx_format_resolve_extra_parameter(self, NULL, XX_META_ID_OPT_MEMORY_LIMIT);
    if (v && charge > xx_var_get_u64(v)) return false;
    v = xx_format_find_option(&state->options, XX_META_ID_OPT_MEMORY_LIMIT);
    if (v && charge > xx_var_get_u64(v)) return false;
    v = xx_format_resolve_extra_parameter(self, NULL, XX_META_ID_OPT_MAX_MEMBER_SIZE);
    if (v && b.max_raw > xx_var_get_u64(v)) return false;
    v = xx_format_find_option(&state->options, XX_META_ID_OPT_MAX_MEMBER_SIZE);
    return !v || b.max_raw <= xx_var_get_u64(v);
}

static bool xx_spis_multi_name_safe(const char *name)
{
    const char *p;
    if (!xx_spis_small_name_safe(name)) return false;
    /* Multiple published records need unambiguous Win32 components. Preserve
     * the older single-member route's separately tested alias behavior. */
    for (p = name; *p; ++p)
        if ((!p[1] || p[1] == '/') && (*p == '.' || *p == ' ')) return false;
    return true;
}

static bool xx_spis_multi_conflict(const char *a, const char *b)
{
    while (*a && *b && xx_spis_fold((unsigned char)*a) == xx_spis_fold((unsigned char)*b)) {
        ++a;
        ++b;
    }
    return (!*a && (!*b || *b == '/')) || (!*b && *a == '/');
}

static bool xx_spis_multi_shape(Abstractformat *self, const xx_spis_stream *s, const xx_spis_small_context *c, const xx_spis_multi_bounds *bounds, xx_pd_struct *pd)
{
    size_t i, j;
    const uint8_t *h = c->snapshot;
    if (xx_rt_memcmp(h, "SPIS\x1aLH5", 8U) != 0 || h[12] != 1U || xx_data_get_u32(h + 8, 4, 0, false) != bounds->raw || xx_data_get_u32(h + 17, 4, 0, false) != 2U)
        return false;
    for (i = 0U; i < s->count; ++i) {
        const xx_spis_member *m = &s->items[i];
        char *name;
        bool same;
        if (pd && xx_pd_is_stopped(pd)) return false;
        h = c->snapshot + (size_t)(m->header_offset - self->base_address);
        if (xx_data_get_u16(h, 2, 0, false) != m->header_size - XX_SPIS_RECORD_HEADER_SIZE || xx_data_get_u32(h + 2, 4, 0, false) != m->timestamp ||
            xx_data_get_u32(h + 8, 4, 0, false) != (uint32_t)m->uncompressed_size || xx_data_get_u32(h + 12, 4, 0, false) != (uint32_t)m->compressed_size ||
            h[16] != XX_SPIS_METHOD_LH5 || xx_data_get_u32(h + 21, 4, 0, false) != 2U)
            return false;
        name = xx_spis_make_name(h + XX_SPIS_RECORD_HEADER_SIZE, (size_t)m->header_size - XX_SPIS_RECORD_HEADER_SIZE);
        same = name && xx_rt_strcmp(name, m->name) == 0 && xx_spis_multi_name_safe(name);
        xx_str_free(name);
        if (!same) return false; /* Includes raw duplicates renamed by legacy parsing. */
        for (j = 0U; j < i; ++j)
            if (xx_spis_multi_conflict(m->name, s->items[j].name)) return false;
    }
    return true;
}

static bool xx_spis_multi_candidate(const xx_spis_stream *s, const xx_spis_small_context *c, uint32_t key, uint8_t *input, uint8_t *plain, xx_archive_record_state *state,
                                    Abstractformat *self, xx_pd_struct *pd, bool *interrupted)
{
    size_t i;
    *interrupted = false;
    for (i = 0U; i < s->count; ++i) {
        const xx_spis_member *m = &s->items[i];
        uint32_t stored;
        if ((pd && xx_pd_is_stopped(pd)) || !xx_spis_multi_limits(self, state, s)) {
            *interrupted = true;
            return false;
        }
        stored = xx_data_get_u32(c->snapshot + (size_t)(m->header_offset - c->base) + 17U, 4, 0, false);
        if (!xx_spis_small_candidate(c->snapshot + (size_t)(m->data_offset - c->base), (size_t)m->compressed_size, input, plain, (size_t)m->uncompressed_size, stored,
                                     key))
            return false;
    }
    return true;
}

static bool xx_spis_multi_prepare(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    xx_spis_stream *s = (xx_spis_stream *)state->internal_state;
    xx_spis_multi_bounds bounds;
    xx_spis_small_context *c = NULL;
    const xx_spis_member *seed;
    uint8_t *input = NULL, *plain = NULL, *legacy = NULL;
    uint8_t archive_header[XX_SPIS_HEADER_SIZE];
    size_t legacy_size = 0U, i;
    uint32_t stored, bound, delta;
    unsigned seed_matches = 0U;
    bool result = true, default_ok = true, too_many = false;
    xx_spis_key_selection selected = {0U, 0U};
    if (pd && xx_pd_is_stopped(pd)) return false;
    if (!xx_spis_multi_bounds_get(self, s, &bounds) || !xx_spis_multi_limits(self, state, s) || xx_io_total_size(self->device) - self->base_address != s->archive_size)
        return true;
    if (!xx_spis_read_at(self, self->base_address, archive_header, sizeof(archive_header))) return false;
    if (xx_rt_memcmp(archive_header, "SPIS\x1aLH5", 8U) != 0 || archive_header[12] != 1U || xx_data_get_u32(archive_header + 8, 4, 0, false) != bounds.raw ||
        xx_data_get_u32(archive_header + 17, 4, 0, false) != 2U)
        return true;
    /* Check the masked-only scope using small header reads before allocating
     * a potentially larger snapshot. Captured shape is verified again below. */
    for (i = 0U; i < s->count; ++i) {
        uint32_t flags, checksum;
        if ((pd && xx_pd_is_stopped(pd)) || !xx_spis_member_guard(self, &s->items[i], &flags, &checksum)) return false;
        if (flags != 2U) return true;
    }
    c = (xx_spis_small_context *)xx_mem_calloc(1U, sizeof(*c));
    if (!c) return false;
    c->base = self->base_address;
    c->size = (size_t)s->archive_size;
    c->snapshot = (uint8_t *)xx_mem_alloc(c->size);
    if (!c->snapshot || !xx_spis_read_at(self, c->base, c->snapshot, c->size)) {
        result = false;
        goto done;
    }
    if (!xx_spis_multi_shape(self, s, c, &bounds, pd)) {
        if (pd && xx_pd_is_stopped(pd)) result = false;
        goto done;
    }
    /* A complete successful default-key pass keeps all legacy behavior. */
    for (i = 0U; i < s->count; ++i) {
        if (!xx_spis_multi_limits(self, state, s) || (pd && xx_pd_is_stopped(pd))) {
            result = false;
            goto done;
        }
        default_ok = xx_spis_decode(self, &s->items[i], XX_SPIS_FLAG_KEY, &legacy, &legacy_size, pd);
        xx_mem_free(legacy);
        legacy = NULL;
        if (!default_ok) break;
    }
    if (pd && xx_pd_is_stopped(pd)) {
        result = false;
        goto done;
    }
    if (default_ok) goto done;
    input = (uint8_t *)xx_mem_alloc(bounds.max_packed);
    plain = (uint8_t *)xx_mem_alloc(bounds.max_raw);
    if (!input || !plain) {
        result = false;
        goto done;
    }
    seed = &s->items[bounds.seed];
    bound = (uint32_t)seed->uncompressed_size * 255U;
    stored = xx_data_get_u32(c->snapshot + (size_t)(seed->header_offset - c->base) + 17U, 4, 0, false);
    for (delta = 0U; delta <= bound; ++delta) {
        uint32_t key = stored - delta;
        bool interrupted;
        if ((pd && xx_pd_is_stopped(pd)) || !xx_spis_multi_limits(self, state, s)) {
            result = false;
            goto done;
        }
        if (!xx_spis_small_candidate(c->snapshot + (size_t)(seed->data_offset - c->base), (size_t)seed->compressed_size, input, plain, (size_t)seed->uncompressed_size,
                                     stored, key))
            continue;
        if (++seed_matches > XX_SPIS_MULTI_CANDIDATES) {
            too_many = true;
            continue;
        }
        if (xx_spis_multi_candidate(s, c, key, input, plain, state, self, pd, &interrupted)) xx_spis_key_selection_add(&selected, key);
        if (interrupted) {
            result = false;
            goto done;
        }
        if (pd && xx_pd_is_stopped(pd)) {
            result = false;
            goto done;
        }
    }
    if (!xx_spis_multi_limits(self, state, s) || !xx_spis_small_unchanged(self, c, pd)) {
        result = false;
        goto done;
    }
    if (!too_many && xx_spis_key_selection_unique(&selected)) {
        c->key = selected.key;
        s->multi = c;
        c = NULL;
    }
done:
    xx_mem_free(legacy);
    xx_mem_free(input);
    xx_mem_free(plain);
    if (c) {
        xx_mem_free(c->snapshot);
        xx_mem_free(c);
    }
    return result;
}

static bool xx_spis_multi_decode(Abstractformat *self, xx_archive_record_state *state, uint8_t **out, size_t *out_size, xx_pd_struct *pd)
{
    xx_spis_stream *s = (xx_spis_stream *)state->internal_state;
    const xx_spis_member *m = &s->items[s->index];
    xx_spis_small_context *c = s->multi;
    uint8_t *input = NULL, *plain = NULL;
    uint32_t stored;
    bool result = false;
    *out = NULL;
    *out_size = 0U;
    if (!c || !xx_spis_multi_limits(self, state, s) || !xx_spis_small_unchanged(self, c, pd)) return false;
    input = (uint8_t *)xx_mem_alloc((size_t)m->compressed_size);
    plain = (uint8_t *)xx_mem_alloc((size_t)m->uncompressed_size);
    if (!input || !plain) goto done;
    stored = xx_data_get_u32(c->snapshot + (size_t)(m->header_offset - c->base) + 17U, 4, 0, false);
    if (!xx_spis_small_candidate(c->snapshot + (size_t)(m->data_offset - c->base), (size_t)m->compressed_size, input, plain, (size_t)m->uncompressed_size, stored,
                                 c->key) ||
        !xx_spis_small_unchanged(self, c, pd))
        goto done;
    *out = plain;
    *out_size = (size_t)m->uncompressed_size;
    plain = NULL;
    result = true;
done:
    xx_mem_free(input);
    xx_mem_free(plain);
    return result;
}

static bool xx_spis_verified_limits(Abstractformat *self, xx_archive_record_state *state, const xx_spis_stream *s)
{
    return s->multi ? xx_spis_multi_limits(self, state, s) : xx_spis_small_limits(self, state, s);
}
static xx_spis_small_context *xx_spis_verified_context(const xx_spis_stream *s)
{
    return s->multi ? s->multi : s->small;
}

static bool xx_spis_small_stage_alias(const char *target, const char *suffix)
{
    const char *base = target, *p;
    size_t n, i;
    for (p = target; *p; ++p)
        if (*p == '/' || *p == '\\') base = p + 1;
    n = (size_t)(p - base);
    /* Short Win32 paths fold case and trim final dots/spaces. Avoid publishing
     * a temporary directly through a member alias of our staging basename. */
    while (n && (base[n - 1U] == '.' || base[n - 1U] == ' ')) --n;
    if (n != xx_rt_strlen(suffix)) return false;
    for (i = 0U; i < n; ++i)
        if (xx_spis_fold((unsigned char)base[i]) != xx_spis_fold((unsigned char)suffix[i])) return false;
    return true;
}

static bool xx_spis_small_publish(Abstractformat *self, xx_archive_record_state *state, const char *target, const uint8_t *plain, size_t size, xx_pd_struct *pd)
{
    xx_spis_stream *s = (xx_spis_stream *)state->internal_state;
    const xx_var *v = xx_format_resolve_extra_parameter(self, &state->options, XX_META_ID_OPT_OVERWRITE);
    bool overwrite = v && xx_var_get_bool(v), result = false;
    char *parent = NULL, *stage = NULL;
    size_t i, cut = 0U, completed = 0U;
    unsigned attempt;
    xx_io_device *output = NULL;
    if ((!overwrite && xx_io_file_exists_a(target)) || !xx_spis_verified_limits(self, state, s) || !xx_spis_small_unchanged(self, xx_spis_verified_context(s), pd))
        return false;
    parent = xx_str_dup(target);
    if (!parent || !xx_store_create_dirs_a(target, false)) goto done;
    for (i = 0U; parent[i]; ++i)
        if (parent[i] == '/' || parent[i] == '\\') cut = i + 1U;
    parent[cut] = 0;
    for (attempt = 0U; attempt < 128U; ++attempt) {
        char suffix[40];
        (void)xx_rt_snprintf(suffix, sizeof(suffix), ".xx_spis.tmp.%u", attempt);
        stage = xx_str_concat(parent, suffix);
        if (!stage) goto done;
        /* A member whose name is itself the staging basename must not alias. */
        if (!xx_spis_small_stage_alias(target, suffix)) output = xx_io_file_open(stage, "wbx");
        if (output) break;
        xx_str_free(stage);
        stage = NULL;
    }
    if (!output) goto done;
    while (completed < size) {
        ssize_t n;
        if (pd && xx_pd_is_stopped(pd)) goto done;
        n = xx_io_write(output, plain + completed, size - completed);
        if (n <= 0 || (size_t)n > size - completed) goto done;
        completed += (size_t)n;
    }
    {
        int closed = xx_io_close(output);
        output = NULL;
        if (closed != 0) goto done;
    }
    if (!xx_spis_verified_limits(self, state, s) || !xx_spis_small_unchanged(self, xx_spis_verified_context(s), pd)) goto done;
    result = xx_io_file_replace_a(stage, target, overwrite);
done:
    if (output) xx_io_close(output);
    if (stage) {
        if (!result) xx_rt_remove(stage);
        xx_str_free(stage);
    }
    xx_str_free(parent);
    return result;
}

xx_archive_record_state *xx_spis_create_archive_records_reading(Abstractformat *self, const xx_list_s *options, xx_pd_struct *pd)
{
    xx_spis_stream *stream;
    xx_archive_record_state *state;

    if (!self || !self->device) return NULL;
    stream = xx_spis_parse(self, pd);
    if (!stream) return NULL;
    state = (xx_archive_record_state *)xx_mem_alloc(sizeof(*state));
    if (!state) {
        xx_spis_stream_free(stream);
        return NULL;
    }
    xx_archive_record_state_init(state, self);
    state->internal_state = stream;
    state->free_internal = xx_spis_stream_free;
    state->total_records = (int64_t)stream->count;
    if (!xx_format_append_options(&state->options, options) || !xx_spis_small_prepare(self, state, pd) || !xx_spis_multi_prepare(self, state, pd) ||
        !xx_spis_single0_prepare(self, state, pd) || (stream->count != 0U && !xx_spis_set_record(&state->current_record, &stream->items[0]))) {
        xx_archive_record_state_free(state);
        return NULL;
    }
    state->has_record = stream->count != 0U;
    state->current_index = 0;
    return state;
}

const xx_archive_record *xx_spis_get_current_archive_record(Abstractformat *self, xx_archive_record_state *state)
{
    xx_spis_stream *stream;
    if (!self || !state || state->format != self || !state->has_record) return NULL;
    stream = (xx_spis_stream *)state->internal_state;
    if (stream && stream->truncated_tail &&
        !xx_archive_record_set_meta_str(&state->current_record, XX_META_ID_COMMENT,
                                        "Truncated SPIS tail; only complete members with verified decoded checksums can be extracted"))
        return NULL;
    return &state->current_record;
}

bool xx_spis_archive_record_move_to_next(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_NEXT_BODY(xx_spis_stream, xx_spis_set_record)
}

bool xx_spis_unpack_current_archive_record(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    xx_spis_stream *stream;
    const xx_spis_member *member;
    const xx_var *path_option;
    const char *base_path = NULL;
    char *converted_path = NULL;
    char *target_path = NULL;
    uint8_t *plain = NULL;
    size_t plain_size = 0U;
    bool result = false;
    bool created = false;

    if (!self || !state || state->format != self || !state->has_record || (pd && xx_pd_is_stopped(pd))) {
        return false;
    }
    stream = (xx_spis_stream *)state->internal_state;
    if (!stream || stream->index >= stream->count) return false;
    member = &stream->items[stream->index];
    if (!xx_spis_path_safe(member->name) || xx_extract_name_refused(member->name)) return false;
    if (!stream->small && !stream->multi && !xx_spis_prepare_key(self, stream, pd)) return false;

    path_option = (stream->small || stream->multi) ? xx_format_resolve_extra_parameter(self, &state->options, XX_META_ID_OPT_UNPACK_PATH)
                                                   : xx_format_find_option(&state->options, XX_META_ID_OPT_UNPACK_PATH);
    if (!path_option) {
        /* No destination: decode and discard, which verifies the member
         * without writing anything. */
        if (member->is_folder) return true;
        result = stream->multi   ? xx_spis_multi_decode(self, state, &plain, &plain_size, pd)
                 : stream->small ? xx_spis_small_decode(self, state, &plain, &plain_size, pd)
                                 : xx_spis_decode(self, member, stream->key, &plain, &plain_size, pd);
        xx_mem_free(plain);
        return result;
    }
    if (path_option->type == XX_VAR_TYPE_STRING || path_option->type == XX_VAR_TYPE_STRING_VIEW) {
        base_path = xx_var_get_str(path_option);
    } else if (path_option->type == XX_VAR_TYPE_WSTRING || path_option->type == XX_VAR_TYPE_WSTRING_VIEW) {
        converted_path = xx_str_unicode_to_utf8(xx_var_get_wstr(path_option));
        base_path = converted_path;
    }
    if (!base_path) {
        xx_str_free(converted_path);
        return false;
    }
    if (base_path[0] != '\0' && base_path[xx_str_len(base_path) - 1U] != '/' && base_path[xx_str_len(base_path) - 1U] != '\\') {
        target_path = xx_str_concat3(base_path, "/", member->name);
    } else {
        target_path = xx_str_concat(base_path, member->name);
    }
    xx_str_free(converted_path);
    if (!target_path) return false;

    if (member->is_folder) {
        result = xx_store_create_dirs_a(target_path, true);
        xx_str_free(target_path);
        return result;
    }
    if (stream->small || stream->multi) {
        if (stream->multi ? xx_spis_multi_decode(self, state, &plain, &plain_size, pd) : xx_spis_small_decode(self, state, &plain, &plain_size, pd))
            result = xx_spis_small_publish(self, state, target_path, plain, plain_size, pd);
        xx_mem_free(plain);
        xx_str_free(target_path);
        return result;
    }
    if (!xx_store_create_dirs_a(target_path, false) || !xx_spis_decode(self, member, stream->key, &plain, &plain_size, pd)) {
        xx_str_free(target_path);
        return false;
    }
    {
        xx_io_device *output = xx_io_file_open(target_path, "wb");
        created = output != NULL;
        size_t completed = 0U;

        result = output != NULL;
        while (result && completed < plain_size) {
            ssize_t sent = xx_io_write(output, plain + completed, plain_size - completed);
            if (sent <= 0 || (size_t)sent > plain_size - completed) {
                result = false;
                break;
            }
            completed += (size_t)sent;
        }
        if (output && xx_io_close(output) != 0) result = false;
    }
    xx_mem_free(plain);
    if (!result && created) xx_rt_remove(target_path);
    xx_str_free(target_path);
    return result;
}

void xx_spis_free_archive_records_reading(Abstractformat *self, xx_archive_record_state *state)
{
    (void)self;
    xx_archive_record_state_free(state);
}
