/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Compaq ROMPAQ firmware images.
 *
 *   header, 0x48 bytes at offset 0, words little endian:
 *     0x00  i32      size of the whole ROM image (the plaintext length)
 *     0x04  u32      CRC-32 (zlib) of this header's DCL stream: the packed
 *                    bytes after the optional two-byte pad. In a bank chain
 *                    every bank header carries the CRC of its own stream.
 *                    Compared on extraction (imploded payloads only).
 *     0x08  u16      ROM id; the low 12 bits are the vendor's extension
 *     0x0a  u16      version; MUST be 0x0100 or 0x0101
 *     0x0c  7 bytes  image name; every byte MUST be 0-9 A-Z a-z
 *     0x13  u8       name terminator; MUST be zero
 *     0x14  0x27     ASCII date, NUL padded
 *     0x3b  u8       end of the date field; MUST be zero
 *     0x3c  u8       method: 1 = stored, 2 = PKWARE DCL implode
 *     0x3d  u16      part count; 0 = single part, otherwise a bank chain
 *     0x3f  i32      packed length of part 1; set if and only if the part
 *                    count is set
 *     0x43  u32      reserved; MUST be zero
 *     0x47  u8       reserved; MUST be zero
 *
 * There is no magic. The detector is the set of fixed zero bytes (0x13,
 * 0x3b, 0x43..0x46, 0x47), the two-valued version word, the two-valued
 * method byte, and a name field of seven alphanumerics -- together with the
 * rule that part count and part size are written as a pair or not at all.
 * Any one of those alone would match constantly, which is why the reference
 * publishes no carving signature for this format at all.
 *
 * The payload takes one of three shapes:
 *
 *   - part count non-zero: a bank chain. The container header IS the first
 *     bank header, so the stream starts at offset 0 and covers the whole
 *     file; each bank carries its own 0x48-byte header and its own complete
 *     DCL stream, and only the first header's image size states the total.
 *   - part count zero, method 2: one DCL stream at 0x48, preceded by a
 *     two-byte pad when the word at 0x48 is zero. A non-zero word there is
 *     already the DCL literal-mode/dictionary-bits pair and must stay in
 *     the stream.
 *   - part count zero, method 1: the image stored verbatim at 0x48.
 *
 * The container holds exactly one member, named after the header's name
 * field.
 */

#include "../../xx_archive_reader_common.h"
#include "../../xx_archive_unpack_helpers.h"
#include "../../xx_archive_reader_templates.h"
#include "../../xx_archive_record_helpers.h"
#include "../../xx_archive_name_policy.h"
#include "../../xx_format_io_helpers.h"
#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/algo/crc/xx_crc.h"
#include "xxfclib/formats/firmware/rompaq/xx_rompaq.h"
#include "../../common/xx_format_options.h"

#include "xxfclib/algo/store/xx_store.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/strings/xx_string.h"
#include "xxfclib/algo/rompaq/xx_rompaq.h"
#include "xxfclib/algo/dcl/xx_dcl.h"

#include <stdio.h>
#include "xxfclib/data/xx_data.h"

#define XX_ROMPAQ_COPY_CHUNK (64 * 1024)

typedef struct xx_rompaq_member_s {
    char *name;
    int64_t header_offset;
    int64_t header_size;
    int64_t data_offset;
    int64_t compressed_size;
    int64_t uncompressed_size;
    uint32_t method;
    uint64_t timestamp;
    bool is_folder;
} xx_rompaq_member;

typedef struct xx_rompaq_stream_s {
    xx_rompaq_member *items;
    size_t count;
    size_t index;
    int64_t archive_size;
} xx_rompaq_stream;

static void xx_rompaq_vtable_destroy(Abstractformat *self);

/* ------------------------------------------------------------- helpers -- */

static bool xx_rompaq_read_at(Abstractformat *self, int64_t offset, uint8_t *buffer, size_t size)
{
    return xx_format_read_exact_abs(self ? self->device : NULL, offset, buffer, size, SIZE_MAX);
}

