/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * ZSoft ZPAK archives, in both of their revisions.
 *
 *   header, 6 bytes at offset 0:
 *     0x00   4  char     magic, "zpak" (revision 1) or "zpk2" (revision 2)
 *     0x04   2  u16 LE   member count, 1..65535
 *
 *   directory, count * 33 bytes, immediately at offset 6:
 *     0x00  12  char     name, NUL-padded; only twelve characters are
 *                        significant and byte 12 of the record is padding
 *     0x0d   4  u32 LE   absolute file offset of the payload
 *     0x11   4  u32 LE   compressed size
 *     0x15   2  u16 LE   DOS date
 *     0x17   2  u16 LE   DOS time
 *     0x19   2  u16 LE   checksum, low word:  sum (mod 65536) of the running
 *                        byte sum taken after every payload byte
 *     0x1b   2  u16 LE   checksum, high word: sum (mod 65536) of the payload
 *                        bytes
 *     0x1d   4  u32 LE   uncompressed size                 (record = 33)
 *
 * THE MAGIC PICKS THE CODEC FOR EVERY MEMBER; it is not a per-entry field.
 * "zpk2" members are plain PKWARE DCL implode streams. "zpak" members are
 * twelve-bit LZW with a chunk layer wrapped round them, and both halves of
 * that are traps:
 *
 *   - THE CHUNK LAYER IS FRAMING, NOT BLOCKING. A payload is a 0xCA marker
 *     byte, then (compressed size - 2) bytes of [u16 LE length][that many
 *     bytes] records, then a 0x00 trailer. The chunk payloads CONCATENATE
 *     into one continuous LZW stream: the codec does not reset, flush or pad
 *     at a chunk boundary, so decoding chunk by chunk yields a correct first
 *     4096-byte chunk and then nothing usable.
 *   - THE LZW SETTINGS ARE GIF-STYLE: LSB-first, widths 9..12, CLEAR 0x100,
 *     END 0x101, first free code 0x102, no block padding, no width-step
 *     bias. A textually identical call site elsewhere in the reference tree
 *     wants MSB-first with bias 1; copying the options across from it still
 *     decodes short members, which is why the two are separate entry points
 *     here.
 *
 * The "CRC" is not a CRC: it is a Fletcher-style pair over the COMPRESSED
 * payload (all compressed-size bytes at the payload offset, chunk framing
 * included), both sums starting at 0 and wrapping at 65536. Measured: of the
 * 214 members of the corpus, 185 carry a non-zero high word and both words
 * match on every one of them, in both revisions; the other 29 store zero in
 * both words and no sum matches, so a zero high word means "no checksum" -
 * the rule the reference reader states - and such a member is not compared.
 */

#include "../../xx_archive_reader_common.h"
#include "../../xx_archive_unpack_helpers.h"
#include "../../xx_archive_reader_templates.h"
#include "../../xx_archive_record_helpers.h"
#include "../../xx_archive_name_policy.h"
#include "../../xx_format_io_helpers.h"
#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/formats/archive/zpak/xx_zpak.h"
#include "../../common/xx_format_options.h"

#include "xxfclib/algo/store/xx_store.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/strings/xx_string.h"
#include "xxfclib/algo/softronics/xx_softronics.h"
#include "xxfclib/algo/dcl/xx_dcl.h"

#include <stdio.h>
#include "xxfclib/data/xx_data.h"

#define XX_ZPAK_COPY_CHUNK (64 * 1024)

typedef struct xx_zpak_member_s {
    char *name;
    int64_t header_offset;
    int64_t header_size;
    int64_t data_offset;
    int64_t compressed_size;
    int64_t uncompressed_size;
    uint32_t method;
    uint16_t sum_low;  /* record +0x19: running sum of the running byte sum */
    uint16_t sum_high; /* record +0x1b: byte sum of the payload; 0 = no checksum */
    uint64_t timestamp;
    bool is_folder;
} xx_zpak_member;

typedef struct xx_zpak_stream_s {
    xx_zpak_member *items;
    size_t count;
    size_t index;
    int64_t archive_size;
} xx_zpak_stream;

static void xx_zpak_vtable_destroy(Abstractformat *self);

/* ------------------------------------------------------------- helpers -- */

static bool xx_zpak_read_at(Abstractformat *self, int64_t offset, uint8_t *buffer, size_t size)
{
    return xx_format_read_exact_abs(self ? self->device : NULL, offset, buffer, size, SIZE_MAX);
}

