#include "../../xx_archive_reader_common.h"
#include "../../xx_archive_unpack_helpers.h"
#include "../../xx_archive_reader_templates.h"
#include "../../xx_archive_record_helpers.h"
#include "../../xx_archive_name_policy.h"
#include "../../xx_format_io_helpers.h"
/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * IBM ZPAK archives, as shipped by DOS-era IBM/Lotus installers.
 *
 *   header, 8 bytes at offset 0:
 *     0x00  "-ZPAK", 5 bytes
 *     0x05  u8 reserved, always 0
 *     0x06  u16 LE version, always 1
 *
 *   payload, from 0x08 up to the directory: one PKWARE DCL ("implode")
 *   stream per member, back to back, with no per-member header, no
 *   separator and no terminator. A member's data offset is therefore the
 *   running sum of every preceding packedSize, not a stored field.
 *
 *   directory, 88 bytes per member, ending two bytes before EOF:
 *     0x00  char name[80], NUL terminated, the tail zero filled
 *     0x50  u32 LE packedSize
 *     0x54  u16 LE DOS date
 *     0x56  u16 LE DOS time
 *
 *   trailer, the final 2 bytes:
 *     u16 LE member count, which is what locates the directory:
 *     directory_offset = size - 2 - count * 88
 *
 * The container stores no uncompressed size anywhere, so this reader
 * measures each stream with xx_dcl_scan_memory at parse time. That scan is
 * also the format's strongest structural check: it reports how many input
 * bytes the stream really occupies, which must equal the directory's
 * packedSize exactly.
 *
 * There is no checksum of any kind, and no compression method field -- every
 * member is DCL.
 */

#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/formats/archive/ibmzpak/xx_ibmzpak.h"
#include "../../common/xx_format_options.h"

#include "xxfclib/algo/store/xx_store.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/strings/xx_string.h"
#include "xxfclib/algo/dcl/xx_dcl.h"

#include <stdio.h>
#include "xxfclib/data/xx_data.h"

#define XX_IBMZPAK_COPY_CHUNK (64 * 1024)

typedef struct xx_ibmzpak_member_s {
    char *name;
    int64_t header_offset;
    int64_t header_size;
    int64_t data_offset;
    int64_t compressed_size;
    int64_t uncompressed_size;
    uint32_t method;
    uint64_t timestamp;
    bool is_folder;
} xx_ibmzpak_member;

typedef struct xx_ibmzpak_stream_s {
    xx_ibmzpak_member *items;
    size_t count;
    size_t index;
    int64_t archive_size;
} xx_ibmzpak_stream;

static void xx_ibmzpak_vtable_destroy(Abstractformat *self);

/* ------------------------------------------------------------- helpers -- */

static bool xx_ibmzpak_read_at(Abstractformat *self, int64_t offset, uint8_t *buffer, size_t size)
{
    return xx_format_read_exact_abs(self ? self->device : NULL, offset, buffer, size, SIZE_MAX);
}

static bool xx_ibmzpak_range_within(int64_t total, int64_t offset, int64_t size)
{
    return offset >= 0 && size >= 0 && offset <= total && size <= total - offset;
}

/* Refuse anything that would escape the extraction directory. */
static bool xx_ibmzpak_path_safe(const char *name)
{
    return xx_archive_name_policy_ok(name, XX_NAME_LEGACY_SLASH_PARENT);
}

static void xx_ibmzpak_stream_free(void *pointer)
{
    XX_ARCHIVE_STREAM_FREE_BODY(xx_ibmzpak_stream)
}

/* Append a member, taking ownership of @p name. */
static bool xx_ibmzpak_add(xx_ibmzpak_stream *stream, const xx_ibmzpak_member *member)
{
    xx_ibmzpak_member *grown = (xx_ibmzpak_member *)xx_mem_realloc(stream->items, sizeof(*grown) * (stream->count + 1U));

    if (!grown) return false;
    stream->items = grown;
    stream->items[stream->count++] = *member;
    return true;
}

#define XX_IBMZPAK_HEADER_SIZE 8
#define XX_IBMZPAK_NAME_SIZE 80
#define XX_IBMZPAK_ENTRY_SIZE 88
#define XX_IBMZPAK_COUNT_SIZE 2
#define XX_IBMZPAK_MIN_PACKED_SIZE 3
#define XX_IBMZPAK_MAX_MEMBERS 65535
#define XX_IBMZPAK_MAX_DECODED (256 * 1024 * 1024)
#define XX_IBMZPAK_VERSION 1U
#define XX_IBMZPAK_DCL_MAX_LITERAL_MODE 1U
#define XX_IBMZPAK_DCL_MIN_DICT_BITS 4U
#define XX_IBMZPAK_DCL_MAX_DICT_BITS 6U
#define XX_IBMZPAK_METHOD_DCL 1U

