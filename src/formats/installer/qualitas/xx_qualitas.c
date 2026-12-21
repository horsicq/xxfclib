/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Qualitas install disk images (*.1, *.2, *.3 - the extension is the disk
 * number).
 *
 *   header, 14 bytes at offset 0:
 *     0x00  4 bytes, not constrained
 *     0x04  u16 LE 0x000E  header size; the only fixed bytes in the format
 *     0x06  u16 LE directory size, in bytes, not counting this header
 *     0x08  2 bytes, not constrained
 *     0x0A  u16 LE number of files advertised by the directory
 *     0x0C  2 bytes, not constrained
 *
 *   directory at 0x0E, `directory size` bytes. Records are VARIABLE length:
 *   26 fixed bytes followed by a NUL-terminated name, so the next record
 *   starts after that NUL rather than at a fixed stride.
 *
 *   record, 26 bytes + name:
 *     0x00  i32 LE absolute file offset of the NEXT record
 *     0x04  2 bytes, unused
 *     0x06  i32 LE data offset, from the start of the file
 *     0x0A  u16 LE DOS time
 *     0x0C  u16 LE DOS date
 *     0x0E  i32 LE uncompressed size
 *     0x12  i32 LE compressed size, INCLUDING the 4 byte CRC word
 *     0x16  u16 LE DOS attributes
 *     0x18  u8  disk number - 1 means "the data is in this file"
 *     0x19  u8  method
 *     0x1A  name, NUL terminated, 1..255 bytes
 *
 *   member payload at `data offset`: a 4 byte CRC word, then the PKWARE DCL
 *   implode stream. The stream is therefore `compressed size - 4` bytes.
 *   The word is the zlib CRC-32 (u32 LE, start 0) of that COMPRESSED stream,
 *   not of the unpacked member; it is compared on extraction.
 *
 * There is no magic. Detection rests on three things working together: the
 * constant 0x000E header-size word, the directory arithmetic (every
 * advertised file must fit in the declared directory size), and above all
 * the self-chaining next-record field - each record states the absolute
 * offset of its successor, which must be exactly where the walk has arrived.
 *
 * Both method bytes seen in the corpus (0 and 1) carry a DCL stream; the
 * byte is not a codec selector. It is published unchanged so a listing shows
 * what the archive actually says, and the decode switch refuses anything
 * else rather than guessing.
 *
 * A disk-1 image legitimately carries directory records for members that
 * live on the later disks. Those records END the walk - they are not
 * malformed - which is why the disk-number and method tests break out of
 * the loop instead of failing the parse.
 */

#include "../../xx_archive_reader_common.h"
#include "../../xx_extract_names.h"
#include "../../xx_archive_unpack_helpers.h"
#include "../../xx_archive_reader_templates.h"
#include "../../xx_archive_record_helpers.h"
#include "../../xx_archive_name_policy.h"
#include "../../xx_archive_unique_names.h"
#include "../../xx_format_io_helpers.h"
#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/algo/crc/xx_crc.h"
#include "xxfclib/formats/installer/qualitas/xx_qualitas.h"
#include "../../common/xx_format_options.h"

#include "xxfclib/algo/store/xx_store.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/strings/xx_string.h"
#include "xxfclib/algo/dcl/xx_dcl.h"

#include <stdio.h>
#include "xxfclib/data/xx_data.h"

#define XX_QUALITAS_COPY_CHUNK (64 * 1024)

typedef struct xx_qualitas_member_s {
    char *name;
    int64_t header_offset;
    int64_t header_size;
    int64_t data_offset;
    int64_t compressed_size;
    int64_t uncompressed_size;
    uint32_t method;
    uint64_t timestamp;
    bool is_folder;
} xx_qualitas_member;

typedef struct xx_qualitas_stream_s {
    xx_qualitas_member *items;
    size_t count;
    size_t index;
    int64_t archive_size;
} xx_qualitas_stream;

static void xx_qualitas_vtable_destroy(Abstractformat *self);

/* ------------------------------------------------------------- helpers -- */

static bool xx_qualitas_read_at(Abstractformat *self, int64_t offset, uint8_t *buffer, size_t size)
{
    return xx_format_read_exact_abs(self ? self->device : NULL, offset, buffer, size, SIZE_MAX);
}

static bool xx_qualitas_range_within(int64_t total, int64_t offset, int64_t size)
{
    return offset >= 0 && size >= 0 && offset <= total && size <= total - offset;
}