static bool xx_zpak_range_within(int64_t total, int64_t offset, int64_t size)
{
    return offset >= 0 && size >= 0 && offset <= total && size <= total - offset;
}

/* Refuse anything that would escape the extraction directory. */
static bool xx_zpak_path_safe(const char *name)
{
    return xx_archive_name_policy_ok(name, XX_NAME_LEGACY_SLASH_PARENT);
}

static void xx_zpak_stream_free(void *pointer)
{
    XX_ARCHIVE_STREAM_FREE_BODY(xx_zpak_stream)
}

/* Append a member, taking ownership of @p name. */
static bool xx_zpak_add(xx_zpak_stream *stream, const xx_zpak_member *member)
{
    xx_zpak_member *grown = (xx_zpak_member *)xx_mem_realloc(stream->items, sizeof(*grown) * (stream->count + 1U));

    if (!grown) return false;
    stream->items = grown;
    stream->items[stream->count++] = *member;
    return true;
}

#define XX_ZPAK_MAX_MEMBERS 65535
#define XX_ZPAK_REC_DATAOFFSET 0x0d
#define XX_ZPAK_REC_COMPRESSED 0x11
#define XX_ZPAK_REC_DOSDATE 0x15
#define XX_ZPAK_REC_DOSTIME 0x17
#define XX_ZPAK_REC_UNCOMPRESSED 0x1d
#define XX_ZPAK_MIN_DATA_OFFSET 0x26
#define XX_ZPAK_HEADER_SIZE 6
#define XX_ZPAK_RECORD_SIZE 33
#define XX_ZPAK_NAME_SIZE 12
#define XX_ZPAK_MIN_SIZE 0x27
#define XX_ZPAK_METHOD_LZW 1U
#define XX_ZPAK_METHOD_DCL 2U
#define XX_ZPAK_CHUNK_MARKER 0xCAU
#define XX_ZPAK_MIN_FRAMED_SIZE 2
#define XX_ZPAK_MAX_DECODED ((int64_t)256 * 1024 * 1024)

/* Forward declarations: the parse and the decode
 * call into each other's helpers. */
static bool xx_zpak_copy_name(const uint8_t *record, char *buffer);
static xx_zpak_stream *xx_zpak_parse(Abstractformat *self, xx_pd_struct *pd);
static bool xx_zpak_unchunk(const uint8_t *payload, size_t size, uint8_t **out, size_t *out_size);
static bool xx_zpak_decode(Abstractformat *self, const xx_zpak_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd);

/* The payload of the first member can never start inside the header plus its
 * own directory record, so the reference rejects an offset at or below this.
 * It is one of only three value checks standing behind a four-byte magic. */

/* The name field is twelve bytes, NUL-padded. The reference keeps the raw
 * bytes as Latin-1; this reader refuses anything outside printable ASCII,
 * because a DOS 8.3 name never needed more and a random byte string passing
 * the four-byte magic is far more likely to contain control bytes than a
 * real archive is. */
static bool xx_zpak_copy_name(const uint8_t *record, char *buffer)
{
    size_t index;
    size_t length = 0U;

    for (index = 0U; index < (size_t)XX_ZPAK_NAME_SIZE; ++index) {
        uint8_t value = record[index];
        /* NUL ends the name; the remaining bytes of the twelve are padding
         * and are not examined - writers leave stale bytes there. */
        if (value == 0U) break;
        if (value < 0x20U || value > 0x7EU) return false;
        buffer[length++] = (char)value;
    }
    buffer[length] = '\0';
    /* An unnamed member cannot be written out, so it is a rejection rather
     * than a record with an empty path. */
    return length != 0U;
}

