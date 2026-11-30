#include "../../xx_archive_reader_common.h"
#include "../../xx_archive_unpack_helpers.h"
#include "../../xx_archive_reader_templates.h"
#include "../../xx_archive_record_helpers.h"
#include "../../xx_archive_name_policy.h"
#include "../../xx_format_io_helpers.h"
/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * ZTC (Zortech C / Symantec C++ distribution) archives.
 *
 *   file header, 10 bytes:
 *     0x00  u32 LE 0x01abbbd6 magic
 *     0x04  4 bytes, unexamined
 *     0x08  u16 LE volume number
 *
 *   Records follow from 0x0a, chained by their own total size. There is no
 *   member count and no directory; the archive closes with a two byte FFFF
 *   trailer, which the walk recognises by the next record starting exactly
 *   two bytes before EOF.
 *
 *   record, 0x12 bytes:
 *     0x00  i32 LE uncompressed size
 *     0x04  i32 LE stamp; the FIRST record's copy must be 0x00003bc4
 *     0x08  i32 LE total size: this record, its name, its check word and
 *           its payload - i.e. the distance to the next record
 *     0x0c  u32 LE time, format unidentified
 *     0x10  u16 LE name size, in bytes, at least 1
 *     0x12  name, `name size` bytes, NUL terminated inside the field
 *     ....  u32 LE check word
 *     ....  payload, total size - name size - 0x16 bytes
 *
 * The check word is the format's per-record self-test, and it is a peculiar
 * one: it sums only the LOW BYTE of the uncompressed size, the LOW BYTE of
 * the time, and every byte of the name. Weak as a checksum, it is still a
 * 32 bit value that has to come out right for every record in the file,
 * which is what lets a walk with no member count trust its own cursor.
 *
 * The payload is LZHUF, but NOT a flat stream: it is paged, with a four byte
 * little endian plain sum of each page stored inline after it. The pages are
 * 0x1000 bytes except the last, which is short by exactly four because the
 * check bytes are subtracted from the remaining length before the page
 * length is chosen. xx_lzhuf_ztc_decode_memory() walks and verifies that
 * framing itself, so the member's payload is handed over exactly as stored -
 * feeding it to the plain LZHUF entry point decodes the first 4096 bytes
 * correctly and then garbage, which a small member hides completely.
 */

#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/formats/archive/ztc/xx_ztc.h"
#include "../../common/xx_format_options.h"

#include "xxfclib/algo/store/xx_store.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/strings/xx_string.h"
#include "xxfclib/algo/lzhuf/xx_lzhuf.h"

#include <stdio.h>
#include "xxfclib/data/xx_data.h"

#define XX_ZTC_COPY_CHUNK (64 * 1024)

typedef struct xx_ztc_member_s {
    char *name;
    int64_t header_offset;
    int64_t header_size;
    int64_t data_offset;
    int64_t compressed_size;
    int64_t uncompressed_size;
    uint32_t method;
    uint64_t timestamp;
    bool is_folder;
} xx_ztc_member;

typedef struct xx_ztc_stream_s {
    xx_ztc_member *items;
    size_t count;
    size_t index;
    int64_t archive_size;
} xx_ztc_stream;

static void xx_ztc_vtable_destroy(Abstractformat *self);

/* ------------------------------------------------------------- helpers -- */

static bool xx_ztc_read_at(Abstractformat *self, int64_t offset, uint8_t *buffer, size_t size)
{
    return xx_format_read_exact_abs(self ? self->device : NULL, offset, buffer, size, SIZE_MAX);
}

static bool xx_ztc_range_within(int64_t total, int64_t offset, int64_t size)
{
    return offset >= 0 && size >= 0 && offset <= total && size <= total - offset;
}

/* Refuse anything that would escape the extraction directory. */
static bool xx_ztc_path_safe(const char *name)
{
    return xx_archive_name_policy_ok(name, XX_NAME_LEGACY_SLASH_PARENT);
}