/* Refuse anything that would escape the extraction directory. */
static bool xx_qualitas_path_safe(const char *name)
{
    return xx_archive_name_policy_ok(name, XX_NAME_LEGACY_SLASH_PARENT);
}

static void xx_qualitas_stream_free(void *pointer)
{
    XX_ARCHIVE_STREAM_FREE_BODY(xx_qualitas_stream)
}

/* Append a member, taking ownership of @p name. */
static bool xx_qualitas_add(xx_qualitas_stream *stream, const xx_qualitas_member *member)
{
    xx_qualitas_member *grown = (xx_qualitas_member *)xx_mem_realloc(stream->items, sizeof(*grown) * (stream->count + 1U));

    if (!grown) return false;
    stream->items = grown;
    stream->items[stream->count++] = *member;
    return true;
}

#define XX_QUALITAS_HEADER_SIZE 14
#define XX_QUALITAS_RECORD_SIZE 26
#define XX_QUALITAS_MIN_RECORD_TOTAL 28
#define XX_QUALITAS_HEADER_TAG 0x000EU
#define XX_QUALITAS_MAX_MEMBERS 65535
#define XX_QUALITAS_MAX_NAME 255
#define XX_QUALITAS_MIN_STREAM 5
#define XX_QUALITAS_CRC_SIZE 4
#define XX_QUALITAS_THIS_DISK 1U
#define XX_QUALITAS_METHOD_MAX 1U
#define XX_QUALITAS_MAX_DECODED (256 * 1024 * 1024)
#define XX_QUALITAS_MIN_DCL 3

/* Forward declarations: the parse and the decode
 * call into each other's helpers. */
static xx_qualitas_stream *xx_qualitas_parse(Abstractformat *self, xx_pd_struct *pd);
static bool xx_qualitas_decode(Abstractformat *self, const xx_qualitas_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd);

/* The reference detector budgets the 26 fixed bytes plus the shortest
 * possible name ("x" + NUL) for every advertised file. */
/* The count field is 16 bit; nothing larger can be expressed. */
/* Payload = the 4 byte CRC word + at least one implode byte. */
/* Disk 1 means "the data is in this file". */

