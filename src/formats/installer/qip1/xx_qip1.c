#include "../../xx_archive_reader_common.h"
#include "../../xx_archive_unpack_helpers.h"
#include "../../xx_archive_reader_templates.h"
#include "../../xx_archive_record_helpers.h"
#include "../../xx_archive_name_policy.h"
#include "../../xx_format_io_helpers.h"
/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Quarterdeck QIP install archives, "QD" member-stream variant
 * (QRAM.QIP, QEMM386.QIP and friends).
 *
 * There is no package index at all: the file is nothing but member records
 * laid end to end, each record being
 *
 *   0x00  u16 LE  'QD' (0x4451)
 *   0x02  u16 LE  0, in every record of the reference corpus
 *   0x04  i32 LE  compressed size of this member's stream
 *   0x08  u16 LE  member sequence number, 1 for the first record
 *   0x0a  u8      flag byte (0x21 throughout the corpus; it does NOT select
 *                 the codec, so it is carried only as a comment here)
 *   0x0b  u16 LE  MS-DOS time
 *   0x0d  u16 LE  MS-DOS date
 *   0x0f  i32 LE  uncompressed size
 *   0x13  char[13] member name, NUL padded; the last byte is forced to NUL,
 *                 so 12 characters is the real ceiling
 *   0x20  compressed stream, compressed size bytes
 *
 * The stream is a complete PKWARE Data Compression Library "implode" stream,
 * header included, so no codec is introduced here.
 *
 * The container states no method number anywhere. The reference reader
 * derives one the same way this reader does: an uncompressed size of 0 means
 * the stream is stored verbatim, anything else means DCL implode. Those two
 * derived values are what land in member.method.
 *
 * The magic is only two bytes, which on its own says nothing at all. What
 * makes detection safe is that every record states its own stream size, so
 * the record chain must tile the file exactly: record, stream, record,
 * stream, landing precisely on EOF. A partial record at the end, or a chain
 * that overshoots, is a rejection.
 */

#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/formats/installer/qip1/xx_qip1.h"
#include "../../common/xx_format_options.h"

#include "xxfclib/algo/store/xx_store.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/strings/xx_string.h"
#include "xxfclib/algo/dcl/xx_dcl.h"

#include <stdio.h>
#include "xxfclib/data/xx_data.h"

#define XX_QIP1_COPY_CHUNK (64 * 1024)

typedef struct xx_qip1_member_s {
    char *name;
    int64_t header_offset;
    int64_t header_size;
    int64_t data_offset;
    int64_t compressed_size;
    int64_t uncompressed_size;
    uint32_t method;
    uint64_t timestamp;
    bool is_folder;
} xx_qip1_member;

typedef struct xx_qip1_stream_s {
    xx_qip1_member *items;
    size_t count;
    size_t index;
    int64_t archive_size;
} xx_qip1_stream;

static void xx_qip1_vtable_destroy(Abstractformat *self);

/* ------------------------------------------------------------- helpers -- */

static bool xx_qip1_read_at(Abstractformat *self, int64_t offset, uint8_t *buffer, size_t size)
{
    return xx_format_read_exact_abs(self ? self->device : NULL, offset, buffer, size, SIZE_MAX);
}

static bool xx_qip1_range_within(int64_t total, int64_t offset, int64_t size)
{
    return offset >= 0 && size >= 0 && offset <= total && size <= total - offset;
}

/* Refuse anything that would escape the extraction directory. */
static bool xx_qip1_path_safe(const char *name)
{
    return xx_archive_name_policy_ok(name, XX_NAME_LEGACY_SLASH_PARENT);
}

static void xx_qip1_stream_free(void *pointer)
{
    XX_ARCHIVE_STREAM_FREE_BODY(xx_qip1_stream)
}

/* Append a member, taking ownership of @p name. */
static bool xx_qip1_add(xx_qip1_stream *stream, const xx_qip1_member *member)
{
    xx_qip1_member *grown = (xx_qip1_member *)xx_mem_realloc(stream->items, sizeof(*grown) * (stream->count + 1U));

    if (!grown) return false;
    stream->items = grown;
    stream->items[stream->count++] = *member;
    return true;
}

