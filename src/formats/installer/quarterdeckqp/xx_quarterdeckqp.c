/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Quarterdeck QP install packages (*.qip, *.qif).
 *
 *   file header, 0x10 bytes at offset 0:
 *     0x00  "QP", 2 bytes
 *     0x02  u16 LE member count (records of kind 0 only)
 *     0x04  u32 LE index size, in bytes
 *     0x08  u16 LE version; only 2 exists
 *     0x0a  6 bytes, zero in every known sample
 *
 *   index at 0x10, `index size` bytes, entries of a fixed 0x10 stride:
 *     0x00  u32 LE absolute offset of the member record it names
 *     0x04  char[12] member name, NUL padded; bytes after the first NUL are
 *           stale producer-buffer content and must be ignored
 *
 *   record chain, from 0x10 + index size to EOF. Every record opens with
 *   "QD" and a u16 LE kind.
 *
 *   kind 1, install-destination path, 0x0e bytes plus the path:
 *     0x00  "QD", u16 LE 1
 *     0x04  u32 LE length of the name blob that follows
 *     0x08  u16 LE sequence
 *     0x0a  u32 LE reserved
 *     0x0e  the NUL-terminated destination path
 *   A path record sets the install destination of the members after it. The
 *   reference extractor writes its output flat, so the path is not folded
 *   into the member name here either; the record is parsed, validated and
 *   stepped over.
 *
 *   kind 0, member, 0x24 bytes plus the stream:
 *     0x00  "QD", u16 LE 0
 *     0x04  u32 LE compressed size
 *     0x08  u16 LE sequence
 *     0x0a  u32 LE CRC-32 (EDB88320) of the UNPACKED member; compared after
 *           decode
 *     0x0e  u8  DOS attributes
 *     0x0f  u16 LE DOS time
 *     0x11  u16 LE DOS date
 *     0x13  u32 LE uncompressed size
 *     0x17  char[13] name, NUL padded. Thirteen, not twelve: a name that
 *           fills the whole 8.3 field ("PRINTMAN.EXE") puts its terminator
 *           in the last byte, so reading twelve would reject the record.
 *     0x24  the compressed stream
 *
 * The stream is a complete PKWARE DCL implode stream, its 2-byte prelude
 * (literal mode, dictionary bits) included, so no codec is introduced here.
 * The container names no method anywhere; this reader records the one method
 * the format has.
 *
 * "QP" is two bytes and worth nothing on its own. Detection rests on four
 * things together: the version word and the six zero bytes behind it, the
 * index size being exactly count * 0x10, every index entry naming the record
 * it points at in order, and the record chain landing precisely on EOF with
 * every counted member found.
 */

#include "../../xx_archive_reader_common.h"
#include "../../xx_archive_unpack_helpers.h"
#include "../../xx_archive_reader_templates.h"
#include "../../xx_archive_record_helpers.h"
#include "../../xx_archive_name_policy.h"
#include "../../xx_format_io_helpers.h"
#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/algo/crc/xx_crc.h"
#include "xxfclib/formats/installer/quarterdeckqp/xx_quarterdeckqp.h"
#include "../../common/xx_format_options.h"

#include "xxfclib/algo/store/xx_store.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/strings/xx_string.h"
#include "xxfclib/algo/dcl/xx_dcl.h"

#include <stdio.h>
#include "xxfclib/data/xx_data.h"

#define XX_QUARTERDECKQP_COPY_CHUNK (64 * 1024)

typedef struct xx_quarterdeckqp_member_s {
    char *name;
    int64_t header_offset;
    int64_t header_size;
    int64_t data_offset;
    int64_t compressed_size;
    int64_t uncompressed_size;
    uint32_t method;
    uint32_t crc32; /* member record +0x0a */
    uint64_t timestamp;
    bool is_folder;
} xx_quarterdeckqp_member;

typedef struct xx_quarterdeckqp_stream_s {
    xx_quarterdeckqp_member *items;
    size_t count;
    size_t index;
    int64_t archive_size;
} xx_quarterdeckqp_stream;

static void xx_quarterdeckqp_vtable_destroy(Abstractformat *self);

/* ------------------------------------------------------------- helpers -- */

static bool xx_quarterdeckqp_read_at(Abstractformat *self, int64_t offset, uint8_t *buffer, size_t size)
{
    return xx_format_read_exact_abs(self ? self->device : NULL, offset, buffer, size, SIZE_MAX);
}