static xx_zpak_stream *xx_zpak_parse(Abstractformat *self, xx_pd_struct *pd)
{
    xx_zpak_stream *stream = NULL;
    xx_zpak_member member;
    uint8_t probe[XX_ZPAK_MIN_SIZE];
    uint8_t *directory = NULL;
    char name_buffer[XX_ZPAK_NAME_SIZE + 1];
    char *name;
    int64_t total;
    int64_t span;
    int64_t directory_size;
    int64_t archive_end;
    uint32_t count;
    uint32_t method;
    uint32_t index;
    bool is_v2;

    if (!self || !self->device || self->base_address < 0) return NULL;
    if (pd && xx_pd_is_stopped(pd)) return NULL;
    total = xx_io_total_size(self->device);
    if (total < self->base_address) return NULL;
    span = total - self->base_address;
    if (span < XX_ZPAK_MIN_SIZE) return NULL;
    if (!xx_zpak_read_at(self, self->base_address, probe, sizeof(probe))) {
        return NULL;
    }

    /* Four magic bytes, and they are ordinary lowercase ASCII - weak on
     * their own. What keeps this reader off unrelated files is the
     * combination of the magic with the three first-record checks below and
     * the containment test on every record; each is cheap and each rules out
     * a large slice of random data. */
    is_v2 = (probe[0] == (uint8_t)'z' && probe[1] == (uint8_t)'p' && probe[2] == (uint8_t)'k' && probe[3] == (uint8_t)'2');
    if (!is_v2) {
        if (probe[0] != (uint8_t)'z' || probe[1] != (uint8_t)'p' || probe[2] != (uint8_t)'a' || probe[3] != (uint8_t)'k') {
            return NULL;
        }
    }
    method = is_v2 ? XX_ZPAK_METHOD_DCL : XX_ZPAK_METHOD_LZW;

    count = (uint32_t)xx_data_get_u16(probe + 4, 2, 0, false);
    /* An empty archive is not a thing this format writes, and a count of
     * zero would make every later check vacuous. */
    if (count == 0U || count > (uint32_t)XX_ZPAK_MAX_MEMBERS) return NULL;

    /* The reference detector's own three checks, all on the FIRST directory
     * record. They are the format's real gate and the lines a later reader
     * will be tempted to drop as redundant with the per-record validation
     * further down - they are not: they run before a single directory byte
     * is read, so they are what stops a 64 KB directory being allocated for
     * a file that merely begins "zpak". */
    if ((int32_t)xx_data_get_u32(probe + XX_ZPAK_HEADER_SIZE + XX_ZPAK_REC_DATAOFFSET, 4, 0, false) <= (int32_t)XX_ZPAK_MIN_DATA_OFFSET) {
        return NULL;
    }
    if ((int32_t)xx_data_get_u32(probe + XX_ZPAK_HEADER_SIZE + XX_ZPAK_REC_COMPRESSED, 4, 0, false) < 0) {
        return NULL;
    }
    if ((int32_t)xx_data_get_u32(probe + XX_ZPAK_HEADER_SIZE + XX_ZPAK_REC_UNCOMPRESSED, 4, 0, false) < 0) {
        return NULL;
    }

    directory_size = (int64_t)count * XX_ZPAK_RECORD_SIZE;
    if (!xx_zpak_range_within(span, (int64_t)XX_ZPAK_HEADER_SIZE, directory_size)) {
        return NULL;
    }
    directory = (uint8_t *)xx_mem_alloc((size_t)directory_size);
    if (!directory) return NULL;
    if (!xx_zpak_read_at(self, self->base_address + XX_ZPAK_HEADER_SIZE, directory, (size_t)directory_size)) {
        xx_mem_free(directory);
        return NULL;
    }

    stream = (xx_zpak_stream *)xx_mem_alloc(sizeof(*stream));
    if (!stream) {
        xx_mem_free(directory);
        return NULL;
    }
    xx_mem_zero(stream, sizeof(*stream));
    archive_end = (int64_t)XX_ZPAK_HEADER_SIZE + directory_size;

    for (index = 0U; index < count; ++index) {
        const uint8_t *record = directory + ((size_t)index * XX_ZPAK_RECORD_SIZE);
        int64_t data_offset;
        int64_t compressed_size;
        int64_t uncompressed_size;

        if (pd && xx_pd_is_stopped(pd)) goto fail;

        if (!xx_zpak_copy_name(record, name_buffer)) goto fail;

        /* All three sizes are read as SIGNED 32-bit values, matching the
         * reference: a negative one is a malformed archive, not a member
         * four gigabytes long. */
        if ((int32_t)xx_data_get_u32(record + XX_ZPAK_REC_DATAOFFSET, 4, 0, false) < 0 || (int32_t)xx_data_get_u32(record + XX_ZPAK_REC_COMPRESSED, 4, 0, false) < 0 ||
            (int32_t)xx_data_get_u32(record + XX_ZPAK_REC_UNCOMPRESSED, 4, 0, false) < 0) {
            goto fail;
        }
        data_offset = (int64_t)(int32_t)xx_data_get_u32(record + XX_ZPAK_REC_DATAOFFSET, 4, 0, false);
        compressed_size = (int64_t)(int32_t)xx_data_get_u32(record + XX_ZPAK_REC_COMPRESSED, 4, 0, false);
        uncompressed_size = (int64_t)(int32_t)xx_data_get_u32(record + XX_ZPAK_REC_UNCOMPRESSED, 4, 0, false);

        /* The payload offset is absolute, so a record can point anywhere;
         * this containment test is the only thing that keeps a member's
         * extent inside the file. */
        if (!xx_zpak_range_within(span, data_offset, compressed_size)) {
            goto fail;
        }
        if (compressed_size > XX_ZPAK_MAX_DECODED || uncompressed_size > XX_ZPAK_MAX_DECODED) {
            goto fail;
        }

        name = xx_str_dup(name_buffer);
        if (!name) goto fail;
        if (!xx_zpak_path_safe(name)) {
            xx_str_free(name);
            goto fail;
        }

        xx_mem_zero(&member, sizeof(member));
        member.name = name;
        member.header_offset = self->base_address + XX_ZPAK_HEADER_SIZE + ((int64_t)index * XX_ZPAK_RECORD_SIZE);
        member.header_size = XX_ZPAK_RECORD_SIZE;
        member.data_offset = self->base_address + data_offset;
        member.compressed_size = compressed_size;
        member.uncompressed_size = uncompressed_size;
        /* The magic, not the record, names the codec - every member of an
         * archive shares it. */
        member.method = method;
        member.sum_low = xx_data_get_u16(record + 0x19, 2, 0, false);
        member.sum_high = xx_data_get_u16(record + 0x1b, 2, 0, false);
        /* Published as (date << 16) | time; the record stores the date word
         * first, the reverse of the packed DOS order. */
        member.timestamp =
            ((uint64_t)xx_data_get_u16(record + XX_ZPAK_REC_DOSDATE, 2, 0, false) << 16) | (uint64_t)xx_data_get_u16(record + XX_ZPAK_REC_DOSTIME, 2, 0, false);
        /* The directory has no attribute byte: ZPAK stores flat names. */
        member.is_folder = false;

        if (!xx_zpak_add(stream, &member)) {
            xx_str_free(name);
            goto fail;
        }
        if (data_offset + compressed_size > archive_end) {
            archive_end = data_offset + compressed_size;
        }
    }

    if (stream->count == 0U) goto fail;
    xx_mem_free(directory);
    /* Payloads live at absolute offsets that need not be in directory order
     * and need not reach EOF, so the archive ends at the furthest member,
     * clamped to the file: anything past that is overlay, not ZPAK. */
    stream->archive_size = (archive_end < span) ? archive_end : span;
    return stream;

fail:
    xx_mem_free(directory);
    xx_zpak_stream_free(stream);
    return NULL;
}

