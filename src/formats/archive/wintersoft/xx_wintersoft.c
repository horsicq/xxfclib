#include "../../xx_archive_reader_common.h"
#include "../../xx_archive_unpack_helpers.h"
#include "../../xx_archive_reader_templates.h"
#include "../../xx_archive_record_helpers.h"
#include "../../xx_archive_name_policy.h"
/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Wintersoft "**++" archives.
 *
 *   header, 8 bytes at offset 0:
 *     0x00  4 bytes  "**++"
 *     0x04  4 bytes  the codec tag, "LZW " or "HUFF"
 *
 *   then a chain of members, each an 8-byte record followed immediately by
 *   its compressed bytes:
 *     0x00  u32 LE   uncompressed size
 *     0x04  u32 LE   compressed size; the next record starts at
 *                    record_end + compressed_size
 *     0x08  ...      the compressed member
 *
 *   the chain ends when fewer than 8 bytes remain.
 *
 * THE CODEC TAG IS PER FILE, NOT PER MEMBER, so every member of an archive
 * carries the same method. The container stores no names at all - members
 * are numbered - and no timestamps.
 *
 * "HUFF" is the archiver's own adaptive (FGK) Huffman, xx_wintersoft_ahuff.
 * "LZW " is Mark Nelson's LZW15V, the same dialect as the headerless
 * RAW_LZW15V streams, and is deliberately NOT duplicated in the wintersoft
 * module - this reader wires it to xx_lzw15v_decode_memory. See the note in
 * the decode about the two tolerances that entry point does not have.
 */

#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/formats/archive/wintersoft/xx_wintersoft.h"
#include "../../common/xx_format_options.h"

#include "xxfclib/algo/store/xx_store.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/strings/xx_string.h"
#include "xxfclib/algo/wintersoft/xx_wintersoft.h"
#include "xxfclib/algo/lzw15v/xx_lzw15v.h"

#include <stdio.h>
#include "xxfclib/data/xx_data.h"

#define XX_WINTERSOFT_COPY_CHUNK (64 * 1024)

typedef struct xx_wintersoft_member_s {
    char *name;
    int64_t header_offset;
    int64_t header_size;
    int64_t data_offset;
    int64_t compressed_size;
    int64_t uncompressed_size;
    uint32_t method;
    uint64_t timestamp;
    bool is_folder;
} xx_wintersoft_member;

typedef struct xx_wintersoft_stream_s {
    xx_wintersoft_member *items;
    size_t count;
    size_t index;
    int64_t archive_size;
} xx_wintersoft_stream;

static void xx_wintersoft_vtable_destroy(Abstractformat *self);

/* ------------------------------------------------------------- helpers -- */

static bool xx_wintersoft_read_at(Abstractformat *self, int64_t offset, uint8_t *buffer, size_t size)
{
    size_t completed = 0U;
    int64_t cursor;
    bool result = false;

    if (!self || !self->device || offset < 0) {
        return false;
    }
    cursor = xx_io_tell(self->device);
    if (cursor < 0 || xx_io_seek64(self->device, offset, SEEK_SET) != 0) return false;
    while (completed < size) {
        ssize_t received = xx_io_read(self->device, buffer + completed, size - completed);
        if (received <= 0 || (size_t)received > size - completed) {
            goto done;
        }
        completed += (size_t)received;
    }
    result = true;
done:
    if (xx_io_seek64(self->device, cursor, SEEK_SET) != 0) result = false;
    return result;
}

static bool xx_wintersoft_range_within(int64_t total, int64_t offset, int64_t size)
{
    return offset >= 0 && size >= 0 && offset <= total && size <= total - offset;
}

/* Refuse anything that would escape the extraction directory. */
static bool xx_wintersoft_path_safe(const char *name)
{
    return xx_archive_name_policy_ok(name, XX_NAME_LEGACY_SLASH_PARENT);
}

static void xx_wintersoft_stream_free(void *pointer)
{
    XX_ARCHIVE_STREAM_FREE_BODY(xx_wintersoft_stream)
}

/* Append a member, taking ownership of @p name. */
static bool xx_wintersoft_add(xx_wintersoft_stream *stream, const xx_wintersoft_member *member)
{
    xx_wintersoft_member *grown = (xx_wintersoft_member *)xx_mem_realloc(stream->items, sizeof(*grown) * (stream->count + 1U));

    if (!grown) return false;
    stream->items = grown;
    stream->items[stream->count++] = *member;
    return true;
}