static bool xx_quarterdeckqp_range_within(int64_t total, int64_t offset, int64_t size)
{
    return offset >= 0 && size >= 0 && offset <= total && size <= total - offset;
}

/* Refuse anything that would escape the extraction directory. */
static bool xx_quarterdeckqp_path_safe(const char *name)
{
    return xx_archive_name_policy_ok(name, XX_NAME_LEGACY_SLASH_PARENT);
}

static void xx_quarterdeckqp_stream_free(void *pointer)
{
    XX_ARCHIVE_STREAM_FREE_BODY(xx_quarterdeckqp_stream)
}

/* Append a member, taking ownership of @p name. */
static bool xx_quarterdeckqp_add(xx_quarterdeckqp_stream *stream, const xx_quarterdeckqp_member *member)
{
    xx_quarterdeckqp_member *grown = (xx_quarterdeckqp_member *)xx_mem_realloc(stream->items, sizeof(*grown) * (stream->count + 1U));

    if (!grown) return false;
    stream->items = grown;
    stream->items[stream->count++] = *member;
    return true;
}

#define XX_QUARTERDECKQP_HEADER_SIZE 0x10
#define XX_QUARTERDECKQP_INDEX_ENTRY_SIZE 0x10
#define XX_QUARTERDECKQP_INDEX_NAME_SIZE 12
#define XX_QUARTERDECKQP_VERSION_2 2U
#define XX_QUARTERDECKQP_RECORD_MAGIC_SIZE 4
#define XX_QUARTERDECKQP_RECORD_FILE 0U
#define XX_QUARTERDECKQP_RECORD_PATH 1U
#define XX_QUARTERDECKQP_FILE_HEADER_SIZE 0x24
#define XX_QUARTERDECKQP_FILE_NAME_OFFSET 0x17
#define XX_QUARTERDECKQP_FILE_NAME_FIELD 13
#define XX_QUARTERDECKQP_PATH_HEADER_SIZE 0x0e
#define XX_QUARTERDECKQP_PATH_NAME_MAX 256
#define XX_QUARTERDECKQP_MAX_MEMBERS 65535
#define XX_QUARTERDECKQP_MAX_UNCOMPRESSED 0x10000000
#define XX_QUARTERDECKQP_MIN_PAYLOAD_SIZE 3
#define XX_QUARTERDECKQP_DCL_MAX_LITERAL_MODE 1U
#define XX_QUARTERDECKQP_DCL_MIN_DICT_BITS 4U
#define XX_QUARTERDECKQP_DCL_MAX_DICT_BITS 6U
#define XX_QUARTERDECKQP_MAX_DECODED (256 * 1024 * 1024)
#define XX_QUARTERDECKQP_METHOD_DCL 1U

/* Forward declarations: the parse and the decode
 * call into each other's helpers. */
static size_t xx_quarterdeckqp_field_length(const uint8_t *field, size_t width);
static bool xx_quarterdeckqp_name_valid(const uint8_t *name, size_t length);
static xx_quarterdeckqp_stream *xx_quarterdeckqp_parse(Abstractformat *self, xx_pd_struct *pd);
static bool xx_quarterdeckqp_decode(Abstractformat *self, const xx_quarterdeckqp_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd);

/* 8.3 plus the terminator: a twelve-character name puts its NUL in the
 * thirteenth byte, so the field must be read at its full width. */
/* The count field is a u16, so this is the format's own ceiling. */
/* Literal mode byte, dictionary-bits byte, and at least one coded byte. */

/* Length of a fixed-width NUL-padded field: the value is everything up to
 * the first terminator, and whatever follows it is stale producer-buffer
 * content (index entries carry visible garbage there). */
static size_t xx_quarterdeckqp_field_length(const uint8_t *field, size_t width)
{
    size_t length = 0U;

    while (length < width && field[length] != 0U) ++length;
    return length;
}

/* DOS 8.3 member names: printable ASCII, and none of the separators that
 * would turn a name into a path. The format genuinely allows a space inside
 * a name, so only bytes below 0x20 and above 0x7E are refused. */
static bool xx_quarterdeckqp_name_valid(const uint8_t *name, size_t length)
{
    size_t index;

    if (length == 0U || length > 12U) return false;
    for (index = 0U; index < length; ++index) {
        if (name[index] < 0x20U || name[index] > 0x7EU) return false;
        if (name[index] == '/' || name[index] == '\\' || name[index] == ':') {
            return false;
        }
    }
    return true;
}