#define XX_QIP1_RECORD_SIZE 32
#define XX_QIP1_MAGIC 0x4451U /* 'Q','D' */
#define XX_QIP1_NAME_SIZE 13
#define XX_QIP1_MAX_MEMBERS 100000
#define XX_QIP1_MAX_UNCOMPRESSED 0x40000000
#define XX_QIP1_MAX_DECODED (256 * 1024 * 1024)
#define XX_QIP1_METHOD_STORE 0U
#define XX_QIP1_METHOD_DCL 1U

/* Forward declarations: the parse and the decode
 * call into each other's helpers. */
static bool xx_qip1_name_valid(const char *name);
static xx_qip1_stream *xx_qip1_parse(Abstractformat *self, xx_pd_struct *pd);
static bool xx_qip1_decode(Abstractformat *self, const xx_qip1_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd);

/* 1 GB sanity cap on the stated uncompressed size, as in the reference. */

/* DOS 8.3 names: printable ASCII only, and none of the characters a path
 * cannot carry. The format genuinely permits 0x20 (space) inside a name, so
 * only bytes below 0x20 and above 0x7E are refused. */
static bool xx_qip1_name_valid(const char *name)
{
    size_t index;

    if (!name || !name[0]) return false;
    for (index = 0U; name[index] != '\0'; ++index) {
        uint8_t byte = (uint8_t)name[index];

        if (byte < 0x20U || byte > 0x7EU) return false;
        if (byte == '"' || byte == '*' || byte == '<' || byte == '>' || byte == '?' || byte == '|' || byte == ':' || byte == '\\' || byte == '/') {
            return false;
        }
    }
    return true;
}

static xx_qip1_stream *xx_qip1_parse(Abstractformat *self, xx_pd_struct *pd)
{
    xx_qip1_stream *stream = NULL;
    uint8_t record[XX_QIP1_RECORD_SIZE];
    char name[XX_QIP1_NAME_SIZE];
    int64_t total;
    int64_t span;
    int64_t offset = 0;

    if (!self || !self->device || self->base_address < 0) return NULL;
    total = xx_io_total_size(self->device);
    if (total < self->base_address) return NULL;
    span = total - self->base_address;
    /* One record plus the smallest stream a DCL codec header can occupy. */
    if (span < XX_QIP1_RECORD_SIZE + 2) return NULL;

    stream = (xx_qip1_stream *)xx_mem_alloc(sizeof(*stream));
    if (!stream) return NULL;
    xx_mem_zero(stream, sizeof(*stream));

    while (offset < span) {
        xx_qip1_member member;
        int64_t compressed_size;
        int64_t uncompressed_size;
        int64_t data_offset;
        uint16_t sequence;
        size_t index;

        if (pd && xx_pd_is_stopped(pd)) goto fail;
        if (stream->count >= (size_t)XX_QIP1_MAX_MEMBERS) goto fail;
        /* A partial record at the end means the chain does not tile the
         * file, which for a container with a 2-byte magic is reason enough
         * to say no. */
        if ((span - offset) < XX_QIP1_RECORD_SIZE) goto fail;
        if (!xx_qip1_read_at(self, self->base_address + offset, record, (size_t)XX_QIP1_RECORD_SIZE)) {
            goto fail;
        }

        /* Two magic bytes alone are near-worthless; it is the chain below
         * that carries the detection. */
        if (xx_data_get_u16(record, 2, 0, false) != XX_QIP1_MAGIC) goto fail;
        /* Zero in every record of the corpus, and the cheapest extra bit of
         * signal the record offers. */
        if (xx_data_get_u16(record + 2, 2, 0, false) != 0U) goto fail;

        compressed_size = (int64_t)(int32_t)xx_data_get_u32(record + 4, 4, 0, false);
        sequence = xx_data_get_u16(record + 8, 2, 0, false);
        uncompressed_size = (int64_t)(int32_t)xx_data_get_u32(record + 15, 4, 0, false);
        if (compressed_size < 0 || uncompressed_size < 0 || uncompressed_size > XX_QIP1_MAX_UNCOMPRESSED) {
            goto fail;
        }
        /* Only the first record's sequence number is fixed by the format;
         * the rest simply count up, and nothing downstream depends on them.
         * The leading 1 is a real constraint on the first record, so it is
         * part of the detection. */
        if (stream->count == 0U && sequence != 1U) goto fail;
        if (sequence == 0U) goto fail;

        for (index = 0U; index < (size_t)XX_QIP1_NAME_SIZE; ++index) {
            name[index] = (char)record[19 + index];
        }
        /* The writer forces the last byte to NUL, so a name is at most 12
         * characters and is always terminated. */
        name[XX_QIP1_NAME_SIZE - 1] = '\0';
        if (!xx_qip1_name_valid(name)) goto fail;

        data_offset = offset + XX_QIP1_RECORD_SIZE;
        if (!xx_qip1_range_within(span, data_offset, compressed_size)) {
            goto fail;
        }
        /* Both sizes are stated, so an empty member would mean an empty DCL
         * stream, which cannot exist: the 2-byte codec header alone is
         * bigger. */
        if (compressed_size < 2) goto fail;

        xx_mem_zero(&member, sizeof(member));
        member.name = xx_str_dup(name);
        if (!member.name) goto fail;
        member.header_offset = self->base_address + offset;
        member.header_size = XX_QIP1_RECORD_SIZE;
        member.data_offset = self->base_address + data_offset;
        member.compressed_size = compressed_size;
        if (uncompressed_size == 0) {
            /* The record states no method. A zero uncompressed size is how
             * this container spells "stored", and it then states no plain
             * length either, so the stream's own length is it. */
            member.method = XX_QIP1_METHOD_STORE;
            member.uncompressed_size = compressed_size;
        } else {
            member.method = XX_QIP1_METHOD_DCL;
            member.uncompressed_size = uncompressed_size;
        }
        /* Raw MS-DOS time and date, packed time | (date << 16); there is no
         * CRC anywhere in the record. */
        member.timestamp = (uint64_t)xx_data_get_u16(record + 11, 2, 0, false) | ((uint64_t)xx_data_get_u16(record + 13, 2, 0, false) << 16);
        member.is_folder = false;
        if (!xx_qip1_add(stream, &member)) {
            xx_str_free(member.name);
            goto fail;
        }

        offset = data_offset + compressed_size;
    }

    if (stream->count == 0U) goto fail;
    /* The whole defence against a false positive: the record chain must tile
     * the span exactly, landing on EOF. Without it any file whose first two
     * bytes are 'QD' is a candidate, so this must not be loosened into "the
     * chain fits inside the file". */
    if (offset != span) goto fail;
    if (pd && xx_pd_is_stopped(pd)) goto fail;

    stream->archive_size = span;
    return stream;

fail:
    xx_qip1_stream_free(stream);
    return NULL;
}