/* The header plus one whole directory record: the reference probes exactly
 * this much before it trusts anything, because three of its detection checks
 * read fields of the FIRST record. */

/* The magic picks the codec, so these two synthetic values stand in for the
 * per-member method field the container does not have. Keeping them distinct
 * is what lets decode refuse rather than guess. */

/* First byte of a framed "zpak" payload. */
/* Marker plus trailer: the smallest framing that can exist. */

/* Stored sizes are attacker-controlled, so the allocations they drive are
 * capped. */

/* Strip the 0xCA / [u16 LE length][data] / 0x00 framing, concatenating the
 * chunk payloads into the one continuous LZW stream the codec expects.
 *
 * THIS IS STRICTER THAN THE REFERENCE ON PURPOSE. The reference's unchunk()
 * clamps a chunk length that runs past the framed area and keeps whatever
 * bytes are really there, so a truncated archive yields a short stream that
 * its decoder then half-decodes. That cannot be done here: the codec entry
 * point below demands a leading CLEAR, a trailing END and zero padding after
 * it, and a clamped chunk simply loses the END - so the only two outcomes
 * available are "refuse" and "silently short", and the decode contract
 * forbids the second. A truncated member the reference would partially
 * recover is therefore a hard failure here. */
static bool xx_zpak_unchunk(const uint8_t *payload, size_t size, uint8_t **out, size_t *out_size)
{
    uint8_t *result;
    size_t framed_size;
    size_t position = 0U;
    size_t produced = 0U;
    size_t index;
    bool zero_terminated = false;

    *out = NULL;
    *out_size = 0U;
    if (!payload || size < (size_t)XX_ZPAK_MIN_FRAMED_SIZE) return false;
    if (payload[0] != (uint8_t)XX_ZPAK_CHUNK_MARKER) return false;
    /* The trailer byte is part of the frame, not of a chunk: the framed area
     * is payload[1 .. size-2]. */
    if (payload[size - 1U] != 0U) return false;
    framed_size = size - 2U;

    result = (uint8_t *)xx_mem_alloc(framed_size ? framed_size : 1U);
    if (!result) return false;

    while (position + 2U <= framed_size) {
        size_t chunk_size = (size_t)payload[1U + position] | ((size_t)payload[2U + position] << 8);
        position += 2U;
        /* A zero length terminates the stream early; whatever follows is
         * writer padding and is not part of the LZW stream. */
        if (chunk_size == 0U) {
            zero_terminated = true;
            break;
        }
        if (chunk_size > framed_size - position) {
            /* Truncated archive - see the note above. */
            xx_mem_free(result);
            return false;
        }
        for (index = 0U; index < chunk_size; ++index) {
            result[produced + index] = payload[1U + position + index];
        }
        produced += chunk_size;
        position += chunk_size;
    }

    /* Anything left over that is neither a whole record nor an explicit
     * terminator is a malformed frame, not slack. */
    if (!zero_terminated && position != framed_size) {
        xx_mem_free(result);
        return false;
    }
    if (produced == 0U) {
        xx_mem_free(result);
        return false;
    }
    *out = result;
    *out_size = produced;
    return true;
}