/* Forward declarations: the parse and the decode
 * call into each other's helpers. */
static uint8_t *xx_ibmzpak_load(Abstractformat *self, int64_t data_offset, int64_t size);
static char *xx_ibmzpak_make_name(const uint8_t *field, size_t field_size);
static xx_ibmzpak_stream *xx_ibmzpak_parse(Abstractformat *self, xx_pd_struct *pd);
static bool xx_ibmzpak_decode(Abstractformat *self, const xx_ibmzpak_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd);

/* Two prelude bytes plus at least one byte holding the end-of-stream code. */
/* The count field is a u16, so this is a hard ceiling, not a policy. */
/* PKWARE DCL prelude: literal mode (0 binary / 1 Huffman) then dictionary
 * bits, of which only 4..6 (1K/2K/4K) are legal. The whole corpus writes
 * 0/6; the gate accepts the legal range because the stream format does. */
/* The container has no method field: every member is a DCL stream. The value
 * is synthesised so that 0 keeps its generator-wide meaning of "stored" and a
 * listing never claims these members are uncompressed. */

/* Read a whole member into a fresh buffer. Shared by parse (which measures
 * the stream) and decode (which expands it), so the two can never disagree
 * about which bytes belong to a member. */
static uint8_t *xx_ibmzpak_load(Abstractformat *self, int64_t data_offset, int64_t size)
{
    uint8_t *packed;

    if (size < XX_IBMZPAK_MIN_PACKED_SIZE || (uint64_t)size > (uint64_t)SIZE_MAX) {
        return NULL;
    }
    packed = (uint8_t *)xx_mem_alloc((size_t)size);
    if (!packed) return NULL;
    if (!xx_ibmzpak_read_at(self, data_offset, packed, (size_t)size)) {
        xx_mem_free(packed);
        return NULL;
    }
    return packed;
}

/* The stored names are either a DOS path rooted at the install target
 * ("\MYDEL.BAT") or a bare 8.3 name space padded inside the fixed buffer
 * ("epfw_dos.pif   "). Returns a '/'-separated copy, or NULL. */
static char *xx_ibmzpak_make_name(const uint8_t *field, size_t field_size)
{
    char *name;
    uint8_t character;
    size_t terminator = 0U;
    size_t index;
    size_t start;
    size_t begin;
    size_t end;
    size_t out = 0U;
    size_t parts = 0U;
    size_t component = 0U;

    while (terminator < field_size && field[terminator] != 0U) {
        ++terminator;
    }
    /* The field is a fixed, zero-filled 80-byte buffer. A name that fills it
     * edge to edge, or a single stale byte behind the terminator, means this
     * is not that buffer -- with only an eight-byte header to go on, this and
     * the printable-character test are what keep unrelated data from
     * presenting itself as a directory entry. */
    if (terminator == 0U || terminator >= field_size) {
        return NULL;
    }
    for (index = terminator; index < field_size; ++index) {
        if (field[index] != 0U) return NULL;
    }
    for (index = 0U; index < terminator; ++index) {
        character = field[index];
        if (character < 0x20U || character > 0x7EU) return NULL;
        /* '\' is the separator, so the other DOS-illegal punctuation cannot
         * appear in a name the writer produced. */
        if (character == (uint8_t)'/' || character == (uint8_t)':' || character == (uint8_t)'*' || character == (uint8_t)'?' || character == (uint8_t)'"' ||
            character == (uint8_t)'<' || character == (uint8_t)'>' || character == (uint8_t)'|') {
            return NULL;
        }
    }

    /* Normalisation only ever removes bytes, so the field length is enough. */
    name = (char *)xx_mem_alloc(terminator + 1U);
    if (!name) return NULL;

    start = 0U;
    for (index = 0U; index <= terminator; ++index) {
        if (index != terminator && field[index] != (uint8_t)'\\') continue;
        begin = start;
        end = index;
        start = index + 1U;
        /* The trailing blanks come from the writer's fixed 8.3 buffer, not
         * from the name; interior spaces are kept, the padding is not. */
        while (begin < end && field[begin] == (uint8_t)' ') ++begin;
        while (end > begin && field[end - 1U] == (uint8_t)' ') --end;
        if (begin == end) {
            /* A leading '\' is how the archive spells "install root"; an
             * empty component anywhere else is a doubled separator, which the
             * writer never emits. */
            if (component == 0U) {
                ++component;
                continue;
            }
            xx_str_free(name);
            return NULL;
        }
        if ((end - begin == 1U && field[begin] == (uint8_t)'.') || (end - begin == 2U && field[begin] == (uint8_t)'.' && field[begin + 1U] == (uint8_t)'.')) {
            xx_str_free(name);
            return NULL;
        }
        if (parts != 0U) name[out++] = '/';
        while (begin < end) name[out++] = (char)field[begin++];
        ++parts;
        ++component;
    }
    if (parts == 0U) {
        xx_str_free(name);
        return NULL;
    }
    name[out] = '\0';
    return name;
}