static bool xx_rompaq_range_within(int64_t total, int64_t offset, int64_t size)
{
    return offset >= 0 && size >= 0 && offset <= total && size <= total - offset;
}

/* Refuse anything that would escape the extraction directory. */
static bool xx_rompaq_path_safe(const char *name)
{
    return xx_archive_name_policy_ok(name, XX_NAME_LEGACY_SLASH_PARENT);
}

static void xx_rompaq_stream_free(void *pointer)
{
    XX_ARCHIVE_STREAM_FREE_BODY(xx_rompaq_stream)
}

/* Append a member, taking ownership of @p name. */
static bool xx_rompaq_add(xx_rompaq_stream *stream, const xx_rompaq_member *member)
{
    xx_rompaq_member *grown = (xx_rompaq_member *)xx_mem_realloc(stream->items, sizeof(*grown) * (stream->count + 1U));

    if (!grown) return false;
    stream->items = grown;
    stream->items[stream->count++] = *member;
    return true;
}

#define XX_ROMPAQ_HEADER_SIZE 0x48
#define XX_ROMPAQ_OFFSET_SIZE 0x00
#define XX_ROMPAQ_OFFSET_ROMID 0x08
#define XX_ROMPAQ_OFFSET_VERSION 0x0a
#define XX_ROMPAQ_OFFSET_NAME 0x0c
#define XX_ROMPAQ_NAME_SIZE 7
#define XX_ROMPAQ_OFFSET_NAME_TERMINATOR 0x13
#define XX_ROMPAQ_OFFSET_DATE_END 0x3b
#define XX_ROMPAQ_OFFSET_METHOD 0x3c
#define XX_ROMPAQ_OFFSET_PARTCOUNT 0x3d
#define XX_ROMPAQ_OFFSET_PARTSIZE 0x3f
#define XX_ROMPAQ_OFFSET_RESERVED1 0x43
#define XX_ROMPAQ_OFFSET_RESERVED2 0x47
#define XX_ROMPAQ_VERSION_100 0x0100U
#define XX_ROMPAQ_VERSION_101 0x0101U
#define XX_ROMPAQ_METHOD_STORED 1U
#define XX_ROMPAQ_METHOD_IMPLODE 2U
#define XX_ROMPAQ_MAX_MEMBERS 1
#define XX_ROMPAQ_MAX_IMAGE_SIZE ((int64_t)0x4000000)
#define XX_ROMPAQ_MAX_STREAM ((int64_t)0x4000000)

/* Forward declarations: the parse and the decode
 * call into each other's helpers. */
static bool xx_rompaq_is_name_character(uint8_t character);
static xx_rompaq_stream *xx_rompaq_parse(Abstractformat *self, xx_pd_struct *pd);
static bool xx_rompaq_decode(Abstractformat *self, const xx_rompaq_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd);

/* The container's own method numbers, published unchanged. */
/* One image, always. */
/* A ROM image is a handful of megabytes in practice; the ceiling only bounds
 * what a corrupt size field may ask the decode to allocate. */
/* The packed side is bounded separately because a chained image's stream is
 * the WHOLE file: without this a file with a valid header and a gigabyte of
 * tail would be read into memory before the decoder ever refused it. */

static bool xx_rompaq_is_name_character(uint8_t character)
{
    /* Exactly the class the reference implementation tests: 0-9 A-Z a-z.
     * Widening it to "printable" would cost most of what this format has in
     * place of a magic, since the seven-byte field is otherwise free. */
    return (character >= (uint8_t)'0' && character <= (uint8_t)'9') || (character >= (uint8_t)'A' && character <= (uint8_t)'Z') ||
           (character >= (uint8_t)'a' && character <= (uint8_t)'z');
}