static void xx_ztc_stream_free(void *pointer)
{
    XX_ARCHIVE_STREAM_FREE_BODY(xx_ztc_stream)
}

/* Append a member, taking ownership of @p name. */
static bool xx_ztc_add(xx_ztc_stream *stream, const xx_ztc_member *member)
{
    xx_ztc_member *grown = (xx_ztc_member *)xx_mem_realloc(stream->items, sizeof(*grown) * (stream->count + 1U));

    if (!grown) return false;
    stream->items = grown;
    stream->items[stream->count++] = *member;
    return true;
}

#define XX_ZTC_HEADER_SIZE 10
#define XX_ZTC_RECORD_SIZE 0x12
#define XX_ZTC_RECORD_OVERHEAD 0x16
#define XX_ZTC_MAGIC 0x01abbbd6UL
#define XX_ZTC_STAMP 0x00003bc4L
#define XX_ZTC_MAX_MEMBERS 100000
#define XX_ZTC_MAX_NAME_SIZE 4096
#define XX_ZTC_TRAILER_SIZE 2
#define XX_ZTC_METHOD_LZHUF 0U
#define XX_ZTC_MAX_DECODED (256 * 1024 * 1024)

/* Forward declarations: the parse and the decode
 * call into each other's helpers. */
static xx_ztc_stream *xx_ztc_parse(Abstractformat *self, xx_pd_struct *pd);
static bool xx_ztc_decode(Abstractformat *self, const xx_ztc_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd);

/* The record plus its trailing four byte check word. */
/* A fixed value the first record always carries; later records reuse the
 * field for something else. */
/* The archive closes with a two byte FFFF trailer. */
/* No method field exists: every member is the paged LZHUF stream, and this
 * number is synthesised so the decode switch has something to key on. */