static xx_quarterdeckqp_stream *xx_quarterdeckqp_parse(Abstractformat *self, xx_pd_struct *pd)
{
    static const uint8_t file_magic[2] = {'Q', 'P'};
    static const uint8_t record_magic[2] = {'Q', 'D'};
    xx_quarterdeckqp_stream *stream = NULL;
    uint8_t header[XX_QUARTERDECKQP_HEADER_SIZE];
    uint8_t record[XX_QUARTERDECKQP_FILE_HEADER_SIZE];
    uint8_t index_entry[XX_QUARTERDECKQP_INDEX_ENTRY_SIZE];
    uint8_t path_field[XX_QUARTERDECKQP_PATH_NAME_MAX];
    uint8_t prelude[2];
    int64_t total;
    int64_t span;
    int64_t count;
    int64_t index_size;
    int64_t offset;
    size_t cursor;

    if (!self || !self->device || self->base_address < 0) return NULL;
    total = xx_io_total_size(self->device);
    if (total < self->base_address) return NULL;
    span = total - self->base_address;
    if (span < XX_QUARTERDECKQP_HEADER_SIZE + XX_QUARTERDECKQP_INDEX_ENTRY_SIZE + XX_QUARTERDECKQP_FILE_HEADER_SIZE + XX_QUARTERDECKQP_MIN_PAYLOAD_SIZE) {
        return NULL;
    }
    if (!xx_quarterdeckqp_read_at(self, self->base_address, header, sizeof(header))) {
        return NULL;
    }
    if (xx_rt_memcmp(header, file_magic, sizeof(file_magic)) != 0) return NULL;

    count = (int64_t)xx_data_get_u16(header + 2, 2, 0, false);
    index_size = (int64_t)xx_data_get_u32(header + 4, 4, 0, false);
    /* Only version 2 was ever shipped. */
    if (xx_data_get_u16(header + 8, 2, 0, false) != XX_QUARTERDECKQP_VERSION_2) {
        return NULL;
    }
    /* Together with the version word, these six zero bytes are what stops a
     * stray "QP" pair from matching; a two-byte magic decides nothing. */
    for (cursor = 10U; cursor < (size_t)XX_QUARTERDECKQP_HEADER_SIZE; ++cursor) {
        if (header[cursor] != 0U) return NULL;
    }
    if (count < 1 || count > XX_QUARTERDECKQP_MAX_MEMBERS) return NULL;
    /* Fixed stride, so the index size is fully determined by the count. */
    if (index_size != count * XX_QUARTERDECKQP_INDEX_ENTRY_SIZE) return NULL;
    if (!xx_quarterdeckqp_range_within(span, XX_QUARTERDECKQP_HEADER_SIZE, index_size)) {
        return NULL;
    }

    stream = (xx_quarterdeckqp_stream *)xx_mem_alloc(sizeof(*stream));
    if (!stream) return NULL;
    xx_mem_zero(stream, sizeof(*stream));

    offset = XX_QUARTERDECKQP_HEADER_SIZE + index_size;

    while (offset != span) {
        xx_quarterdeckqp_member member;
        char *name;
        uint16_t kind;
        int64_t compressed_size;
        int64_t uncompressed_size;
        int64_t data_offset;
        int64_t name_blob_size;
        int64_t index_offset;
        size_t name_length;
        size_t index_name_length;

        if (pd && xx_pd_is_stopped(pd)) goto fail;
        if (!xx_quarterdeckqp_range_within(span, offset, XX_QUARTERDECKQP_RECORD_MAGIC_SIZE)) {
            goto fail;
        }
        if (!xx_quarterdeckqp_read_at(self, self->base_address + offset, record, XX_QUARTERDECKQP_RECORD_MAGIC_SIZE)) {
            goto fail;
        }
        /* Every record in the chain must be a "QD" record: anything else
         * means the previous record's size was wrong, which for this format
         * is a rejection rather than a place to resynchronise. */
        if (xx_rt_memcmp(record, record_magic, sizeof(record_magic)) != 0) {
            goto fail;
        }
        kind = xx_data_get_u16(record + 2, 2, 0, false);

        if (kind == XX_QUARTERDECKQP_RECORD_PATH) {
            if (!xx_quarterdeckqp_range_within(span, offset, XX_QUARTERDECKQP_PATH_HEADER_SIZE)) {
                goto fail;
            }
            if (!xx_quarterdeckqp_read_at(self, self->base_address + offset, record, XX_QUARTERDECKQP_PATH_HEADER_SIZE)) {
                goto fail;
            }
            name_blob_size = (int64_t)xx_data_get_u32(record + 4, 4, 0, false);
            if (name_blob_size < 1 || name_blob_size > XX_QUARTERDECKQP_PATH_NAME_MAX) {
                goto fail;
            }
            if (!xx_quarterdeckqp_range_within(span, offset + XX_QUARTERDECKQP_PATH_HEADER_SIZE, name_blob_size)) {
                goto fail;
            }
            if (!xx_quarterdeckqp_read_at(self, self->base_address + offset + XX_QUARTERDECKQP_PATH_HEADER_SIZE, path_field, (size_t)name_blob_size)) {
                goto fail;
            }
            name_length = xx_quarterdeckqp_field_length(path_field, (size_t)name_blob_size);
            for (cursor = 0U; cursor < name_length; ++cursor) {
                /* A path record is a DOS destination directory; a byte
                 * outside printable ASCII means this is not one. */
                if (path_field[cursor] < 0x20U || path_field[cursor] > 0x7EU) {
                    goto fail;
                }
            }
            /* The install destination is metadata, not part of a member
             * name - the reference extractor writes its output flat - so
             * the record is validated and stepped over. */
            offset += XX_QUARTERDECKQP_PATH_HEADER_SIZE + name_blob_size;
            continue;
        }
        if (kind != XX_QUARTERDECKQP_RECORD_FILE) goto fail;

        /* More member records than the header counted: the two halves of
         * the container disagree, so neither can be trusted. */
        if ((int64_t)stream->count >= count) goto fail;
        if (!xx_quarterdeckqp_range_within(span, offset, XX_QUARTERDECKQP_FILE_HEADER_SIZE)) {
            goto fail;
        }
        if (!xx_quarterdeckqp_read_at(self, self->base_address + offset, record, XX_QUARTERDECKQP_FILE_HEADER_SIZE)) {
            goto fail;
        }

        compressed_size = (int64_t)xx_data_get_u32(record + 4, 4, 0, false);
        uncompressed_size = (int64_t)xx_data_get_u32(record + 0x13, 4, 0, false);
        data_offset = offset + XX_QUARTERDECKQP_FILE_HEADER_SIZE;

        name_length = xx_quarterdeckqp_field_length(record + XX_QUARTERDECKQP_FILE_NAME_OFFSET, (size_t)XX_QUARTERDECKQP_FILE_NAME_FIELD);
        if (!xx_quarterdeckqp_name_valid(record + XX_QUARTERDECKQP_FILE_NAME_OFFSET, name_length)) {
            goto fail;
        }

        /* Below the DCL prelude there is no stream at all. */
        if (compressed_size < XX_QUARTERDECKQP_MIN_PAYLOAD_SIZE) goto fail;
        if (uncompressed_size <= 0 || uncompressed_size > XX_QUARTERDECKQP_MAX_UNCOMPRESSED) {
            goto fail;
        }
        if (!xx_quarterdeckqp_range_within(span, data_offset, compressed_size)) {
            goto fail;
        }

        /* The container states no method, so the stream's own prelude -
         * literal mode 0..1, dictionary bits 4..6 - is the only place the
         * payload encoding is ever asserted. Dropping this check would let
         * any two bytes pass as an imploded stream. */
        if (!xx_quarterdeckqp_read_at(self, self->base_address + data_offset, prelude, sizeof(prelude))) {
            goto fail;
        }
        if (prelude[0] > XX_QUARTERDECKQP_DCL_MAX_LITERAL_MODE) goto fail;
        if (prelude[1] < XX_QUARTERDECKQP_DCL_MIN_DICT_BITS || prelude[1] > XX_QUARTERDECKQP_DCL_MAX_DICT_BITS) {
            goto fail;
        }

        /* Every index entry must name the record it points at, in order.
         * This is the check that ties the header half of the container to
         * the record chain; without it the index is decoration. */
        if (!xx_quarterdeckqp_read_at(self, self->base_address + XX_QUARTERDECKQP_HEADER_SIZE + (int64_t)stream->count * XX_QUARTERDECKQP_INDEX_ENTRY_SIZE, index_entry,
                                      sizeof(index_entry))) {
            goto fail;
        }
        index_offset = (int64_t)xx_data_get_u32(index_entry, 4, 0, false);
        if (index_offset != offset) goto fail;
        index_name_length = xx_quarterdeckqp_field_length(index_entry + 4, (size_t)XX_QUARTERDECKQP_INDEX_NAME_SIZE);
        if (index_name_length != name_length) goto fail;
        if (xx_rt_memcmp(index_entry + 4, record + XX_QUARTERDECKQP_FILE_NAME_OFFSET, name_length) != 0) {
            goto fail;
        }

        name = (char *)xx_mem_alloc(name_length + 1U);
        if (!name) goto fail;
        for (cursor = 0U; cursor < name_length; ++cursor) {
            name[cursor] = (char)record[XX_QUARTERDECKQP_FILE_NAME_OFFSET + cursor];
        }
        name[name_length] = '\0';
        if (!xx_quarterdeckqp_path_safe(name)) {
            xx_str_free(name);
            goto fail;
        }

        xx_mem_zero(&member, sizeof(member));
        member.name = name;
        member.header_offset = self->base_address + offset;
        member.header_size = XX_QUARTERDECKQP_FILE_HEADER_SIZE;
        member.data_offset = self->base_address + data_offset;
        member.compressed_size = compressed_size;
        member.uncompressed_size = uncompressed_size;
        member.method = XX_QUARTERDECKQP_METHOD_DCL;
        member.crc32 = xx_data_get_u32(record + 0x0a, 4, 0, false);
        /* DOS date in the high half, DOS time in the low half, exactly as
         * the record stores the two words. */
        member.timestamp = ((uint64_t)xx_data_get_u16(record + 0x11, 2, 0, false) << 16) | (uint64_t)xx_data_get_u16(record + 0x0f, 2, 0, false);
        member.is_folder = false;
        if (!xx_quarterdeckqp_add(stream, &member)) {
            xx_str_free(name);
            goto fail;
        }

        offset = data_offset + compressed_size;
    }

    if (pd && xx_pd_is_stopped(pd)) goto fail;
    /* The chain carries no terminator record: it ends by landing exactly on
     * EOF with every counted member found. Relaxing either half - accepting
     * trailing bytes, or fewer members than the header claims - is what
     * would turn this reader into a two-byte magic match. */
    if (offset != span) goto fail;
    if ((int64_t)stream->count != count) goto fail;

    stream->archive_size = span;
    return stream;

fail:
    xx_quarterdeckqp_stream_free(stream);
    return NULL;
}