/* Refuse to allocate more than this for one member, whatever the record
 * claims: the uncompressed size is attacker-controlled. */

/* The container has no method field; parse derives these two from the
 * uncompressed size, so they are the only values that can appear here. */

static bool xx_qip1_decode(Abstractformat *self, const xx_qip1_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd)
{
    uint8_t *packed = NULL;
    uint8_t *plain = NULL;
    size_t written = 0U;

    *out = NULL;
    *out_size = 0U;
    if (!self || !member) return false;
    if (pd && xx_pd_is_stopped(pd)) return false;
    if (member->compressed_size <= 0 || member->uncompressed_size <= 0 || member->uncompressed_size > XX_QIP1_MAX_DECODED ||
        (uint64_t)member->compressed_size > (uint64_t)SIZE_MAX) {
        return false;
    }
    /* Any method but the two parse can produce would mean a reader change
     * that forgot this switch; treating it as stored would hand the caller
     * compressed bytes dressed up as data. */
    if (member->method != XX_QIP1_METHOD_STORE && member->method != XX_QIP1_METHOD_DCL) {
        return false;
    }

    packed = (uint8_t *)xx_mem_alloc((size_t)member->compressed_size);
    if (!packed) return false;
    if (!xx_qip1_read_at(self, member->data_offset, packed, (size_t)member->compressed_size)) {
        xx_mem_free(packed);
        return false;
    }
    if (pd && xx_pd_is_stopped(pd)) {
        xx_mem_free(packed);
        return false;
    }

    plain = (uint8_t *)xx_mem_alloc((size_t)member->uncompressed_size);
    if (!plain) {
        xx_mem_free(packed);
        return false;
    }

    if (member->method == XX_QIP1_METHOD_STORE) {
        size_t index;
        /* parse sets uncompressed_size = compressed_size for a stored
         * member, so this is a straight copy of the whole stream. */
        for (index = 0U; index < (size_t)member->uncompressed_size; ++index) {
            plain[index] = packed[index];
        }
        written = (size_t)member->uncompressed_size;
    } else if (!xx_dcl_decode_memory(packed, (size_t)member->compressed_size, plain, (size_t)member->uncompressed_size, &written)) {
        written = 0U;
        xx_mem_free(packed);
        xx_mem_free(plain);
        return false;
    }
    xx_mem_free(packed);

    /* A short decode reported as success is the one failure a caller cannot
     * detect, so the decoded length must match the record exactly. */
    if (written != (size_t)member->uncompressed_size) {
        xx_mem_free(plain);
        return false;
    }
    *out = plain;
    *out_size = written;
    return true;
}