static xx_ztc_stream *xx_ztc_parse(Abstractformat *self, xx_pd_struct *pd)
{
    xx_ztc_stream *stream;
    uint8_t header[XX_ZTC_HEADER_SIZE];
    uint8_t *name_field = NULL;
    int64_t total;
    int64_t span;
    int64_t offset;

    if (!self || !self->device || self->base_address < 0) return NULL;
    total = xx_io_total_size(self->device);
    if (total < self->base_address) return NULL;
    span = total - self->base_address;
    if (span < (int64_t)(XX_ZTC_HEADER_SIZE + XX_ZTC_RECORD_SIZE)) return NULL;
    if (!xx_ztc_read_at(self, self->base_address, header, sizeof(header))) {
        return NULL;
    }
    if (xx_data_get_u32(header, 4, 0, false) != (uint32_t)XX_ZTC_MAGIC) return NULL;

    stream = (xx_ztc_stream *)xx_mem_alloc(sizeof(*stream));
    if (!stream) return NULL;
    xx_mem_zero(stream, sizeof(*stream));

    offset = XX_ZTC_HEADER_SIZE;

    while ((offset + XX_ZTC_RECORD_SIZE) <= span) {
        xx_ztc_member member;
        uint8_t record[XX_ZTC_RECORD_SIZE];
        uint8_t check[4];
        char *name;
        int64_t uncompressed_size;
        int32_t stamp;
        int64_t total_size;
        int64_t name_size;
        int64_t data_offset;
        int64_t compressed_size;
        int64_t cursor;
        int64_t name_length;
        uint32_t wanted;

        if (pd && xx_pd_is_stopped(pd)) goto fail;
        if (stream->count >= (size_t)XX_ZTC_MAX_MEMBERS) goto fail;

        if (!xx_ztc_read_at(self, self->base_address + offset, record, sizeof(record))) {
            goto fail;
        }

        /* Signed on purpose: a size field with the top bit set is corrupt,
         * not a two-gigabyte quantity. */
        uncompressed_size = (int64_t)(int32_t)xx_data_get_u32(record, 4, 0, false);
        stamp = (int32_t)xx_data_get_u32(record + 4, 4, 0, false);
        total_size = (int64_t)(int32_t)xx_data_get_u32(record + 8, 4, 0, false);
        name_size = (int64_t)xx_data_get_u16(record + 0x10, 2, 0, false);

        if (uncompressed_size < 0) goto fail;
        /* Every member is named; a zero length name means the cursor is not
         * on a record. */
        if (name_size == 0 || name_size > (int64_t)XX_ZTC_MAX_NAME_SIZE) {
            goto fail;
        }
        /* The total size is what advances the walk, so it has to cover at
         * least the fixed part, the name and the check word - otherwise the
         * loop could stall or step backwards. */
        if (total_size < (name_size + XX_ZTC_RECORD_OVERHEAD)) goto fail;
        /* Half of the whole-file gate. The magic is four bytes, which is
         * cheap to hit; this second fixed 32 bit value at a fixed offset in
         * the FIRST record is what makes a stray 0xd6bbab01 unlikely to
         * survive. Later records reuse the field, so it can only be demanded
         * once - which is exactly why a later reader must not "simplify"
         * this into checking every record or none. */
        if (stream->count == 0U && stamp != (int32_t)XX_ZTC_STAMP) goto fail;
        if (!xx_ztc_range_within(span, offset, name_size + XX_ZTC_RECORD_OVERHEAD)) {
            goto fail;
        }

        name_field = (uint8_t *)xx_mem_alloc((size_t)name_size);
        if (!name_field) goto fail;
        if (!xx_ztc_read_at(self, self->base_address + offset + XX_ZTC_RECORD_SIZE, name_field, (size_t)name_size)) {
            goto fail;
        }
        if (!xx_ztc_read_at(self, self->base_address + offset + XX_ZTC_RECORD_SIZE + name_size, check, sizeof(check))) {
            goto fail;
        }

        /* The other half of the gate, and the per-record one: the check word
         * sums the LOW BYTE of the uncompressed size, the LOW BYTE of the
         * time, and every byte of the name. It is a weak checksum, but it is
         * 32 bits that must come out right in EVERY record, and this walk has
         * no member count to fall back on - without it a misread total size
         * would quietly resynchronise on payload bytes and publish members
         * made of nothing. */
        wanted = (uint32_t)record[0] + (uint32_t)record[0x0c];
        for (cursor = 0; cursor < name_size; ++cursor) {
            wanted += (uint32_t)name_field[cursor];
        }
        if (xx_data_get_u32(check, 4, 0, false) != wanted) goto fail;

        data_offset = offset + XX_ZTC_RECORD_OVERHEAD + name_size;
        compressed_size = total_size - name_size - XX_ZTC_RECORD_OVERHEAD;
        if (!xx_ztc_range_within(span, data_offset, compressed_size)) {
            /* A final member whose declared payload runs past EOF is clamped
             * rather than rejected: these archives are volume sets and the
             * last member of a volume is legitimately cut short. The record
             * itself still had to fit, which is checked above. */
            if (data_offset > span) goto fail;
            compressed_size = span - data_offset;
        }

        /* NUL terminated inside the field, and NOT necessarily filling it. */
        name_length = 0;
        while (name_length < name_size && name_field[name_length] != 0U) {
            ++name_length;
        }
        if (name_length == 0) goto fail;
        name = (char *)xx_mem_alloc((size_t)name_length + 1U);
        if (!name) goto fail;
        for (cursor = 0; cursor < name_length; ++cursor) {
            uint8_t byte = name_field[cursor];
            /* ZTC names are DOS paths: printable ASCII only. */
            if (byte < 0x20U || byte > 0x7EU) {
                xx_str_free(name);
                goto fail;
            }
            /* The DOS separator, converted the way every path-carrying
             * reader here converts it. */
            name[cursor] = (byte == (uint8_t)'\\') ? '/' : (char)byte;
        }
        name[name_length] = '\0';
        if (!xx_ztc_path_safe(name)) {
            xx_str_free(name);
            goto fail;
        }
        xx_mem_free(name_field);
        name_field = NULL;

        xx_mem_zero(&member, sizeof(member));
        member.name = name;
        member.header_offset = self->base_address + offset;
        member.header_size = XX_ZTC_RECORD_OVERHEAD + name_size;
        member.data_offset = self->base_address + data_offset;
        member.compressed_size = compressed_size;
        member.uncompressed_size = uncompressed_size;
        member.method = XX_ZTC_METHOD_LZHUF;
        /* The u32 at 0x0c is a time of some kind, but its epoch and layout
         * are unidentified, so no instant is published rather than a
         * fabricated one. Its low byte still feeds the check word above. */
        member.timestamp = 0U;
        member.is_folder = false;

        if (!xx_ztc_add(stream, &member)) {
            xx_str_free(name);
            goto fail;
        }

        offset += total_size;
        /* The FFFF trailer: the next record would start exactly two bytes
         * before EOF, so the chain is complete. */
        if ((offset + XX_ZTC_TRAILER_SIZE) == span) break;
    }

    if (stream->count == 0U) goto fail;
    stream->archive_size = (offset < span) ? offset : span;
    return stream;

fail:
    xx_mem_free(name_field);
    xx_ztc_stream_free(stream);
    return NULL;
}