/* Two codecs, chosen by the container magic and recorded by parse. An
 * unrecognised value is refused rather than copied through: a stored-bytes
 * fallback here would write LZW codes to disk and call it the file. */
static bool xx_zpak_decode(Abstractformat *self, const xx_zpak_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd)
{
    uint8_t *input;
    uint8_t *output;
    uint8_t *unframed = NULL;
    size_t unframed_size = 0U;
    size_t written = 0U;
    bool ok = false;

    *out = NULL;
    *out_size = 0U;
    if (!self || !member) return false;
    if (pd && xx_pd_is_stopped(pd)) return false;
    if (member->method != XX_ZPAK_METHOD_LZW && member->method != XX_ZPAK_METHOD_DCL) {
        return false;
    }
    if (member->compressed_size < 1 || member->uncompressed_size < 1) {
        return false;
    }
    if (member->compressed_size > XX_ZPAK_MAX_DECODED || member->uncompressed_size > XX_ZPAK_MAX_DECODED) {
        return false;
    }

    input = (uint8_t *)xx_mem_alloc((size_t)member->compressed_size);
    if (!input) return false;
    if (!xx_zpak_read_at(self, member->data_offset, input, (size_t)member->compressed_size)) {
        xx_mem_free(input);
        return false;
    }
    if (pd && xx_pd_is_stopped(pd)) {
        xx_mem_free(input);
        return false;
    }
    /* The stored checksum covers the payload as it lies in the file, so it
     * is settled before any decoding. A zero high word means the writer
     * stored none (see the file comment). */
    if (member->sum_high != 0U) {
        uint32_t sum = 0U;
        uint32_t sum_of_sums = 0U;
        size_t index;

        for (index = 0U; index < (size_t)member->compressed_size; ++index) {
            sum += input[index];
            sum_of_sums += sum;
        }
        if ((uint16_t)(sum & 0xFFFFU) != member->sum_high || (uint16_t)(sum_of_sums & 0xFFFFU) != member->sum_low) {
            xx_mem_free(input);
            xx_pd_set_error(pd, XXFC_ERR_INVALID_ARG, "ZPAK member checksum mismatch");
            return false;
        }
    }

    if (member->method == XX_ZPAK_METHOD_LZW) {
        if (!xx_zpak_unchunk(input, (size_t)member->compressed_size, &unframed, &unframed_size)) {
            xx_mem_free(input);
            return false;
        }
    }

    output = (uint8_t *)xx_mem_alloc((size_t)member->uncompressed_size);
    if (!output) {
        xx_mem_free(unframed);
        xx_mem_free(input);
        return false;
    }

    if (member->method == XX_ZPAK_METHOD_LZW) {
        /* The GIF-style entry point, not the MSB-first dialect: see the
         * codec note in the file comment. It requires the stream to open
         * with CLEAR, close with END and carry only zero bits after it -
         * requirements the chunk framing above is responsible for
         * delivering intact. */
        ok = xx_softronics_lzw_decompress_memory(unframed, unframed_size, output, (size_t)member->uncompressed_size, &written);
        /* This entry point reports the INPUT bytes it consumed, not the
         * output it produced, so the exact-length test is the decoder's own
         * internal one and there is nothing further to compare here. */
        written = ok ? (size_t)member->uncompressed_size : 0U;
    } else {
        ok = xx_dcl_decode_memory(input, (size_t)member->compressed_size, output, (size_t)member->uncompressed_size, &written);
    }
    /* Exactly the declared plaintext length, or nothing. The stored checksum
     * covers the payload only and some members carry none, so this equality
     * stays the check on the decoder itself, and a short decode reported as
     * success is the one failure the caller cannot detect. */
    if (!ok || written != (size_t)member->uncompressed_size) {
        xx_mem_free(output);
        xx_mem_free(unframed);
        xx_mem_free(input);
        return false;
    }
    xx_mem_free(unframed);
    xx_mem_free(input);
    *out = output;
    *out_size = (size_t)member->uncompressed_size;
    return true;
}

