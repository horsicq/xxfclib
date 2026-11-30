#include "../../xx_archive_reader_common.h"
#include "../../xx_archive_unpack_helpers.h"
#include "../../xx_archive_reader_templates.h"
#include "../../xx_archive_name_policy.h"
#include "../../xx_format_io_helpers.h"
/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * HA archives (Harri Hirvola's HA 0.98/0.999, DOS and Unix).
 *
 *   archive header, 4 bytes at offset 0:
 *     0x00  "HA"
 *     0x02  u16 LE  number of members
 *
 *   member header, 17 fixed bytes then three variable fields:
 *     0x00  u8      type: version in the high nibble, method in the low one
 *     0x01  u32 LE  packed size
 *     0x05  u32 LE  original size
 *     0x09  u32 LE  CRC-32 of the original data
 *     0x0d  u32 LE  Unix timestamp
 *     0x11  char[]  directory, NUL terminated, 0xFF as the separator
 *     ..    char[]  file name, NUL terminated
 *     ..    u8      machine/OS byte, whose VALUE is also the length of the
 *                   machine-specific extension area that follows it
 *     ..    u8[machine]  extension area
 *
 *   so header_size = 20 + directory_length + name_length + machine, and the
 *   payload starts there. The next member header starts at
 *   data_offset + packed_size: nothing stores a member offset.
 *
 * Methods (the low nibble of the type byte):
 *     0  CPY  stored
 *     1  ASC  LZ77 + arithmetic coding
 *     2  HSC  order-4 PPM + arithmetic coding
 *     e  directory entry
 *     f  directory entry
 *
 * A type byte of 0xFF is a deleted/skipped entry: its header is parsed so
 * the chain can be walked past it, but it produces no member. Every other
 * entry must carry version 2 in the high nibble, which is the only version
 * HA ever wrote and, with a two-character magic, is the discriminator this
 * format really rests on.
 *
 * Methods this reader decodes: CPY, ASC and HSC. The two directory methods
 * are listed as folders and carry no payload.
 */

#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/formats/archive/ha/xx_ha.h"
#include "../../common/xx_format_options.h"

#include "xxfclib/algo/store/xx_store.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/strings/xx_string.h"
#include "xxfclib/algo/ha/xx_ha.h"
#include "xxfclib/algo/crc/xx_crc.h"

#include <stdio.h>
#include "xxfclib/data/xx_data.h"

#define XX_HA_COPY_CHUNK (64 * 1024)

typedef struct xx_ha_member_s {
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
} xx_ha_member;

typedef struct xx_ha_stream_s {
    xx_ha_member *items;
    size_t count;
    size_t index;
    int64_t archive_size;
} xx_ha_stream;

static void xx_ha_vtable_destroy(Abstractformat *self);

/* ------------------------------------------------------------- helpers -- */

static bool xx_ha_read_at(Abstractformat *self, int64_t offset, uint8_t *buffer, size_t size)
{
    return xx_format_read_exact_abs(self ? self->device : NULL, offset, buffer, size, SIZE_MAX);
}

static bool xx_ha_range_within(int64_t total, int64_t offset, int64_t size)
{
    return offset >= 0 && size >= 0 && offset <= total && size <= total - offset;
}

/* Refuse anything that would escape the extraction directory. */
static bool xx_ha_path_safe(const char *name)
{
    return xx_archive_name_policy_ok(name, XX_NAME_LEGACY_SLASH_PARENT);
}

static void xx_ha_stream_free(void *pointer)
{
    XX_ARCHIVE_STREAM_FREE_BODY(xx_ha_stream)
}

/* Append a member, taking ownership of @p name. */
static bool xx_ha_add(xx_ha_stream *stream, const xx_ha_member *member)
{
    xx_ha_member *grown = (xx_ha_member *)xx_mem_realloc(stream->items, sizeof(*grown) * (stream->count + 1U));

    if (!grown) return false;
    stream->items = grown;
    stream->items[stream->count++] = *member;
    return true;
}

#define XX_HA_HEADER_SIZE 4
#define XX_HA_MEMBER_HEADER 17
#define XX_HA_MAX_MEMBERS 65535
#define XX_HA_MAX_FIELD 1024
#define XX_HA_MAX_DECODED (256 * 1024 * 1024)
#define XX_HA_HEADER_FIXED 20
#define XX_HA_VERSION 2U
#define XX_HA_TYPE_SKIP 0xFFU
#define XX_HA_METHOD_CPY 0x00U
#define XX_HA_METHOD_ASC 0x01U
#define XX_HA_METHOD_HSC 0x02U
#define XX_HA_METHOD_DIR1 0x0EU
#define XX_HA_METHOD_DIR2 0x0FU
#define XX_HA_PATH_SEPARATOR 0xFFU

/* Forward declarations: the parse and the decode
 * call into each other's helpers. */
static bool xx_ha_read_field(Abstractformat *self, int64_t span, int64_t *cursor, uint8_t *buffer, size_t *length);
static char *xx_ha_make_name(const uint8_t *directory, size_t directory_size, const uint8_t *file, size_t file_size);
static xx_ha_stream *xx_ha_parse(Abstractformat *self, xx_pd_struct *pd);
static bool xx_ha_decode(Abstractformat *self, const xx_ha_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd);

/* The count is a u16, so this is a hard ceiling, not a policy. */
/* A runaway guard on the two NUL-terminated fields: nothing before them
 * states their length, so without a cap a file of non-zero bytes would be
 * walked to EOF twice per member. */
/* The fixed part, both NUL terminators and the machine byte: the constant
 * addend in header_size = 20 + directory + name + machine. */
/* 0xFF inside the directory field is HA's path separator, not a character. */

/* Read one NUL-terminated field, a byte at a time. The two fields are
 * variable length and nothing ahead of them says how long they are, so the
 * terminator has to be found before the next field's offset is known. The
 * terminator is consumed; it is not stored. */
static bool xx_ha_read_field(Abstractformat *self, int64_t span, int64_t *cursor, uint8_t *buffer, size_t *length)
{
    size_t used = 0U;
    uint8_t byte;

    *length = 0U;
    for (;;) {
        if (*cursor >= span) return false;
        if (!xx_ha_read_at(self, self->base_address + *cursor, &byte, 1U)) {
            return false;
        }
        ++(*cursor);
        if (byte == 0U) break;
        if (used >= (size_t)XX_HA_MAX_FIELD) return false;
        buffer[used++] = byte;
    }
    *length = used;
    return true;
}

/* Join the directory and name fields into one '/'-separated path. Returns
 * NULL for anything that is not plain printable text, which -- together with
 * the version nibble -- is what stops unrelated data carrying the two bytes
 * "HA" from being walked as a member chain. */
static char *xx_ha_make_name(const uint8_t *directory, size_t directory_size, const uint8_t *file, size_t file_size)
{
    char *name;
    size_t out = 0U;
    size_t index;

    if (directory_size + file_size == 0U) return NULL;
    name = (char *)xx_mem_alloc(directory_size + file_size + 1U);
    if (!name) return NULL;
    for (index = 0U; index < directory_size; ++index) {
        uint8_t byte = directory[index];

        if (byte == (uint8_t)XX_HA_PATH_SEPARATOR) {
            name[out++] = '/';
            continue;
        }
        if (byte < 0x20U || byte > 0x7EU) {
            xx_str_free(name);
            return NULL;
        }
        name[out++] = (char)byte;
    }
    /* The separator byte never appears in the name field: HA writes it only
     * between directory components. */
    for (index = 0U; index < file_size; ++index) {
        uint8_t byte = file[index];

        if (byte < 0x20U || byte > 0x7EU) {
            xx_str_free(name);
            return NULL;
        }
        name[out++] = (char)byte;
    }
    name[out] = '\0';
    if (out == 0U) {
        xx_str_free(name);
        return NULL;
    }
    return name;
}

static xx_ha_stream *xx_ha_parse(Abstractformat *self, xx_pd_struct *pd)
{
    xx_ha_stream *stream;
    uint8_t header[XX_HA_HEADER_SIZE];
    uint8_t entry[XX_HA_MEMBER_HEADER];
    uint8_t directory[XX_HA_MAX_FIELD];
    uint8_t file[XX_HA_MAX_FIELD];
    int64_t total;
    int64_t span;
    int64_t offset;
    int64_t count;
    int64_t index;

    if (!self || !self->device || self->base_address < 0) return NULL;
    total = xx_io_total_size(self->device);
    if (total < self->base_address) return NULL;
    span = total - self->base_address;
    if (span < XX_HA_HEADER_SIZE + XX_HA_MEMBER_HEADER) return NULL;
    if (!xx_ha_read_at(self, self->base_address, header, sizeof(header))) {
        return NULL;
    }
    if (header[0] != (uint8_t)'H' || header[1] != (uint8_t)'A') return NULL;
    count = (int64_t)xx_data_get_u16(header + 2, 2, 0, false);
    /* An archive with no members is not an archive; the count is the only
     * thing bounding the walk, since no member stores the next one's
     * offset. */
    if (count < 1 || count > XX_HA_MAX_MEMBERS) return NULL;

    stream = (xx_ha_stream *)xx_mem_alloc(sizeof(*stream));
    if (!stream) return NULL;
    xx_mem_zero(stream, sizeof(*stream));

    offset = XX_HA_HEADER_SIZE;
    for (index = 0; index < count; ++index) {
        xx_ha_member member;
        int64_t cursor;
        int64_t header_size;
        int64_t data_offset;
        int64_t packed;
        int64_t original;
        uint32_t packed_raw;
        uint32_t original_raw;
        size_t directory_size = 0U;
        size_t file_size = 0U;
        uint8_t machine;
        uint8_t type;
        uint8_t method;

        if (pd && xx_pd_is_stopped(pd)) goto fail;
        /* A truncated tail ends the walk rather than failing the archive:
         * the members already read are genuine. */
        if (!xx_ha_range_within(span, offset, XX_HA_MEMBER_HEADER)) break;
        if (!xx_ha_read_at(self, self->base_address + offset, entry, sizeof(entry))) {
            goto fail;
        }

        type = entry[0];
        packed_raw = xx_data_get_u32(entry + 1, 4, 0, false);
        original_raw = xx_data_get_u32(entry + 5, 4, 0, false);
        /* HA's own writer treats both size fields as signed 32-bit, so a
         * value with the top bit set is not a 3 GiB member, it is
         * nonsense. */
        if (packed_raw > 0x7FFFFFFFU || original_raw > 0x7FFFFFFFU) break;
        packed = (int64_t)packed_raw;
        original = (int64_t)original_raw;

        cursor = offset + XX_HA_MEMBER_HEADER;
        if (!xx_ha_read_field(self, span, &cursor, directory, &directory_size) || !xx_ha_read_field(self, span, &cursor, file, &file_size)) {
            break;
        }
        if (cursor >= span) break;
        if (!xx_ha_read_at(self, self->base_address + cursor, &machine, 1U)) {
            goto fail;
        }
        ++cursor;

        /* The machine byte is both the OS identifier and the length of the
         * area that follows it, so it is added twice over: once as the byte
         * itself (inside the fixed 20) and once as that area's size. */
        header_size = XX_HA_HEADER_FIXED + (int64_t)directory_size + (int64_t)file_size + (int64_t)machine;
        data_offset = offset + header_size;
        if (!xx_ha_range_within(span, offset, header_size)) break;

        if (type != (uint8_t)XX_HA_TYPE_SKIP) {
            /* Version 2 is the only version HA ever wrote. With a magic of
             * just "HA" this nibble is the format's real gate: loosen it and
             * any two-byte coincidence walks a chain of garbage. */
            if ((uint8_t)(type >> 4) != (uint8_t)XX_HA_VERSION) break;
            method = (uint8_t)(type & 0x0FU);

            /* Unlike the Qt reference, a payload that runs past EOF is not
             * silently clamped: a member is published only when its whole
             * extent is inside the file. */
            if (!xx_ha_range_within(span, data_offset, packed)) break;

            xx_mem_zero(&member, sizeof(member));
            member.name = xx_ha_make_name(directory, directory_size, file, file_size);
            if (!member.name) break;
            member.header_offset = self->base_address + offset;
            member.header_size = header_size;
            member.data_offset = self->base_address + data_offset;
            member.compressed_size = packed;
            member.uncompressed_size = original;
            member.method = (uint32_t)method;
            member.crc32 = xx_data_get_u32(entry + 9U, 4, 0, false);
            member.timestamp = (uint64_t)xx_data_get_u32(entry + 13, 4, 0, false);
            member.is_folder = (method == XX_HA_METHOD_DIR1) || (method == XX_HA_METHOD_DIR2);
            if (member.is_folder) {
                member.compressed_size = 0;
                member.uncompressed_size = 0;
            }
            if (!xx_ha_add(stream, &member)) {
                xx_str_free(member.name);
                goto fail;
            }
        }

        offset = data_offset + packed;
    }

    if (stream->count == 0U) goto fail;
    stream->archive_size = offset < span ? offset : span;
    return stream;

fail:
    xx_ha_stream_free(stream);
    return NULL;
}

/* The stated original size is attacker-controlled, so it is capped before it
 * becomes an allocation. */

static bool xx_ha_decode(Abstractformat *self, const xx_ha_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd)
{
    uint8_t *packed = NULL;
    uint8_t *plain = NULL;
    size_t written = 0U;
    size_t plain_size;
    bool ok;

    *out = NULL;
    *out_size = 0U;
    if (!self || !member) return false;
    if (pd && xx_pd_is_stopped(pd)) return false;
    if (member->compressed_size < 0 || member->uncompressed_size < 0) {
        return false;
    }
    if (member->uncompressed_size > XX_HA_MAX_DECODED) return false;
    if ((uint64_t)member->compressed_size > (uint64_t)SIZE_MAX) return false;

    /* Everything HA defines but this reader cannot produce bytes for has to
     * fail here: the directory methods 0x0E/0x0F have no payload at all, and
     * methods 3..0x0D were never assigned. Falling through to the stored
     * path for any of them would hand back an arithmetic-coded bitstream
     * dressed as file data, which nothing downstream can tell from the real
     * thing. */
    if (member->method != XX_HA_METHOD_CPY && member->method != XX_HA_METHOD_ASC && member->method != XX_HA_METHOD_HSC) {
        return false;
    }
    if (member->method == XX_HA_METHOD_CPY && member->compressed_size != member->uncompressed_size) {
        return false;
    }
    /* Both coders emit at least one byte of arithmetic-coder state, so an
     * empty payload can only ever be a stored empty member. */
    if (member->method != XX_HA_METHOD_CPY && (member->compressed_size == 0 || member->uncompressed_size == 0)) {
        return false;
    }

    plain_size = (size_t)member->uncompressed_size;
    if (member->compressed_size > 0) {
        packed = (uint8_t *)xx_mem_alloc((size_t)member->compressed_size);
        if (!packed) return false;
        if (!xx_ha_read_at(self, member->data_offset, packed, (size_t)member->compressed_size)) {
            xx_mem_free(packed);
            return false;
        }
    }
    if (pd && xx_pd_is_stopped(pd)) {
        xx_mem_free(packed);
        return false;
    }

    /* xx_mem_alloc(0) returns NULL, which the caller cannot tell from a
     * failure, so a genuinely empty member still gets one byte. */
    plain = (uint8_t *)xx_mem_alloc(plain_size ? plain_size : (size_t)1);
    if (!plain) {
        xx_mem_free(packed);
        return false;
    }

    if (member->method == XX_HA_METHOD_CPY) {
        size_t index;

        for (index = 0U; index < plain_size; ++index) {
            plain[index] = packed[index];
        }
        written = plain_size;
        ok = true;
    } else if (member->method == XX_HA_METHOD_ASC) {
        ok = xx_ha_asc_decode_memory(packed, (size_t)member->compressed_size, plain, plain_size, &written);
    } else {
        ok = xx_ha_hsc_decode_memory(packed, (size_t)member->compressed_size, plain, plain_size, &written);
    }
    xx_mem_free(packed);

    /* Returning true with fewer bytes than the header promised is the one
     * failure a caller cannot detect. ASC and HSC share an arithmetic coder
     * and differ only in the model driving it, so a member decoded with the
     * wrong one runs on and stops at a plausible length -- which is why the
     * model comes from the method nibble and never from a retry. */
    if (!ok || written != plain_size) {
        xx_mem_free(plain);
        xx_pd_set_error(pd, XXFC_ERR_INVALID_ARG, "HA arithmetic stream is invalid or has wrong decoded length");
        return false;
    }
    /* HA's author verifies this for every CPY/ASC/HSC member, including a
     * legitimate zero CRC. Primary: HA c/ha.c test/extract, c/haio.c getcrc.
     * Check before a destination file is opened; damaged bytes never escape. */
    if (xx_crc32_calc(0U, plain, plain_size) != member->crc32) {
        xx_mem_free(plain);
        xx_pd_set_error(pd, XXFC_ERR_INVALID_ARG, "HA member CRC-32 mismatch");
        return false;
    }
    *out = plain;
    *out_size = written;
    return true;
}

/* ---------------------------------------------------------- lifecycle --- */

void xx_ha_init(xx_ha *archive, xx_io_device *device, int64_t base_address)
XX_ARCHIVE_INIT_BODY(archive, device, base_address, XX_ENDIAN_LITTLE, XX_FILE_TYPE_HA,
    "application/x-ha", "ha", xx_ha, archive->format.destroy = xx_ha_vtable_destroy;)

xx_ha *xx_ha_create(xx_io_device *device, int64_t base_address)
{
    xx_ha *archive = (xx_ha *)xx_mem_alloc(sizeof(*archive));

    if (!archive) return NULL;
    xx_ha_init(archive, device, base_address);
    return archive;
}

void xx_ha_destroy(xx_ha *archive)
XX_ARCHIVE_DESTROY_BODY(archive)

void xx_ha_free(xx_ha *archive)
XX_ARCHIVE_FREE_BODY(archive, xx_ha_destroy)

static void xx_ha_vtable_destroy(Abstractformat *self)
{
    xx_ha_destroy((xx_ha *)self);
}

/* -------------------------------------------------------------- format -- */

bool xx_ha_check_is_valid(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_VALID_BODY(xx_ha_stream, xx_ha_parse, xx_ha_stream_free)
}

bool xx_ha_handle_base_info(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_HANDLE_BASE_BODY(xx_ha, xx_ha_stream, xx_ha_parse, xx_ha_stream_free)
}

int64_t xx_ha_get_format_size(Abstractformat *self, xx_pd_struct *pd)
{
    return xx_archive_size_cached(self, pd, 0, true);
}

uint64_t xx_ha_get_number_of_archive_records(Abstractformat *self, xx_pd_struct *pd)
{
    if (!self || (!self->base_info_handled && !xx_format_handle_base_info(self, pd))) {
        return 0U;
    }
    return self->is_valid ? ((xx_ha *)self)->number_of_records : 0U;
}

/* ------------------------------------------------------------- records -- */

static bool xx_ha_set_record(xx_archive_record *record, const xx_ha_member *member)
{
    xx_archive_record_cleanup(record);
    xx_archive_record_init(record);
    record->header_offset = member->header_offset;
    record->header_size = member->header_size;
    record->data_offset = member->data_offset;
    record->compressed_size = member->compressed_size;
    return xx_archive_record_set_original_name(record, member->name) &&
           xx_archive_record_set_meta_u64(record, XX_META_ID_COMPRESSED_SIZE, (uint64_t)member->compressed_size) &&
           xx_archive_record_set_meta_u64(record, XX_META_ID_UNCOMPRESSED_SIZE, (uint64_t)member->uncompressed_size) &&
           xx_archive_record_set_meta_u64(record, XX_META_ID_COMPRESSION_METHOD, member->method) &&
           xx_archive_record_set_meta_u64(record, XX_META_ID_CRC32, member->crc32) && xx_archive_record_set_meta_u64(record, XX_META_ID_TIMESTAMP, member->timestamp) &&
           xx_archive_record_set_meta_bool(record, XX_META_ID_IS_FOLDER, member->is_folder) && xx_archive_record_set_meta_bool(record, XX_META_ID_IS_ENCRYPTED, false);
}

xx_archive_record_state *xx_ha_create_archive_records_reading(Abstractformat *self, const xx_list_s *options, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_CREATE_BODY(xx_ha_stream, xx_ha_parse, xx_ha_stream_free, xx_ha_set_record)
}

const xx_archive_record *xx_ha_get_current_archive_record(Abstractformat *self, xx_archive_record_state *state)
{
    return self && state && state->format == self && state->has_record ? &state->current_record : NULL;
}

bool xx_ha_archive_record_move_to_next(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_NEXT_BODY(xx_ha_stream, xx_ha_set_record)
}

XX_ARCHIVE_DEFINE_DECODED_UNPACK_ADAPTERS(xx_ha_unpack_current_archive_record_b14, xx_ha_stream, xx_ha_member, xx_ha_decode, xx_ha_path_safe)
bool xx_ha_unpack_current_archive_record(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    return xx_archive_unpack_decoded_legacy(self, state, &xx_ha_unpack_current_archive_record_b14_ops, pd);
}

void xx_ha_free_archive_records_reading(Abstractformat *self, xx_archive_record_state *state)
{
    (void)self;
    xx_archive_record_state_free(state);
}