static xx_rompaq_stream *xx_rompaq_parse(Abstractformat *self, xx_pd_struct *pd)
{
    xx_rompaq_stream *stream = NULL;
    xx_rompaq_member member;
    /* The header plus the two-byte probe the payload path needs. */
    uint8_t header[XX_ROMPAQ_HEADER_SIZE + 2];
    uint8_t selector[2];
    char name_buffer[XX_ROMPAQ_NAME_SIZE + 1];
    int64_t total;
    int64_t span;
    int64_t image_size;
    int64_t part_size;
    int64_t data_offset;
    int64_t stream_size;
    int32_t index;
    uint32_t method;
    uint16_t version;
    uint16_t part_count;

    if (!self || !self->device || self->base_address < 0) return NULL;
    total = xx_io_total_size(self->device);
    if (total < self->base_address) return NULL;
    span = total - self->base_address;
    if (span < (int64_t)sizeof(header)) return NULL;
    if (pd && xx_pd_is_stopped(pd)) return NULL;
    if (!xx_rompaq_read_at(self, self->base_address, header, sizeof(header))) {
        return NULL;
    }

    /* Read as a signed 32-bit value by the reference, so the top bit set is
     * nonsense rather than a four-gigabyte ROM. */
    if (xx_data_get_u32(header + XX_ROMPAQ_OFFSET_SIZE, 4, 0, false) > 0x7fffffffU) {
        return NULL;
    }
    image_size = (int64_t)xx_data_get_u32(header + XX_ROMPAQ_OFFSET_SIZE, 4, 0, false);
    if (image_size <= 0 || image_size > XX_ROMPAQ_MAX_IMAGE_SIZE) return NULL;

    version = xx_data_get_u16(header + XX_ROMPAQ_OFFSET_VERSION, 2, 0, false);
    if (version != (uint16_t)XX_ROMPAQ_VERSION_100 && version != (uint16_t)XX_ROMPAQ_VERSION_101) {
        return NULL;
    }

    method = (uint32_t)header[XX_ROMPAQ_OFFSET_METHOD];
    if (method != XX_ROMPAQ_METHOD_STORED && method != XX_ROMPAQ_METHOD_IMPLODE) {
        return NULL;
    }

    /* The four fixed zero bytes are the backbone of the detector: this
     * format has no magic, and the version word plus the method byte are
     * only three constrained bytes out of 0x48. Dropping any of these -- the
     * reserved dword especially, which looks like slack -- makes the reader
     * claim unrelated binaries. */
    if (header[XX_ROMPAQ_OFFSET_NAME_TERMINATOR] != 0U) return NULL;
    if (header[XX_ROMPAQ_OFFSET_DATE_END] != 0U) return NULL;
    if (header[XX_ROMPAQ_OFFSET_RESERVED2] != 0U) return NULL;
    if (xx_data_get_u32(header + XX_ROMPAQ_OFFSET_RESERVED1, 4, 0, false) != 0U) {
        return NULL;
    }

    /* The name field is fixed width: all seven bytes carry name characters
     * and the terminator lives outside it, so the whole field is read. */
    for (index = 0; index < XX_ROMPAQ_NAME_SIZE; ++index) {
        uint8_t character = header[XX_ROMPAQ_OFFSET_NAME + index];

        if (!xx_rompaq_is_name_character(character)) return NULL;
        name_buffer[index] = (char)character;
    }
    name_buffer[XX_ROMPAQ_NAME_SIZE] = '\0';

    part_count = xx_data_get_u16(header + XX_ROMPAQ_OFFSET_PARTCOUNT, 2, 0, false);
    if (xx_data_get_u32(header + XX_ROMPAQ_OFFSET_PARTSIZE, 4, 0, false) > 0x7fffffffU) {
        return NULL;
    }
    part_size = (int64_t)xx_data_get_u32(header + XX_ROMPAQ_OFFSET_PARTSIZE, 4, 0, false);
    /* Part count and part size are written together or not at all. The pair
     * rule is worth more than either field on its own: it is a two-way
     * consistency check across six bytes that a random header fails. */
    if (part_count != 0U) {
        if (part_size <= 0) return NULL;
    } else if (part_size != 0) {
        return NULL;
    }

    if (part_count != 0U) {
        /* The chain restarts at offset 0: the container header IS the first
         * bank header, so the whole file is the stream. */
        if (part_size > span - (int64_t)sizeof(header)) return NULL;
        data_offset = 0;
        stream_size = span;
    } else if (method == XX_ROMPAQ_METHOD_IMPLODE) {
        data_offset = XX_ROMPAQ_HEADER_SIZE;
        /* A zero word here is padding; a non-zero word is already the DCL
         * selector pair and must stay in the stream. */
        if (xx_data_get_u16(header + XX_ROMPAQ_HEADER_SIZE, 2, 0, false) == 0U) {
            data_offset += 2;
        }
        if (span - data_offset < 3) return NULL;
        if (!xx_rompaq_read_at(self, self->base_address + data_offset, selector, sizeof(selector))) {
            return NULL;
        }
        /* The DCL prelude: literal mode 0 or 1, dictionary 4..6 bits. Three
         * more constrained bytes, and the only check that looks at the
         * payload at all -- which for a format with no magic is worth
         * keeping even though the decoder would repeat it. */
        if (selector[0] > 1U) return NULL;
        if (selector[1] < 4U || selector[1] > 6U) return NULL;
        stream_size = span - data_offset;
    } else {
        /* Stored: the image must actually be present behind the header. */
        if (span - (int64_t)XX_ROMPAQ_HEADER_SIZE < image_size) return NULL;
        data_offset = XX_ROMPAQ_HEADER_SIZE;
        stream_size = image_size;
    }

    if (stream_size < 1 || stream_size > XX_ROMPAQ_MAX_STREAM) return NULL;
    if (!xx_rompaq_range_within(span, data_offset, stream_size)) return NULL;

    stream = (xx_rompaq_stream *)xx_mem_alloc(sizeof(*stream));
    if (!stream) return NULL;
    xx_mem_zero(stream, sizeof(*stream));

    xx_mem_zero(&member, sizeof(member));
    member.name = xx_str_dup(name_buffer);
    if (!member.name) goto fail;
    member.header_offset = self->base_address;
    member.header_size = XX_ROMPAQ_HEADER_SIZE;
    member.data_offset = self->base_address + data_offset;
    member.compressed_size = stream_size;
    member.uncompressed_size = image_size;
    /* The container's own method number. The chained/single distinction is
     * NOT folded in here: decode reads the part count back from the header
     * so that a listing shows what the archive says. */
    member.method = method;
    /* The header's date is free-form ASCII, not a packed stamp; there is no
     * numeric timestamp to publish. */
    member.timestamp = 0U;
    member.is_folder = false;
    if (!xx_rompaq_add(stream, &member)) {
        xx_str_free(member.name);
        goto fail;
    }

    if (pd && xx_pd_is_stopped(pd)) goto fail;
    stream->archive_size = data_offset + stream_size;
    return stream;

fail:
    xx_rompaq_stream_free(stream);
    return NULL;
}