static xx_qualitas_stream *xx_qualitas_parse(Abstractformat *self, xx_pd_struct *pd)
{
    xx_qualitas_stream *stream = NULL;
    uint8_t header[XX_QUALITAS_HEADER_SIZE];
    uint8_t *directory = NULL;
    int64_t total;
    int64_t span;
    int64_t directory_size;
    int64_t directory_end;
    int64_t count;
    int64_t index;
    int64_t position;
    int64_t archive_end;
    int64_t first_data_offset = -1;

    if (!self || !self->device || self->base_address < 0) return NULL;
    total = xx_io_total_size(self->device);
    if (total < self->base_address) return NULL;
    span = total - self->base_address;
    if (span < XX_QUALITAS_HEADER_SIZE + XX_QUALITAS_MIN_RECORD_TOTAL + XX_QUALITAS_MIN_STREAM) {
        return NULL;
    }
    if (!xx_qualitas_read_at(self, self->base_address, header, sizeof(header))) {
        return NULL;
    }

    /* There is no magic. This constant header-size word plus the directory
     * arithmetic below is the entire gate, so every one of these checks is
     * load bearing - dropping any of them makes this reader claim files it
     * has no business claiming. */
    if (xx_data_get_u16(header + 4, 2, 0, false) != XX_QUALITAS_HEADER_TAG) return NULL;

    directory_size = (int64_t)xx_data_get_u16(header + 6, 2, 0, false);
    if (directory_size == 0) return NULL;

    count = (int64_t)xx_data_get_u16(header + 10, 2, 0, false);
    if (count < 1 || count > XX_QUALITAS_MAX_MEMBERS) return NULL;
    /* Every advertised file must fit in the declared directory. */
    if (count * XX_QUALITAS_MIN_RECORD_TOTAL > directory_size) return NULL;

    directory_end = XX_QUALITAS_HEADER_SIZE + directory_size;
    if (!xx_qualitas_range_within(span, XX_QUALITAS_HEADER_SIZE, directory_size)) {
        return NULL;
    }

    /* The directory size is a u16, so this allocation is bounded at 64 KiB
     * by the field's own width. */
    directory = (uint8_t *)xx_mem_alloc((size_t)directory_size);
    if (!directory) return NULL;
    if (!xx_qualitas_read_at(self, self->base_address + XX_QUALITAS_HEADER_SIZE, directory, (size_t)directory_size)) {
        xx_mem_free(directory);
        return NULL;
    }

    stream = (xx_qualitas_stream *)xx_mem_alloc(sizeof(*stream));
    if (!stream) {
        xx_mem_free(directory);
        return NULL;
    }
    xx_mem_zero(stream, sizeof(*stream));

    archive_end = directory_end;
    position = 0;

    for (index = 0; index < count; ++index) {
        xx_qualitas_member member;
        const uint8_t *record;
        char *name;
        int64_t next_record;
        int64_t data_offset;
        int64_t uncompressed_size;
        int64_t compressed_size;
        int64_t name_start;
        int64_t name_end;
        int64_t name_length;
        int64_t cursor;
        uint16_t dos_time;
        uint16_t dos_date;
        uint8_t disk_number;
        uint8_t method;

        if (pd && xx_pd_is_stopped(pd)) goto fail;
        if (position + XX_QUALITAS_RECORD_SIZE > directory_size) break;

        record = directory + position;
        next_record = (int64_t)(int32_t)xx_data_get_u32(record + 0, 4, 0, false);
        data_offset = (int64_t)(int32_t)xx_data_get_u32(record + 6, 4, 0, false);
        dos_time = xx_data_get_u16(record + 10, 2, 0, false);
        dos_date = xx_data_get_u16(record + 12, 2, 0, false);
        uncompressed_size = (int64_t)(int32_t)xx_data_get_u32(record + 14, 4, 0, false);
        compressed_size = (int64_t)(int32_t)xx_data_get_u32(record + 18, 4, 0, false);
        disk_number = record[24];
        method = record[25];

        /* These END the walk rather than failing the parse: a disk-1 image
         * legitimately carries records for members stored on later disks,
         * and the reference extractor stops at the first one exactly here. */
        if (disk_number != XX_QUALITAS_THIS_DISK) break;
        if (method > XX_QUALITAS_METHOD_MAX) break;
        if (next_record < 0 || data_offset < 0 || uncompressed_size < 0 || compressed_size < XX_QUALITAS_MIN_STREAM) {
            break;
        }

        name_start = position + XX_QUALITAS_RECORD_SIZE;
        name_end = name_start;
        while (name_end < directory_size && directory[name_end] != 0U) {
            ++name_end;
        }
        /* An unterminated name means the directory is cut short, not that
         * the name runs to the end of it. */
        if (name_end >= directory_size) break;
        name_length = name_end - name_start;
        if (name_length == 0 || name_length > XX_QUALITAS_MAX_NAME) break;

        position = name_end + 1;
        /* THE check. Each record carries the absolute file offset of its
         * successor, which must be exactly where this walk has arrived. In a
         * format with no magic this self-chaining is what makes arbitrary
         * data fail; loosening it to a range test gives up the only strong
         * structural evidence the container offers. */
        if (next_record != XX_QUALITAS_HEADER_SIZE + position) goto fail;

        if (!xx_qualitas_range_within(span, data_offset, compressed_size)) {
            goto fail;
        }
        /* Payloads live behind the directory; one that points into the
         * directory is not this format. */
        if (data_offset < directory_end) goto fail;

        name = (char *)xx_mem_alloc((size_t)name_length + 1U);
        if (!name) goto fail;
        for (cursor = 0; cursor < name_length; ++cursor) {
            const uint8_t character = directory[name_start + cursor];
            /* The whole reference corpus uses plain DOS 8.3 identifiers. The
             * reference escapes anything else as %XX; this reader has no
             * escaping path, so a name outside printable ASCII - or carrying
             * a separator or DOS-reserved character - is rejected instead of
             * being folded onto some other member's output file. */
            if (character < 0x20U || character > 0x7EU || character == '/' || character == '\\' ||
                (!xx_extract_maps_names() && (character == ':' || character == '*' || character == '?' || character == '"' || character == '<' || character == '>' ||
                                            character == '|'))) {
                xx_str_free(name);
                goto fail;
            }
            name[cursor] = (char)character;
        }
        name[name_length] = '\0';
        if (!xx_qualitas_path_safe(name)) {
            xx_str_free(name);
            goto fail;
        }

        if (first_data_offset < 0) first_data_offset = data_offset;

        xx_mem_zero(&member, sizeof(member));
        member.name = name;
        member.header_offset = self->base_address + XX_QUALITAS_HEADER_SIZE + (name_start - XX_QUALITAS_RECORD_SIZE);
        member.header_size = XX_QUALITAS_RECORD_SIZE + name_length + 1;
        /* Point past the 4 byte CRC word so the published stream is the
         * implode data alone. */
        member.data_offset = self->base_address + data_offset + XX_QUALITAS_CRC_SIZE;
        member.compressed_size = compressed_size - XX_QUALITAS_CRC_SIZE;
        member.uncompressed_size = uncompressed_size;
        /* The container's own byte, unchanged: a listing should show what
         * the archive says, and the mapping belongs in decode. */
        member.method = (uint32_t)method;
        member.timestamp = ((uint64_t)dos_date << 16) | (uint64_t)dos_time;
        if (!xx_qualitas_add(stream, &member)) {
            xx_str_free(name);
            goto fail;
        }

        if (data_offset + compressed_size > archive_end) {
            archive_end = data_offset + compressed_size;
        }
    }

    xx_mem_free(directory);
    directory = NULL;

    if (stream->count == 0U) goto fail;
    /* The first member must start right behind the directory. On a
     * headerless container this adjacency is the structural check that stops
     * arbitrary data from parsing as an archive. */
    if (first_data_offset != directory_end) goto fail;
    /* One disk can carry a file name twice with different contents (386MAX
     * disk 1 has two MAXIMIZE.EXE, two README and two DOSHELP.ADD).  The
     * later one becomes "MAXIMIZE_2.EXE" / "README_2" instead of replacing
     * the earlier one in the output folder. */
    if (!xx_archive_unique_names(stream->items, stream->count, sizeof(stream->items[0]), offsetof(xx_qualitas_member, name))) goto fail;
    stream->archive_size = (archive_end < span) ? archive_end : span;
    return stream;

fail:
    xx_mem_free(directory);
    xx_qualitas_stream_free(stream);
    return NULL;
}