static xx_ibmzpak_stream *xx_ibmzpak_parse_width(Abstractformat *self, xx_pd_struct *pd, size_t name_size)
{
    static const uint8_t magic[5] = {'-', 'Z', 'P', 'A', 'K'};
    xx_ibmzpak_stream *stream;
    uint8_t header[XX_IBMZPAK_HEADER_SIZE];
    uint8_t trailer[XX_IBMZPAK_COUNT_SIZE];
    uint8_t entry[XX_IBMZPAK_ENTRY_SIZE];
    int64_t total;
    int64_t span;
    int64_t count;
    int64_t index;
    int64_t directory_size;
    int64_t directory_offset;
    int64_t data_offset;

    if (!self || !self->device || self->base_address < 0) return NULL;
    total = xx_io_total_size(self->device);
    if (total < self->base_address) return NULL;
    span = total - self->base_address;
    if (span < XX_IBMZPAK_HEADER_SIZE + XX_IBMZPAK_MIN_PACKED_SIZE + (int64_t)(name_size + 8U) + XX_IBMZPAK_COUNT_SIZE) {
        return NULL;
    }
    if (!xx_ibmzpak_read_at(self, self->base_address, header, sizeof(header))) {
        return NULL;
    }
    /* Five magic bytes alone turn up inside unrelated payloads, so the
     * reserved zero and the version word are part of the signature. */
    if (xx_rt_memcmp(header, magic, sizeof(magic)) != 0) return NULL;
    if (header[5] != 0U) return NULL;
    if (xx_data_get_u16(header + 6, 2, 0, false) != XX_IBMZPAK_VERSION) return NULL;

    if (!xx_ibmzpak_read_at(self, self->base_address + span - XX_IBMZPAK_COUNT_SIZE, trailer, sizeof(trailer))) {
        return NULL;
    }
    count = (int64_t)xx_data_get_u16(trailer, 2, 0, false);
    if (count < 1 || count > XX_IBMZPAK_MAX_MEMBERS) return NULL;

    /* count <= 65535 and the entry size is 88, so the product is bounded well
     * below any overflow. */
    directory_size = count * (int64_t)(name_size + 8U);
    directory_offset = span - XX_IBMZPAK_COUNT_SIZE - directory_size;
    /* The payload must still leave room for one minimal stream, so the
     * directory can never start at or before the fixed header. This is what a
     * stray trailing u16 has to survive before any entry is read. */
    if (directory_offset < XX_IBMZPAK_HEADER_SIZE + XX_IBMZPAK_MIN_PACKED_SIZE) {
        return NULL;
    }

    stream = (xx_ibmzpak_stream *)xx_mem_alloc(sizeof(*stream));
    if (!stream) return NULL;
    xx_mem_zero(stream, sizeof(*stream));

    data_offset = XX_IBMZPAK_HEADER_SIZE;
    for (index = 0; index < count; ++index) {
        xx_ibmzpak_member member;
        uint8_t *packed;
        char *name;
        int64_t entry_offset;
        int64_t packed_size;
        size_t consumed = 0U;
        size_t produced = 0U;
        bool measured;

        if (pd && xx_pd_is_stopped(pd)) goto fail;
        entry_offset = directory_offset + index * (int64_t)(name_size + 8U);
        if (!xx_ibmzpak_range_within(span, entry_offset, (int64_t)(name_size + 8U)) ||
            !xx_ibmzpak_read_at(self, self->base_address + entry_offset, entry, name_size + 8U)) {
            goto fail;
        }

        name = xx_ibmzpak_make_name(entry, name_size);
        if (!name) goto fail;

        packed_size = (int64_t)xx_data_get_u32(entry + name_size, 4, 0, false);
        if (packed_size < XX_IBMZPAK_MIN_PACKED_SIZE) {
            xx_str_free(name);
            goto fail;
        }
        /* Bounded by the directory, not by EOF: a member whose extent reaches
         * into its own directory is a rejection. */
        if (!xx_ibmzpak_range_within(directory_offset, data_offset, packed_size)) {
            xx_str_free(name);
            goto fail;
        }

        packed = xx_ibmzpak_load(self, self->base_address + data_offset, packed_size);
        if (!packed) {
            xx_str_free(name);
            goto fail;
        }
        if (packed[0] > XX_IBMZPAK_DCL_MAX_LITERAL_MODE || packed[1] < XX_IBMZPAK_DCL_MIN_DICT_BITS || packed[1] > XX_IBMZPAK_DCL_MAX_DICT_BITS) {
            xx_mem_free(packed);
            xx_str_free(name);
            goto fail;
        }
        /* The container stores no uncompressed size, so measuring the stream
         * is the only way to get one -- and the measurement doubles as the
         * per-member integrity check: the decoder's own idea of where the
         * bitstream ends must land exactly on the directory's packedSize. */
        measured = xx_dcl_scan_memory(packed, (size_t)packed_size, (size_t)XX_IBMZPAK_MAX_DECODED, &consumed, &produced);
        xx_mem_free(packed);
        if (!measured || consumed != (size_t)packed_size || produced > (size_t)XX_IBMZPAK_MAX_DECODED) {
            xx_str_free(name);
            goto fail;
        }

        xx_mem_zero(&member, sizeof(member));
        member.name = name;
        member.header_offset = self->base_address + entry_offset;
        member.header_size = (int64_t)(name_size + 8U);
        member.data_offset = self->base_address + data_offset;
        member.compressed_size = packed_size;
        member.uncompressed_size = (int64_t)produced;
        member.method = XX_IBMZPAK_METHOD_DCL;
        /* Date at +0x54, time at +0x56, published as the usual packed dword. */
        member.timestamp = ((uint64_t)xx_data_get_u16(entry + name_size + 4U, 2, 0, false) << 16) | (uint64_t)xx_data_get_u16(entry + name_size + 6U, 2, 0, false);
        member.is_folder = false;
        if (!xx_ibmzpak_add(stream, &member)) {
            xx_str_free(name);
            goto fail;
        }

        data_offset += packed_size;
    }

    /* The streams carry no headers and no terminators, so the running sum
     * landing exactly on the first directory byte is this container's only
     * whole-file integrity check. Slack here would mean the directory does
     * not describe the payload, and loosening it would let any file whose
     * last two bytes happen to be a plausible count through. */
    if (data_offset != directory_offset) goto fail;
    if (stream->count == 0U) goto fail;
    stream->archive_size = span;
    return stream;

fail:
    xx_ibmzpak_stream_free(stream);
    return NULL;
}