#define XX_WINTERSOFT_HEADER_SIZE 8
#define XX_WINTERSOFT_RECORD_SIZE 8
#define XX_WINTERSOFT_MAX_MEMBERS 100000
#define XX_WINTERSOFT_MAX_DECODED ((int64_t)0x10000000)
#define XX_WINTERSOFT_METHOD_LZW15V 0U
#define XX_WINTERSOFT_METHOD_AHUFF 1U
#define XX_WINTERSOFT_NAME_BUFFER 32

/* Forward declarations: the parse and the decode
 * call into each other's helpers. */
static xx_wintersoft_stream *xx_wintersoft_parse(Abstractformat *self, xx_pd_struct *pd);
static bool xx_wintersoft_decode(Abstractformat *self, const xx_wintersoft_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd);

/* The container's method is a four-byte text tag in the FILE header, so a
 * number here is a rendering of it rather than a stored value. There are
 * exactly two tags and they never vary within a file. */

/* No names are stored; members are numbered. 32 bytes holds "99999.bin" and
 * everything shorter with room to spare. */

static xx_wintersoft_stream *xx_wintersoft_parse(Abstractformat *self, xx_pd_struct *pd)
{
    static const uint8_t magic[4] = {(uint8_t)'*', (uint8_t)'*', (uint8_t)'+', (uint8_t)'+'};
    static const uint8_t tag_lzw[4] = {(uint8_t)'L', (uint8_t)'Z', (uint8_t)'W', (uint8_t)' '};
    static const uint8_t tag_huff[4] = {(uint8_t)'H', (uint8_t)'U', (uint8_t)'F', (uint8_t)'F'};
    xx_wintersoft_stream *stream = NULL;
    xx_wintersoft_member member;
    uint8_t header[XX_WINTERSOFT_HEADER_SIZE];
    uint8_t record[XX_WINTERSOFT_RECORD_SIZE];
    char name_buffer[XX_WINTERSOFT_NAME_BUFFER];
    int64_t total;
    int64_t span;
    int64_t offset;
    uint32_t method;
    char *name = NULL;

    if (!self || !self->device || self->base_address < 0) return NULL;
    total = xx_io_total_size(self->device);
    if (total < self->base_address) return NULL;
    span = total - self->base_address;
    /* Header plus at least one record: an archive with no member at all is
     * not one. */
    if (span < (int64_t)(XX_WINTERSOFT_HEADER_SIZE + XX_WINTERSOFT_RECORD_SIZE)) {
        return NULL;
    }
    if (pd && xx_pd_is_stopped(pd)) return NULL;

    if (!xx_wintersoft_read_at(self, self->base_address, header, sizeof(header))) {
        return NULL;
    }

    /* "**++" alone is four bytes of punctuation and would match far too much.
     * The codec tag is the other half of the signature, and because only two
     * tags exist, requiring one of them is a real constraint rather than a
     * formality - it is the whole reason this eight-byte gate is trustworthy
     * for a container that has no other fixed field anywhere. */
    if (xx_rt_memcmp(header, magic, sizeof(magic)) != 0) return NULL;
    if (xx_rt_memcmp(header + 4, tag_lzw, sizeof(tag_lzw)) == 0) {
        method = XX_WINTERSOFT_METHOD_LZW15V;
    } else if (xx_rt_memcmp(header + 4, tag_huff, sizeof(tag_huff)) == 0) {
        method = XX_WINTERSOFT_METHOD_AHUFF;
    } else {
        return NULL;
    }

    stream = (xx_wintersoft_stream *)xx_mem_alloc(sizeof(*stream));
    if (!stream) return NULL;
    xx_mem_zero(stream, sizeof(*stream));

    offset = (int64_t)XX_WINTERSOFT_HEADER_SIZE;

    while ((offset + (int64_t)XX_WINTERSOFT_RECORD_SIZE) <= span) {
        int64_t uncompressed_size;
        int64_t compressed_size;
        int64_t data_offset;
        int length;

        if (pd && xx_pd_is_stopped(pd)) goto fail;
        if (stream->count >= (size_t)XX_WINTERSOFT_MAX_MEMBERS) goto fail;

        if (!xx_wintersoft_read_at(self, self->base_address + offset, record, sizeof(record))) {
            goto fail;
        }

        /* Both sizes are written as u32 but read as signed; a negative one is
         * a rejection, not a four-gigabyte member. */
        uncompressed_size = (int64_t)(int32_t)xx_data_get_u32(record, 4, 0, false);
        compressed_size = (int64_t)(int32_t)xx_data_get_u32(record + 4, 4, 0, false);
        if ((uncompressed_size < 0) || (compressed_size < 0)) goto fail;
        if (uncompressed_size > XX_WINTERSOFT_MAX_DECODED) goto fail;

        data_offset = offset + (int64_t)XX_WINTERSOFT_RECORD_SIZE;
        if (!xx_wintersoft_range_within(span, data_offset, compressed_size)) {
            /* A truncated tail. The reference keeps what is really on the
             * device and stops there rather than discarding the whole
             * archive, and this follows it: the member is published with the
             * bytes that exist, so it lists, and its decode fails honestly
             * instead of the listing silently losing every earlier member.
             * The clamp is what keeps the published extent inside the span. */
            compressed_size = span - data_offset;
            if (compressed_size < 0) goto fail;
        }

        length = xx_rt_snprintf(name_buffer, sizeof(name_buffer), "%u.bin", (unsigned int)stream->count);
        if ((length <= 0) || ((size_t)length >= sizeof(name_buffer))) {
            goto fail;
        }
        name = xx_str_dup(name_buffer);
        if (!name) goto fail;

        xx_mem_zero(&member, sizeof(member));
        member.name = name;
        member.header_offset = self->base_address + offset;
        member.header_size = (int64_t)XX_WINTERSOFT_RECORD_SIZE;
        member.data_offset = self->base_address + data_offset;
        member.compressed_size = compressed_size;
        member.uncompressed_size = uncompressed_size;
        /* Per FILE, not per member - every member repeats the header's tag. */
        member.method = method;
        /* The container records no timestamps. */
        member.timestamp = 0U;
        member.is_folder = false;

        if (!xx_wintersoft_add(stream, &member)) goto fail;
        name = NULL;

        /* The STORED compressed size, not the decoder's stopping point, is
         * what positions the next record. */
        offset = data_offset + compressed_size;
    }

    if (stream->count == 0U) goto fail;

    /* Whatever is left after the last member's bytes is an overlay, so the
     * archive ends where the chain does. */
    stream->archive_size = (offset < span) ? offset : span;
    return stream;

fail:
    if (name) xx_str_free(name);
    xx_wintersoft_stream_free(stream);
    return NULL;
}