/* A member's uncompressed size is attacker-controlled; refuse rather than
 * attempt an allocation the container merely claims to need. */

static bool xx_ztc_decode(Abstractformat *self, const xx_ztc_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd)
{
    uint8_t *packed = NULL;
    uint8_t *plain = NULL;
    size_t written = 0U;

    *out = NULL;
    *out_size = 0U;
    if (!self || !member) return false;
    if (member->compressed_size <= 0 || member->uncompressed_size < 0) {
        return false;
    }
    if (member->uncompressed_size > (int64_t)XX_ZTC_MAX_DECODED || member->compressed_size > (int64_t)XX_ZTC_MAX_DECODED) {
        return false;
    }
    if ((uint64_t)member->uncompressed_size > (uint64_t)SIZE_MAX || (uint64_t)member->compressed_size > (uint64_t)SIZE_MAX) {
        return false;
    }
    /* Every ZTC member is LZHUF; the container has no method field, so this
     * is the number parse synthesises. Anything else did not come from this
     * reader, and guessing "probably stored" would emit compressed bytes as
     * if they were data. */
    if (member->method != XX_ZTC_METHOD_LZHUF) return false;
    if (pd && xx_pd_is_stopped(pd)) return false;

    packed = (uint8_t *)xx_mem_alloc((size_t)member->compressed_size);
    if (!packed) return false;
    if (!xx_ztc_read_at(self, member->data_offset, packed, (size_t)member->compressed_size)) {
        xx_mem_free(packed);
        return false;
    }
    if (pd && xx_pd_is_stopped(pd)) {
        xx_mem_free(packed);
        return false;
    }

    plain = (uint8_t *)xx_mem_alloc(member->uncompressed_size != 0 ? (size_t)member->uncompressed_size : 1U);
    if (!plain) {
        xx_mem_free(packed);
        return false;
    }
    /* The payload goes in exactly as stored, page sums and all: this entry
     * point owns the paging, verifying every page's inline sum - including
     * pages past the point the codec stops reading - before a single bit is
     * decoded. That verification is the only integrity check this format
     * offers on member DATA (the record check word covers the name and two
     * stray bytes, nothing else), so stripping the pages here and calling
     * the flat LZHUF entry point would both corrupt the stream after the
     * first page and throw away the only thing that would have noticed. */
    if (!xx_lzhuf_ztc_decode_memory(packed, (size_t)member->compressed_size, plain, (size_t)member->uncompressed_size, &written)) {
        xx_mem_free(plain);
        xx_mem_free(packed);
        return false;
    }
    xx_mem_free(packed);
    /* The codec has no end symbol: the requested length is the only stop
     * condition, so a short result means the stream disagreed with the
     * record and must not be reported as success. */
    if (written != (size_t)member->uncompressed_size) {
        xx_mem_free(plain);
        return false;
    }
    *out = plain;
    *out_size = written;
    return true;
}