/* Not a codec selector: every member is PKWARE DCL implode, and both bytes
 * the corpus uses are accepted. Any other value is refused rather than
 * assumed to be stored - that assumption produces garbage that looks like
 * data. */
/* The uncompressed size is an attacker-controlled i32 in the directory:
 * refuse rather than attempt the allocation it claims to need. */
/* A DCL stream is two header bytes plus at least one token byte. */

static bool xx_qualitas_decode(Abstractformat *self, const xx_qualitas_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd)
{
    uint8_t *packed = NULL;
    uint8_t *plain = NULL;
    size_t written = 0U;
    size_t produced = 0U;

    *out = NULL;
    *out_size = 0U;
    if (!self || !member) return false;
    /* The method is unsigned, so only the upper bound needs testing. */
    if (member->method > XX_QUALITAS_METHOD_MAX) return false;
    if (member->compressed_size < XX_QUALITAS_MIN_DCL || member->uncompressed_size < 0) {
        return false;
    }
    if (member->uncompressed_size > (int64_t)XX_QUALITAS_MAX_DECODED || member->compressed_size > (int64_t)XX_QUALITAS_MAX_DECODED) {
        return false;
    }
    if ((uint64_t)member->compressed_size > (uint64_t)SIZE_MAX) return false;
    if (pd && xx_pd_is_stopped(pd)) return false;

    /* data_offset already points past the 4 byte CRC word, so these are the
     * implode bytes and nothing else. */
    packed = (uint8_t *)xx_mem_alloc((size_t)member->compressed_size);
    if (!packed) return false;
    if (!xx_qualitas_read_at(self, member->data_offset, packed, (size_t)member->compressed_size)) {
        xx_mem_free(packed);
        return false;
    }
    if (pd && xx_pd_is_stopped(pd)) {
        xx_mem_free(packed);
        return false;
    }
    /* The CRC word in front of the stream. Measured: on all 265 members of
     * the corpus (both method bytes) it is the zlib CRC-32 of the implode
     * bytes that follow it. It covers packed bytes, so it is settled before
     * the decoder runs. parse placed data_offset four bytes past the word. */
    {
        uint8_t word[XX_QUALITAS_CRC_SIZE];

        if (!xx_qualitas_read_at(self, member->data_offset - XX_QUALITAS_CRC_SIZE, word, sizeof(word))) {
            xx_mem_free(packed);
            return false;
        }
        if (xx_crc32_calc(0U, packed, (size_t)member->compressed_size) != xx_data_get_u32(word, 4, 0, false)) {
            xx_mem_free(packed);
            xx_pd_set_error(pd, XXFC_ERR_INVALID_ARG, "Qualitas member CRC-32 mismatch");
            return false;
        }
    }

    /* xx_dcl_decode_memory refuses a zero capacity, so a member that really
     * is empty is verified by measuring it: the stream must still reach its
     * end marker, it just may not emit a byte. */
    if (member->uncompressed_size == 0) {
        if (!xx_dcl_scan_memory(packed, (size_t)member->compressed_size, 1U, NULL, &produced) || produced != 0U) {
            xx_mem_free(packed);
            return false;
        }
        xx_mem_free(packed);
        plain = (uint8_t *)xx_mem_alloc(1U);
        if (!plain) return false;
        *out = plain;
        *out_size = 0U;
        return true;
    }

    plain = (uint8_t *)xx_mem_alloc((size_t)member->uncompressed_size);
    if (!plain) {
        xx_mem_free(packed);
        return false;
    }
    if (!xx_dcl_decode_memory(packed, (size_t)member->compressed_size, plain, (size_t)member->uncompressed_size, &written)) {
        xx_mem_free(plain);
        xx_mem_free(packed);
        return false;
    }
    xx_mem_free(packed);
    /* Exactly the recorded length or nothing: a partially decoded member
     * reported as success is the one failure a caller cannot detect. */
    if (written != (size_t)member->uncompressed_size) {
        xx_mem_free(plain);
        return false;
    }
    *out = plain;
    *out_size = written;
    return true;
}