/* ---------------------------------------------------------- lifecycle --- */

void xx_qip1_init(xx_qip1 *archive, xx_io_device *device, int64_t base_address)
XX_ARCHIVE_INIT_BODY(archive, device, base_address, XX_ENDIAN_LITTLE, XX_FILE_TYPE_QIP1,
    "application/x-qip", "qip", xx_qip1, archive->format.destroy = xx_qip1_vtable_destroy;)

xx_qip1 *xx_qip1_create(xx_io_device *device, int64_t base_address)
{
    xx_qip1 *archive = (xx_qip1 *)xx_mem_alloc(sizeof(*archive));

    if (!archive) return NULL;
    xx_qip1_init(archive, device, base_address);
    return archive;
}

void xx_qip1_destroy(xx_qip1 *archive)
XX_ARCHIVE_DESTROY_BODY(archive)

void xx_qip1_free(xx_qip1 *archive)
{
    if (!archive) return;
    xx_qip1_destroy(archive);
    xx_mem_free(archive);
}

static void xx_qip1_vtable_destroy(Abstractformat *self)
{
    xx_qip1_destroy((xx_qip1 *)self);
}

/* -------------------------------------------------------------- format -- */

bool xx_qip1_check_is_valid(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_VALID_BODY(xx_qip1_stream, xx_qip1_parse, xx_qip1_stream_free)
}

bool xx_qip1_handle_base_info(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_HANDLE_BASE_BODY(xx_qip1, xx_qip1_stream, xx_qip1_parse, xx_qip1_stream_free)
}

int64_t xx_qip1_get_format_size(Abstractformat *self, xx_pd_struct *pd)
{
    return xx_archive_size_cached(self, pd, 0, true);
}

uint64_t xx_qip1_get_number_of_archive_records(Abstractformat *self, xx_pd_struct *pd)
{
    if (!self || (!self->base_info_handled && !xx_format_handle_base_info(self, pd))) {
        return 0U;
    }
    return self->is_valid ? ((xx_qip1 *)self)->number_of_records : 0U;
}

/* ------------------------------------------------------------- records -- */

static bool xx_qip1_set_record(xx_archive_record *record, const xx_qip1_member *member)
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

xx_archive_record_state *xx_qip1_create_archive_records_reading(Abstractformat *self, const xx_list_s *options, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_CREATE_BODY(xx_qip1_stream, xx_qip1_parse, xx_qip1_stream_free, xx_qip1_set_record)
}

const xx_archive_record *xx_qip1_get_current_archive_record(Abstractformat *self, xx_archive_record_state *state)
{
    return self && state && state->format == self && state->has_record ? &state->current_record : NULL;
}

bool xx_qip1_archive_record_move_to_next(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_NEXT_BODY(xx_qip1_stream, xx_qip1_set_record)
}

XX_ARCHIVE_DEFINE_DECODED_UNPACK_ADAPTERS(xx_qip1_unpack_current_archive_record_b14, xx_qip1_stream, xx_qip1_member, xx_qip1_decode, xx_qip1_path_safe)
bool xx_qip1_unpack_current_archive_record(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    return xx_archive_unpack_decoded_legacy(self, state, &xx_qip1_unpack_current_archive_record_b14_ops, pd);
}

void xx_qip1_free_archive_records_reading(Abstractformat *self, xx_archive_record_state *state)
{
    (void)self;
    xx_archive_record_state_free(state);
}