/* ---------------------------------------------------------- lifecycle --- */

void xx_ztc_init(xx_ztc *archive, xx_io_device *device, int64_t base_address)
XX_ARCHIVE_INIT_BODY(archive, device, base_address, XX_ENDIAN_LITTLE, XX_FILE_TYPE_ZTC,
    "application/x-ztc", "ztc", xx_ztc, archive->format.destroy = xx_ztc_vtable_destroy;)

xx_ztc *xx_ztc_create(xx_io_device *device, int64_t base_address)
{
    xx_ztc *archive = (xx_ztc *)xx_mem_alloc(sizeof(*archive));

    if (!archive) return NULL;
    xx_ztc_init(archive, device, base_address);
    return archive;
}

void xx_ztc_destroy(xx_ztc *archive)
XX_ARCHIVE_DESTROY_BODY(archive)

void xx_ztc_free(xx_ztc *archive)
XX_ARCHIVE_FREE_BODY(archive, xx_ztc_destroy)

static void xx_ztc_vtable_destroy(Abstractformat *self)
{
    xx_ztc_destroy((xx_ztc *)self);
}

/* -------------------------------------------------------------- format -- */

bool xx_ztc_check_is_valid(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_VALID_BODY(xx_ztc_stream, xx_ztc_parse, xx_ztc_stream_free)
}

bool xx_ztc_handle_base_info(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_HANDLE_BASE_BODY(xx_ztc, xx_ztc_stream, xx_ztc_parse, xx_ztc_stream_free)
}

int64_t xx_ztc_get_format_size(Abstractformat *self, xx_pd_struct *pd)
{
    return xx_archive_size_cached(self, pd, 0, true);
}

uint64_t xx_ztc_get_number_of_archive_records(Abstractformat *self, xx_pd_struct *pd)
{
    if (!self || (!self->base_info_handled && !xx_format_handle_base_info(self, pd))) {
        return 0U;
    }
    return self->is_valid ? ((xx_ztc *)self)->number_of_records : 0U;
}

/* ------------------------------------------------------------- records -- */

static bool xx_ztc_set_record(xx_archive_record *record, const xx_ztc_member *member)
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

xx_archive_record_state *xx_ztc_create_archive_records_reading(Abstractformat *self, const xx_list_s *options, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_CREATE_BODY(xx_ztc_stream, xx_ztc_parse, xx_ztc_stream_free, xx_ztc_set_record)
}

const xx_archive_record *xx_ztc_get_current_archive_record(Abstractformat *self, xx_archive_record_state *state)
{
    return self && state && state->format == self && state->has_record ? &state->current_record : NULL;
}

bool xx_ztc_archive_record_move_to_next(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_NEXT_BODY(xx_ztc_stream, xx_ztc_set_record)
}

XX_ARCHIVE_DEFINE_DECODED_UNPACK_ADAPTERS(xx_ztc_unpack_current_archive_record_b14, xx_ztc_stream, xx_ztc_member, xx_ztc_decode, xx_ztc_path_safe)
bool xx_ztc_unpack_current_archive_record(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    return xx_archive_unpack_decoded_legacy(self, state, &xx_ztc_unpack_current_archive_record_b14_ops, pd);
}

void xx_ztc_free_archive_records_reading(Abstractformat *self, xx_archive_record_state *state)
{
    (void)self;
    xx_archive_record_state_free(state);
}