/* Decode one sized member. Wintersoft LZW writers can drop the final partial
 * byte containing low zero bits of END=0x100. The bounded zero-tail retry below
 * repairs only that final bit-buffer convention while preserving explicit END
 * and the exact declared decoded size. AHUFF remains unchanged. */
static bool xx_wintersoft_decode(Abstractformat *self, const xx_wintersoft_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd)
{
    uint8_t *input;
    uint8_t *output;
    size_t written = 0U;
    bool decoded;

    *out = NULL;
    *out_size = 0U;
    if (!self || !member) return false;
    if (pd && xx_pd_is_stopped(pd)) return false;
    if ((member->method != XX_WINTERSOFT_METHOD_LZW15V) && (member->method != XX_WINTERSOFT_METHOD_AHUFF)) {
        return false;
    }
    if ((member->compressed_size < 0) || (member->uncompressed_size < 0)) {
        return false;
    }
    if (member->compressed_size > XX_WINTERSOFT_MAX_DECODED) return false;
    if (member->uncompressed_size > XX_WINTERSOFT_MAX_DECODED) return false;

    /* A zero-length member is legal - the record simply records no bytes -
     * but both codecs refuse a zero output capacity, so it is answered here
     * with a one-byte allocation and a reported length of zero. */
    if (member->uncompressed_size == 0) {
        output = (uint8_t *)xx_mem_alloc(1U);
        if (!output) return false;
        *out = output;
        *out_size = 0U;
        return true;
    }
    if (member->compressed_size == 0) return false;

    input = (uint8_t *)xx_mem_alloc((size_t)member->compressed_size + 2U);
    if (!input) return false;
    if (!xx_wintersoft_read_at(self, member->data_offset, input, (size_t)member->compressed_size)) {
        xx_mem_free(input);
        return false;
    }
    if (pd && xx_pd_is_stopped(pd)) {
        xx_mem_free(input);
        return false;
    }

    output = (uint8_t *)xx_mem_alloc((size_t)member->uncompressed_size);
    if (!output) {
        xx_mem_free(input);
        return false;
    }

    if (member->method == XX_WINTERSOFT_METHOD_AHUFF) {
        decoded = xx_wintersoft_ahuff_decode_memory(input, (size_t)member->compressed_size, output, (size_t)member->uncompressed_size, &written);
    } else {
        decoded = xx_lzw15v_decode_memory(input, (size_t)member->compressed_size, output, (size_t)member->uncompressed_size, &written);
        /* Some Wintersoft writers flush only the complete bytes of the final
         * END=0x100 code. Two zero bytes complete that code's missing low bits.
         * The retry first applies the headerless codec's strict dictionary
         * grammar, exact output count, and an END that crosses physical EOF.
         * Its non-strict container decoder is used only after those checks.
         * The shared headerless decoder retains its original strict ending. */
        if (!decoded && !(pd && xx_pd_is_stopped(pd))) {
            size_t consumed = 0U, scanned = 0U;
            input[(size_t)member->compressed_size] = 0U;
            input[(size_t)member->compressed_size + 1U] = 0U;
            if (xx_lzw15v_scan_memory(input, (size_t)member->compressed_size + 2U, (size_t)member->uncompressed_size, &consumed, &scanned) &&
                scanned == (size_t)member->uncompressed_size && consumed > (size_t)member->compressed_size && !(pd && xx_pd_is_stopped(pd))) {
                decoded = xx_lzw15v_decode_memory(input, (size_t)member->compressed_size + 2U, output, (size_t)member->uncompressed_size, &written);
            }
        }
    }

    /* Both codecs already demand an exact fill; the second half of this test
     * is what makes that a property of this reader rather than of whichever
     * codec happens to be wired in. */
    if (!decoded || (written != (size_t)member->uncompressed_size)) {
        xx_mem_free(output);
        xx_mem_free(input);
        return false;
    }
    xx_mem_free(input);

    *out = output;
    *out_size = (size_t)member->uncompressed_size;
    return true;
}