static xx_ibmzpak_stream *xx_ibmzpak_parse(Abstractformat *self, xx_pd_struct *pd)
{
    xx_ibmzpak_stream *stream;
    if (pd && xx_pd_is_stopped(pd)) return NULL;
    stream = xx_ibmzpak_parse_width(self, pd, XX_IBMZPAK_NAME_SIZE);
    if (!stream && !(pd && xx_pd_is_stopped(pd))) {
        /* A short directory uses 79 name bytes rather than 80. Never move
         * the table based on a plausible name alone: the normal parser also
         * requires every complete DCL extent to land exactly on this table. */
        stream = xx_ibmzpak_parse_width(self, pd, XX_IBMZPAK_NAME_SIZE - 1U);
    }
    return stream;
}

/* Members are PKWARE DCL ("implode") streams with the two-byte prelude still
 * attached; parse has already measured the plaintext length, because the
 * container stores it nowhere. */
static bool xx_ibmzpak_decode(Abstractformat *self, const xx_ibmzpak_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd)
{
    uint8_t *packed;
    uint8_t *plain;
    size_t written = 0U;

    *out = NULL;
    *out_size = 0U;
    if (!self || !member) return false;
    if (pd && xx_pd_is_stopped(pd)) return false;
    /* The only method this container has. Anything else came from a parse
     * this decode does not match; treating it as stored would hand the caller
     * compressed bytes dressed up as data. */
    if (member->method != XX_IBMZPAK_METHOD_DCL) return false;
    /* The measured length is still attacker-influenced -- a crafted stream
     * decodes to whatever its bitstream says -- so refuse rather than attempt
     * an unbounded allocation. */
    if (member->uncompressed_size <= 0 || member->uncompressed_size > XX_IBMZPAK_MAX_DECODED || (uint64_t)member->uncompressed_size > (uint64_t)SIZE_MAX) {
        return false;
    }

    packed = xx_ibmzpak_load(self, member->data_offset, member->compressed_size);
    if (!packed) return false;
    if (pd && xx_pd_is_stopped(pd)) {
        xx_mem_free(packed);
        return false;
    }

    plain = (uint8_t *)xx_mem_alloc((size_t)member->uncompressed_size);
    if (!plain) {
        xx_mem_free(packed);
        return false;
    }
    if (!xx_dcl_decode_memory(packed, (size_t)member->compressed_size, plain, (size_t)member->uncompressed_size, &written) ||
        written != (size_t)member->uncompressed_size) {
        /* A short decode is the one failure a caller cannot detect once the
         * buffer is handed over, so it is a failure here, never a partial
         * success. */
        xx_mem_free(plain);
        xx_mem_free(packed);
        return false;
    }
    xx_mem_free(packed);
    *out = plain;
    *out_size = (size_t)member->uncompressed_size;
    return true;
}