/* ---------------------------------------------------------- lifecycle --- */

void xx_qualitas_init(xx_qualitas *archive, xx_io_device *device, int64_t base_address)
XX_ARCHIVE_INIT_BODY(archive, device, base_address, XX_ENDIAN_LITTLE, XX_FILE_TYPE_QUALITAS,
    "application/x-qualitas", "1", xx_qualitas, archive->format.destroy = xx_qualitas_vtable_destroy;)

xx_qualitas *xx_qualitas_create(xx_io_device *device, int64_t base_address)
XX_ARCHIVE_CREATE_EARLY_BODY(xx_qualitas, archive, xx_qualitas_init, device, base_address)

void xx_qualitas_destroy(xx_qualitas *archive)
XX_ARCHIVE_DESTROY_BODY(archive)

void xx_qualitas_free(xx_qualitas *archive)
{
    if (!archive) return;
    xx_qualitas_destroy(archive);
    xx_mem_free(archive);
}

static void xx_qualitas_vtable_destroy(Abstractformat *self)
{
    xx_qualitas_destroy((xx_qualitas *)self);
}

/* -------------------------------------------------------------- format -- */

bool xx_qualitas_check_is_valid(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_VALID_BODY(xx_qualitas_stream, xx_qualitas_parse, xx_qualitas_stream_free)
}

bool xx_qualitas_handle_base_info(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_HANDLE_BASE_BODY(xx_qualitas, xx_qualitas_stream, xx_qualitas_parse, xx_qualitas_stream_free)
}

int64_t xx_qualitas_get_format_size(Abstractformat *self, xx_pd_struct *pd)
{
    return xx_archive_size_cached(self, pd, 0, true);
}

uint64_t xx_qualitas_get_number_of_archive_records(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_COUNT_CACHED_BODY(self, pd, ((xx_qualitas *)self)->number_of_records, true)
}

/* ------------------------------------------------------------- records -- */

static bool xx_qualitas_set_record(xx_archive_record *record, const xx_qualitas_member *member)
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

xx_archive_record_state *xx_qualitas_create_archive_records_reading(Abstractformat *self, const xx_list_s *options, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_CREATE_BODY(xx_qualitas_stream, xx_qualitas_parse, xx_qualitas_stream_free, xx_qualitas_set_record)
}

const xx_archive_record *xx_qualitas_get_current_archive_record(Abstractformat *self, xx_archive_record_state *state)
{
    return self && state && state->format == self && state->has_record ? &state->current_record : NULL;
}

bool xx_qualitas_archive_record_move_to_next(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_NEXT_BODY(xx_qualitas_stream, xx_qualitas_set_record)
}

/* The name as it is written. */
static bool xx_qualitas_name_writable(const char *name)
{
    return xx_qualitas_path_safe(name) && !xx_extract_name_refused(name);
}

XX_ARCHIVE_DEFINE_DECODED_UNPACK_ADAPTERS(xx_qualitas_unpack, xx_qualitas_stream, xx_qualitas_member, xx_qualitas_decode, xx_qualitas_name_writable)
bool xx_qualitas_unpack_current_archive_record(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    return xx_archive_unpack_decoded_legacy(self, state, &xx_qualitas_unpack_ops, pd);
}

void xx_qualitas_free_archive_records_reading(Abstractformat *self, xx_archive_record_state *state)
{
    (void)self;
    xx_archive_record_state_free(state);
}