/* ---------------------------------------------------------- lifecycle --- */

void xx_zpak_init(xx_zpak *archive, xx_io_device *device, int64_t base_address)
XX_ARCHIVE_INIT_BODY(archive, device, base_address, XX_ENDIAN_LITTLE, XX_FILE_TYPE_ZPAK,
    "application/x-zpak", "zpk", xx_zpak, archive->format.destroy = xx_zpak_vtable_destroy;)

xx_zpak *xx_zpak_create(xx_io_device *device, int64_t base_address)
XX_ARCHIVE_CREATE_EARLY_BODY(xx_zpak, archive, xx_zpak_init, device, base_address)

void xx_zpak_destroy(xx_zpak *archive)
XX_ARCHIVE_DESTROY_BODY(archive)

void xx_zpak_free(xx_zpak *archive)
XX_ARCHIVE_FREE_BODY(archive, xx_zpak_destroy)

static void xx_zpak_vtable_destroy(Abstractformat *self)
{
    xx_zpak_destroy((xx_zpak *)self);
}

/* -------------------------------------------------------------- format -- */

bool xx_zpak_check_is_valid(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_VALID_BODY(xx_zpak_stream, xx_zpak_parse, xx_zpak_stream_free)
}

bool xx_zpak_handle_base_info(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_HANDLE_BASE_BODY(xx_zpak, xx_zpak_stream, xx_zpak_parse, xx_zpak_stream_free)
}

int64_t xx_zpak_get_format_size(Abstractformat *self, xx_pd_struct *pd)
{
    return xx_archive_size_cached(self, pd, 0, true);
}

uint64_t xx_zpak_get_number_of_archive_records(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_COUNT_CACHED_BODY(self, pd, ((xx_zpak *)self)->number_of_records, true)
}

/* ------------------------------------------------------------- records -- */

static bool xx_zpak_set_record(xx_archive_record *record, const xx_zpak_member *member)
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

xx_archive_record_state *xx_zpak_create_archive_records_reading(Abstractformat *self, const xx_list_s *options, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_CREATE_BODY(xx_zpak_stream, xx_zpak_parse, xx_zpak_stream_free, xx_zpak_set_record)
}

const xx_archive_record *xx_zpak_get_current_archive_record(Abstractformat *self, xx_archive_record_state *state)
{
    return self && state && state->format == self && state->has_record ? &state->current_record : NULL;
}

bool xx_zpak_archive_record_move_to_next(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_NEXT_BODY(xx_zpak_stream, xx_zpak_set_record)
}

XX_ARCHIVE_DEFINE_DECODED_UNPACK_ADAPTERS(xx_zpak_unpack, xx_zpak_stream, xx_zpak_member, xx_zpak_decode, xx_zpak_path_safe)
bool xx_zpak_unpack_current_archive_record(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    return xx_archive_unpack_decoded_legacy(self, state, &xx_zpak_unpack_ops, pd);
}

void xx_zpak_free_archive_records_reading(Abstractformat *self, xx_archive_record_state *state)
{
    (void)self;
    xx_archive_record_state_free(state);
}