/* ---------------------------------------------------------- lifecycle --- */

void xx_wintersoft_init(xx_wintersoft *archive, xx_io_device *device, int64_t base_address)
XX_ARCHIVE_INIT_BODY(archive, device, base_address, XX_ENDIAN_LITTLE, XX_FILE_TYPE_WINTERSOFT,
    "application/x-wintersoft", "wsa", xx_wintersoft, archive->format.destroy = xx_wintersoft_vtable_destroy;)

xx_wintersoft *xx_wintersoft_create(xx_io_device *device, int64_t base_address)
{
    xx_wintersoft *archive = (xx_wintersoft *)xx_mem_alloc(sizeof(*archive));

    if (!archive) return NULL;
    xx_wintersoft_init(archive, device, base_address);
    return archive;
}

void xx_wintersoft_destroy(xx_wintersoft *archive)
XX_ARCHIVE_DESTROY_BODY(archive)

void xx_wintersoft_free(xx_wintersoft *archive)
XX_ARCHIVE_FREE_BODY(archive, xx_wintersoft_destroy)

static void xx_wintersoft_vtable_destroy(Abstractformat *self)
{
    xx_wintersoft_destroy((xx_wintersoft *)self);
}

/* -------------------------------------------------------------- format -- */

bool xx_wintersoft_check_is_valid(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_VALID_BODY(xx_wintersoft_stream, xx_wintersoft_parse, xx_wintersoft_stream_free)
}

bool xx_wintersoft_handle_base_info(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_HANDLE_BASE_BODY(xx_wintersoft, xx_wintersoft_stream, xx_wintersoft_parse, xx_wintersoft_stream_free)
}

int64_t xx_wintersoft_get_format_size(Abstractformat *self, xx_pd_struct *pd)
{
    return xx_archive_size_cached(self, pd, 0, true);
}

uint64_t xx_wintersoft_get_number_of_archive_records(Abstractformat *self, xx_pd_struct *pd)
{
    if (!self || (!self->base_info_handled && !xx_format_handle_base_info(self, pd))) {
        return 0U;
    }
    return self->is_valid ? ((xx_wintersoft *)self)->number_of_records : 0U;
}

/* ------------------------------------------------------------- records -- */

static bool xx_wintersoft_set_record(xx_archive_record *record, const xx_wintersoft_member *member)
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

xx_archive_record_state *xx_wintersoft_create_archive_records_reading(Abstractformat *self, const xx_list_s *options, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_CREATE_BODY(xx_wintersoft_stream, xx_wintersoft_parse, xx_wintersoft_stream_free, xx_wintersoft_set_record)
}

const xx_archive_record *xx_wintersoft_get_current_archive_record(Abstractformat *self, xx_archive_record_state *state)
{
    return self && state && state->format == self && state->has_record ? &state->current_record : NULL;
}

bool xx_wintersoft_archive_record_move_to_next(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_NEXT_BODY(xx_wintersoft_stream, xx_wintersoft_set_record)
}

XX_ARCHIVE_DEFINE_DECODED_UNPACK_ADAPTERS(xx_wintersoft_unpack_current_archive_record_b14, xx_wintersoft_stream, xx_wintersoft_member, xx_wintersoft_decode, xx_wintersoft_path_safe)
bool xx_wintersoft_unpack_current_archive_record(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    return xx_archive_unpack_decoded_legacy(self, state, &xx_wintersoft_unpack_current_archive_record_b14_ops, pd);
}

void xx_wintersoft_free_archive_records_reading(Abstractformat *self, xx_archive_record_state *state)
{
    (void)self;
    xx_archive_record_state_free(state);
}