/* The uncompressed size is attacker-controlled; refuse rather than attempt
 * an allocation the record merely claims to need. */

/* The container carries no method field. Every member is a DCL implode
 * stream, and parse proves it by checking the stream prelude, so this is the
 * single value that can reach the switch below. */

static bool xx_quarterdeckqp_decode_raw(Abstractformat *self, const xx_quarterdeckqp_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd)
{
    uint8_t *packed = NULL;
    uint8_t *plain = NULL;
    size_t written = 0U;

    *out = NULL;
    *out_size = 0U;
    if (!self || !member) return false;
    if (pd && xx_pd_is_stopped(pd)) return false;
    /* A method this reader does not implement must fail here: silently
     * treating it as stored would hand back compressed bytes dressed up as
     * data, which the caller has no way to notice. */
    if (member->method != XX_QUARTERDECKQP_METHOD_DCL) return false;
    if (member->compressed_size <= 0 || member->uncompressed_size <= 0 || member->uncompressed_size > XX_QUARTERDECKQP_MAX_DECODED ||
        (uint64_t)member->compressed_size > (uint64_t)SIZE_MAX) {
        return false;
    }

    packed = (uint8_t *)xx_mem_alloc((size_t)member->compressed_size);
    if (!packed) return false;
    if (!xx_quarterdeckqp_read_at(self, member->data_offset, packed, (size_t)member->compressed_size)) {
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
    if (!xx_dcl_decode_memory(packed, (size_t)member->compressed_size, plain, (size_t)member->uncompressed_size, &written)) {
        xx_mem_free(packed);
        xx_mem_free(plain);
        return false;
    }
    xx_mem_free(packed);

    /* Exactly the recorded length or nothing: a short decode reported as
     * success is the one failure mode a caller cannot detect. */
    if (written != (size_t)member->uncompressed_size) {
        xx_mem_free(plain);
        return false;
    }
    *out = plain;
    *out_size = written;
    return true;
}

/* Decode, then compare the record's CRC-32 at +0x0a (zlib, start 0) with the
 * unpacked member. Measured on the corpus: every member of every intact
 * package matches. The Qt reader publishes the same field as the member's
 * result CRC. */
static bool xx_quarterdeckqp_decode(Abstractformat *self, const xx_quarterdeckqp_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd)
{
    if (!xx_quarterdeckqp_decode_raw(self, member, out, out_size, pd)) return false;
    if (xx_crc32_calc(0U, *out, *out_size) != member->crc32) {
        xx_mem_free(*out);
        *out = NULL;
        *out_size = 0U;
        xx_pd_set_error(pd, XXFC_ERR_INVALID_ARG, "Quarterdeck QP member CRC-32 mismatch");
        return false;
    }
    return true;
}

/* ---------------------------------------------------------- lifecycle --- */

void xx_quarterdeckqp_init(xx_quarterdeckqp *archive, xx_io_device *device, int64_t base_address)
XX_ARCHIVE_INIT_BODY(archive, device, base_address, XX_ENDIAN_LITTLE, XX_FILE_TYPE_QUARTERDECKQP,
    "application/x-quarterdeck-qip", "qip", xx_quarterdeckqp, archive->format.destroy = xx_quarterdeckqp_vtable_destroy;)

xx_quarterdeckqp *xx_quarterdeckqp_create(xx_io_device *device, int64_t base_address)
XX_ARCHIVE_CREATE_EARLY_BODY(xx_quarterdeckqp, archive, xx_quarterdeckqp_init, device, base_address)

void xx_quarterdeckqp_destroy(xx_quarterdeckqp *archive)
XX_ARCHIVE_DESTROY_BODY(archive)

void xx_quarterdeckqp_free(xx_quarterdeckqp *archive)
{
    if (!archive) return;
    xx_quarterdeckqp_destroy(archive);
    xx_mem_free(archive);
}

static void xx_quarterdeckqp_vtable_destroy(Abstractformat *self)
{
    xx_quarterdeckqp_destroy((xx_quarterdeckqp *)self);
}

/* -------------------------------------------------------------- format -- */

bool xx_quarterdeckqp_check_is_valid(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_VALID_BODY(xx_quarterdeckqp_stream, xx_quarterdeckqp_parse, xx_quarterdeckqp_stream_free)
}

bool xx_quarterdeckqp_handle_base_info(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_HANDLE_BASE_BODY(xx_quarterdeckqp, xx_quarterdeckqp_stream, xx_quarterdeckqp_parse, xx_quarterdeckqp_stream_free)
}

int64_t xx_quarterdeckqp_get_format_size(Abstractformat *self, xx_pd_struct *pd)
{
    return xx_archive_size_cached(self, pd, 0, true);
}

uint64_t xx_quarterdeckqp_get_number_of_archive_records(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_COUNT_CACHED_BODY(self, pd, ((xx_quarterdeckqp *)self)->number_of_records, true)
}

/* ------------------------------------------------------------- records -- */

static bool xx_quarterdeckqp_set_record(xx_archive_record *record, const xx_quarterdeckqp_member *member)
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

xx_archive_record_state *xx_quarterdeckqp_create_archive_records_reading(Abstractformat *self, const xx_list_s *options, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_CREATE_BODY(xx_quarterdeckqp_stream, xx_quarterdeckqp_parse, xx_quarterdeckqp_stream_free, xx_quarterdeckqp_set_record)
}

const xx_archive_record *xx_quarterdeckqp_get_current_archive_record(Abstractformat *self, xx_archive_record_state *state)
{
    return self && state && state->format == self && state->has_record ? &state->current_record : NULL;
}

bool xx_quarterdeckqp_archive_record_move_to_next(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_NEXT_BODY(xx_quarterdeckqp_stream, xx_quarterdeckqp_set_record)
}

XX_ARCHIVE_DEFINE_DECODED_UNPACK_ADAPTERS(xx_quarterdeckqp_unpack, xx_quarterdeckqp_stream, xx_quarterdeckqp_member, xx_quarterdeckqp_decode, xx_quarterdeckqp_path_safe)
bool xx_quarterdeckqp_unpack_current_archive_record(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    return xx_archive_unpack_decoded_legacy(self, state, &xx_quarterdeckqp_unpack_ops, pd);
}

void xx_quarterdeckqp_free_archive_records_reading(Abstractformat *self, xx_archive_record_state *state)
{
    (void)self;
    xx_archive_record_state_free(state);
}