/* The method byte alone does not say how the payload is shaped: a chained
 * image and a single-part image both declare method 2 and differ only in the
 * part count. The count is read back from the container header here rather
 * than smuggled through member->method, so the published method stays the
 * container's own number and this function stays free of side effects. */
/* The checksum at +0x04 of every header. Measured on the corpus: 16 of 16
 * single-part images and 113 of 113 banks of the 23 chained images carry the
 * zlib CRC-32 (start 0) of their imploded stream, the two-byte zero pad
 * excluded. No stored (method 1) payload exists in the corpus, so a stored
 * payload is not compared. The walk mirrors xx_rompaq_decode_memory; a chain
 * it cannot follow is left for that decoder to refuse.
 * Returns false only on a proven mismatch. */
static bool xx_rompaq_chain_crc_ok(const uint8_t *input, size_t input_size)
{
    size_t offset = 0U;

    while (offset < input_size) {
        size_t payload;
        size_t part_size;
        uint32_t part_raw;

        if (input_size < XX_ROMPAQ_HEADER_SIZE || offset > input_size - XX_ROMPAQ_HEADER_SIZE) return true;
        part_raw = xx_data_get_u32(input + offset + XX_ROMPAQ_OFFSET_PARTSIZE, 4, 0, false);
        if (part_raw > 0x7fffffffU) return true;
        part_size = (size_t)part_raw;
        payload = offset + XX_ROMPAQ_HEADER_SIZE;
        if (input[offset + XX_ROMPAQ_OFFSET_METHOD] == (uint8_t)XX_ROMPAQ_METHOD_IMPLODE) {
            if (payload > input_size - 2U) return true;
            if (xx_data_get_u16(input + payload, 2, 0, false) == 0U) payload += 2U;
            if (part_size == 0U || part_size > input_size - payload) return true;
            if (xx_crc32_calc(0U, input + payload, part_size) != xx_data_get_u32(input + offset + 4U, 4, 0, false)) return false;
        } else if (part_size > input_size - payload) {
            return true;
        }
        offset = payload + part_size;
    }
    return true;
}