/* ---------------------------------------------------------- lifecycle --- */

void xx_ibmzpak_init(xx_ibmzpak *archive, xx_io_device *device, int64_t base_address)
XX_ARCHIVE_INIT_BODY(archive, device, base_address, XX_ENDIAN_LITTLE, XX_FILE_TYPE_IBMZPAK,
    "application/x-ibm-zpak", "zpk", xx_ibmzpak, archive->format.destroy = xx_ibmzpak_vtable_destroy;)

xx_ibmzpak *xx_ibmzpak_create(xx_io_device *device, int64_t base_address)
{
    xx_ibmzpak *archive = (xx_ibmzpak *)xx_mem_alloc(sizeof(*archive));

    if (!archive) return NULL;
    xx_ibmzpak_init(archive, device, base_address);
    return archive;
}

void xx_ibmzpak_destroy(xx_ibmzpak *archive)
XX_ARCHIVE_DESTROY_BODY(archive)

void xx_ibmzpak_free(xx_ibmzpak *archive)
XX_ARCHIVE_FREE_BODY(archive, xx_ibmzpak_destroy)

static void xx_ibmzpak_vtable_destroy(Abstractformat *self)
{
    xx_ibmzpak_destroy((xx_ibmzpak *)self);
}

/* -------------------------------------------------------------- format -- */

bool xx_ibmzpak_check_is_valid(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_VALID_BODY(xx_ibmzpak_stream, xx_ibmzpak_parse, xx_ibmzpak_stream_free)
}

bool xx_ibmzpak_handle_base_info(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_HANDLE_BASE_BODY(xx_ibmzpak, xx_ibmzpak_stream, xx_ibmzpak_parse, xx_ibmzpak_stream_free)
}

int64_t xx_ibmzpak_get_format_size(Abstractformat *self, xx_pd_struct *pd)
{
    return xx_archive_size_cached(self, pd, 0, true);
}

uint64_t xx_ibmzpak_get_number_of_archive_records(Abstractformat *self, xx_pd_struct *pd)
{
    if (!self || (!self->base_info_handled && !xx_format_handle_base_info(self, pd))) {
        return 0U;
    }
    return self->is_valid ? ((xx_ibmzpak *)self)->number_of_records : 0U;
}

/* ------------------------------------------------------------- records -- */

static bool xx_ibmzpak_set_record(xx_archive_record *record, const xx_ibmzpak_member *member)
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

xx_archive_record_state *xx_ibmzpak_create_archive_records_reading(Abstractformat *self, const xx_list_s *options, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_CREATE_BODY(xx_ibmzpak_stream, xx_ibmzpak_parse, xx_ibmzpak_stream_free, xx_ibmzpak_set_record)
}

const xx_archive_record *xx_ibmzpak_get_current_archive_record(Abstractformat *self, xx_archive_record_state *state)
{
    return self && state && state->format == self && state->has_record ? &state->current_record : NULL;
}

bool xx_ibmzpak_archive_record_move_to_next(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_NEXT_BODY(xx_ibmzpak_stream, xx_ibmzpak_set_record)
}

XX_ARCHIVE_DEFINE_DECODED_UNPACK_ADAPTERS(xx_ibmzpak_unpack_current_archive_record_b14, xx_ibmzpak_stream, xx_ibmzpak_member, xx_ibmzpak_decode, xx_ibmzpak_path_safe)
bool xx_ibmzpak_unpack_current_archive_record(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    return xx_archive_unpack_decoded_legacy(self, state, &xx_ibmzpak_unpack_current_archive_record_b14_ops, pd);
}

void xx_ibmzpak_free_archive_records_reading(Abstractformat *self, xx_archive_record_state *state)
{
    (void)self;
    xx_archive_record_state_free(state);
}