static bool xx_rompaq_decode(Abstractformat *self, const xx_rompaq_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd)
{
    uint8_t header[XX_ROMPAQ_HEADER_SIZE];
    uint8_t *input;
    uint8_t *output;
    size_t written = 0U;
    uint16_t part_count;
    bool ok;

    *out = NULL;
    *out_size = 0U;
    if (!self || !member) return false;
    if (pd && xx_pd_is_stopped(pd)) return false;
    /* An unimplemented method must fail rather than fall back to a stored
     * copy: handing a caller imploded firmware labelled as the ROM image is
     * exactly the failure the caller cannot detect. */
    if (member->method != XX_ROMPAQ_METHOD_STORED && member->method != XX_ROMPAQ_METHOD_IMPLODE) {
        return false;
    }
    if (member->uncompressed_size < 1 || member->uncompressed_size > XX_ROMPAQ_MAX_IMAGE_SIZE) {
        return false;
    }
    if (member->compressed_size < 1 || member->compressed_size > XX_ROMPAQ_MAX_STREAM) {
        return false;
    }

    if (!xx_rompaq_read_at(self, member->header_offset, header, sizeof(header))) {
        return false;
    }
    part_count = xx_data_get_u16(header + XX_ROMPAQ_OFFSET_PARTCOUNT, 2, 0, false);

    input = (uint8_t *)xx_mem_alloc((size_t)member->compressed_size);
    if (!input) return false;
    if (!xx_rompaq_read_at(self, member->data_offset, input, (size_t)member->compressed_size)) {
        xx_mem_free(input);
        return false;
    }
    if (pd && xx_pd_is_stopped(pd)) {
        xx_mem_free(input);
        return false;
    }
    /* The stored CRC covers packed bytes, so it is settled before decoding.
     * For a single-part image member->data_offset already points past the
     * pad, so `input` is exactly the stream the CRC was taken over. */
    if (part_count != 0U ? !xx_rompaq_chain_crc_ok(input, (size_t)member->compressed_size)
                         : (member->method == XX_ROMPAQ_METHOD_IMPLODE &&
                            xx_crc32_calc(0U, input, (size_t)member->compressed_size) != xx_data_get_u32(header + 4, 4, 0, false))) {
        xx_mem_free(input);
        xx_pd_set_error(pd, XXFC_ERR_INVALID_ARG, "ROMPAQ stream CRC-32 mismatch");
        return false;
    }

    output = (uint8_t *)xx_mem_alloc((size_t)member->uncompressed_size);
    if (!output) {
        xx_mem_free(input);
        return false;
    }

    if (part_count != 0U) {
        /* The chain decoder is handed the whole file: the first bank header
         * is the container header, and every bank after it carries its own.
         * It succeeds only when the chain lands exactly on the end of the
         * input and produces exactly the image size. */
        ok = xx_rompaq_decode_memory(input, (size_t)member->compressed_size, output, (size_t)member->uncompressed_size, &written);
    } else if (member->method == XX_ROMPAQ_METHOD_IMPLODE) {
        ok = xx_dcl_decode_memory(input, (size_t)member->compressed_size, output, (size_t)member->uncompressed_size, &written);
    } else {
        /* Stored: parse only publishes this shape when the two lengths
         * agree, so a disagreement means the member was not built here. */
        ok = (member->compressed_size == member->uncompressed_size);
        if (ok) {
            xx_rt_memcpy(output, input, (size_t)member->uncompressed_size);
            written = (size_t)member->uncompressed_size;
        }
    }

    if (!ok || written != (size_t)member->uncompressed_size) {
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

void xx_rompaq_init(xx_rompaq *archive, xx_io_device *device, int64_t base_address)
XX_ARCHIVE_INIT_BODY(archive, device, base_address, XX_ENDIAN_LITTLE, XX_FILE_TYPE_ROMPAQ,
    "application/x-rompaq", "rom", xx_rompaq, archive->format.destroy = xx_rompaq_vtable_destroy;)

xx_rompaq *xx_rompaq_create(xx_io_device *device, int64_t base_address)
XX_ARCHIVE_CREATE_EARLY_BODY(xx_rompaq, archive, xx_rompaq_init, device, base_address)

void xx_rompaq_destroy(xx_rompaq *archive)
XX_ARCHIVE_DESTROY_BODY(archive)

void xx_rompaq_free(xx_rompaq *archive)
{
    if (!archive) return;
    xx_rompaq_destroy(archive);
    xx_mem_free(archive);
}

static void xx_rompaq_vtable_destroy(Abstractformat *self)
{
    xx_rompaq_destroy((xx_rompaq *)self);
}

/* -------------------------------------------------------------- format -- */

bool xx_rompaq_check_is_valid(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_VALID_BODY(xx_rompaq_stream, xx_rompaq_parse, xx_rompaq_stream_free)
}

bool xx_rompaq_handle_base_info(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_HANDLE_BASE_BODY(xx_rompaq, xx_rompaq_stream, xx_rompaq_parse, xx_rompaq_stream_free)
}

int64_t xx_rompaq_get_format_size(Abstractformat *self, xx_pd_struct *pd)
{
    return xx_archive_size_cached(self, pd, 0, true);
}

uint64_t xx_rompaq_get_number_of_archive_records(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_COUNT_CACHED_BODY(self, pd, ((xx_rompaq *)self)->number_of_records, true)
}

/* ------------------------------------------------------------- records -- */

static bool xx_rompaq_set_record(xx_archive_record *record, const xx_rompaq_member *member)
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

xx_archive_record_state *xx_rompaq_create_archive_records_reading(Abstractformat *self, const xx_list_s *options, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_CREATE_BODY(xx_rompaq_stream, xx_rompaq_parse, xx_rompaq_stream_free, xx_rompaq_set_record)
}

const xx_archive_record *xx_rompaq_get_current_archive_record(Abstractformat *self, xx_archive_record_state *state)
{
    return self && state && state->format == self && state->has_record ? &state->current_record : NULL;
}

bool xx_rompaq_archive_record_move_to_next(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_NEXT_BODY(xx_rompaq_stream, xx_rompaq_set_record)
}

XX_ARCHIVE_DEFINE_DECODED_UNPACK_ADAPTERS(xx_rompaq_unpack, xx_rompaq_stream, xx_rompaq_member, xx_rompaq_decode, xx_rompaq_path_safe)
bool xx_rompaq_unpack_current_archive_record(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    return xx_archive_unpack_decoded_legacy(self, state, &xx_rompaq_unpack_ops, pd);
}

void xx_rompaq_free_archive_records_reading(Abstractformat *self, xx_archive_record_state *state)
{
    (void)self;
    xx_archive_record_state_free(state);
}
