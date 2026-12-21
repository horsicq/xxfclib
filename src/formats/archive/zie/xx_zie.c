/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * ZIE - "ProtectIt/2" (OS/2) encrypted ZIP wrappers.
 *
 *   0x000  u32 LE 0x32544950 = "PIT2"
 *   0x004  16 bytes  obfuscated key
 *   0x014  13 bytes  original file name, NUL padded, 8.3-ish
 *   0x024 .. 0x118   zero padding
 *   0x118  the encrypted payload, running to end-of-file
 *
 * THERE IS NO COMPRESSION. The payload decrypts to exactly its own length -
 * an ordinary ZIP - so the member's compressed and uncompressed sizes are
 * the same number and the container needs no size field at all.
 *
 * THE KEY is the blob at +4 XORed with the product name, "ProtectIt/2 OS/2".
 *
 * THE CIPHER is a 16-byte repeating XOR whose PHASE COMES FROM THE PAYLOAD
 * LENGTH: the length rounded down to a multiple of four decides the rotation,
 * with a further +8 over the first 0xC0000 bytes of a large payload, and the
 * last (payload % 4) bytes are left in the clear.
 *
 * That makes the phase WRONG FOR A TRUNCATED FILE, whose length the encryptor
 * never saw and whose true phase is 0. xx_zie_resolve_method() therefore
 * resolves the phase by known plaintext - the archive underneath must begin
 * with "PK" 03 04 - trying the length-derived phase first and falling back to
 * phase 0. On intact files that reproduces the reference exactly; on
 * truncated ones it recovers archives the reference extracts nothing from.
 *
 * THAT RESOLUTION IS ALSO THE DETECTOR. Four bytes of magic and a name field
 * are weak; requiring that the first four payload bytes decrypt to a local
 * file header signature under one of exactly two candidate phases is what
 * makes a false positive essentially impossible.
 *
 * The container carries one member, no member table, no timestamp and no
 * CRC of its own - the CRCs are inside the ZIP.
 */

#include "../../xx_archive_reader_common.h"
#include "../../xx_archive_unpack_helpers.h"
#include "../../xx_archive_reader_templates.h"
#include "../../xx_archive_record_helpers.h"
#include "../../xx_archive_name_policy.h"
#include "../../xx_format_io_helpers.h"
#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/formats/archive/zie/xx_zie.h"
#include "../../common/xx_format_options.h"

#include "xxfclib/algo/store/xx_store.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/strings/xx_string.h"
#include "xxfclib/algo/zie/xx_zie.h"

#include <stdio.h>

#define XX_ZIE_COPY_CHUNK (64 * 1024)

typedef struct xx_zie_member_s {
    char *name;
    int64_t header_offset;
    int64_t header_size;
    int64_t data_offset;
    int64_t compressed_size;
    int64_t uncompressed_size;
    uint32_t method;
    uint64_t timestamp;
    bool is_folder;
} xx_zie_member;

typedef struct xx_zie_stream_s {
    xx_zie_member *items;
    size_t count;
    size_t index;
    int64_t archive_size;
} xx_zie_stream;

static void xx_zie_vtable_destroy(Abstractformat *self);

/* ------------------------------------------------------------- helpers -- */

static bool xx_zie_read_at(Abstractformat *self, int64_t offset, uint8_t *buffer, size_t size)
{
    return xx_format_read_exact_abs(self ? self->device : NULL, offset, buffer, size, SIZE_MAX);
}

static bool xx_zie_range_within(int64_t total, int64_t offset, int64_t size)
{
    return offset >= 0 && size >= 0 && offset <= total && size <= total - offset;
}

/* Refuse anything that would escape the extraction directory. */
static bool xx_zie_path_safe(const char *name)
{
    return xx_archive_name_policy_ok(name, XX_NAME_LEGACY_SLASH_PARENT);
}

static void xx_zie_stream_free(void *pointer)
{
    XX_ARCHIVE_STREAM_FREE_BODY(xx_zie_stream)
}

/* Append a member, taking ownership of @p name. */
static bool xx_zie_add(xx_zie_stream *stream, const xx_zie_member *member)
{
    xx_zie_member *grown = (xx_zie_member *)xx_mem_realloc(stream->items, sizeof(*grown) * (stream->count + 1U));

    if (!grown) return false;
    stream->items = grown;
    stream->items[stream->count++] = *member;
    return true;
}

#define XX_ZIE_MIN_SIZE ((int64_t)XX_ZIE_HEADER_SIZE + 4)
#define XX_ZIE_MAX_MEMBERS 1
#define XX_ZIE_METHOD_XOR16 0U
#define XX_ZIE_MAX_DECODED ((int64_t)256 * 1024 * 1024)
#define XX_ZIE_NAME_BUFFER 16
#define XX_ZIE_FALLBACK_NAME "archive.zip"

/* Forward declarations: the parse and the decode
 * call into each other's helpers. */
static xx_zie_stream *xx_zie_parse(Abstractformat *self, xx_pd_struct *pd);
static bool xx_zie_decode(Abstractformat *self, const xx_zie_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd);

/* The header plus the four payload bytes the phase is resolved against. */
/* Exactly one member; the cap exists only for shape. */

/* The container has no method field at all - see the decode. */

/* The payload is decrypted as one buffer, so this caps the allocation. The
 * same limit is applied in parse so a container this reader cannot extract is
 * never listed as one it can. The reference has no such ceiling; a ZIE over
 * 256 MiB is refused here rather than attempted. */

/* xx_zie_file_name() needs 14 bytes; this is that, rounded up. */

/* Used only when the header's name field is empty. The payload is always a
 * ZIP, so the extension is not a guess. */

static xx_zie_stream *xx_zie_parse(Abstractformat *self, xx_pd_struct *pd)
{
    xx_zie_stream *stream;
    xx_zie_member member;
    xx_zie_method method;
    uint8_t header[XX_ZIE_HEADER_SIZE];
    uint8_t probe[4];
    char buffer[XX_ZIE_NAME_BUFFER];
    char *name;
    int64_t total;
    int64_t span;
    int64_t payload_size;
    size_t length = 0U;
    size_t index;

    if (!self || !self->device || self->base_address < 0) return NULL;
    total = xx_io_total_size(self->device);
    if (total < self->base_address) return NULL;
    span = total - self->base_address;
    /* A header with fewer than four payload bytes cannot have its phase
     * resolved, and an empty payload is not a ZIP. */
    if (span < XX_ZIE_MIN_SIZE) return NULL;
    if (pd && xx_pd_is_stopped(pd)) return NULL;
    if (!xx_zie_read_at(self, self->base_address, header, sizeof(header))) {
        return NULL;
    }

    /* Magic plus the reference's own 8.3-ish check on the name field at
     * +0x14. Four bytes of "PIT2" alone would match too often, and the name
     * check is the cheap half of the defence - but only the cheap half. */
    if (!xx_zie_is_valid_header(header, sizeof(header))) return NULL;

    payload_size = span - (int64_t)XX_ZIE_HEADER_SIZE;
    if (!xx_zie_range_within(span, (int64_t)XX_ZIE_HEADER_SIZE, payload_size)) {
        return NULL;
    }
    /* See XX_ZIE_MAX_DECODED: refusing here keeps the listing and the
     * extraction in agreement. */
    if (payload_size > XX_ZIE_MAX_DECODED) return NULL;

    if (!xx_zie_read_at(self, self->base_address + (int64_t)XX_ZIE_HEADER_SIZE, probe, sizeof(probe))) {
        return NULL;
    }
    xx_mem_zero(&method, sizeof(method));
    /* THE REAL DETECTOR. The phase is a function of the payload length, so
     * resolving it and finding "PK" 03 04 underneath means the key derived
     * from this header decrypts this payload into a ZIP. A file that passes
     * the magic and the name check but fails here is not a ZIE, and this is
     * the check that must never be loosened into "resolve, and if it fails
     * assume phase 0 anyway" - phase 0 is already one of the two candidates
     * the resolver tries. */
    if (!xx_zie_resolve_method(header, sizeof(header), probe, sizeof(probe), (uint64_t)payload_size, &method)) {
        return NULL;
    }

    /* The stored name is the original file's, NUL padded inside a 13-byte
     * field; is_valid_header has already vetted its character set. */
    if (!xx_zie_file_name(header, sizeof(header), buffer, sizeof(buffer), &length)) {
        return NULL;
    }
    for (index = 0U; index < length; ++index) {
        /* Belt and braces over the reference's own check: a name byte that
         * is not printable ASCII would become a path component. */
        if ((uint8_t)buffer[index] < 0x20U || (uint8_t)buffer[index] > 0x7eU) {
            return NULL;
        }
    }

    stream = (xx_zie_stream *)xx_mem_alloc(sizeof(*stream));
    if (!stream) return NULL;
    xx_mem_zero(stream, sizeof(*stream));

    name = xx_str_dup(length != 0U ? buffer : XX_ZIE_FALLBACK_NAME);
    if (!name) goto fail;
    if (!xx_zie_path_safe(name)) {
        xx_str_free(name);
        goto fail;
    }

    xx_mem_zero(&member, sizeof(member));
    member.name = name;
    member.header_offset = self->base_address;
    member.header_size = (int64_t)XX_ZIE_HEADER_SIZE;
    member.data_offset = self->base_address + (int64_t)XX_ZIE_HEADER_SIZE;
    /* No compression: the payload decrypts to exactly its own length. */
    member.compressed_size = payload_size;
    member.uncompressed_size = payload_size;
    member.method = XX_ZIE_METHOD_XOR16;
    /* The wrapper carries no timestamp; the ZIP inside carries its own. */
    member.timestamp = 0U;
    member.is_folder = false;

    if (!xx_zie_add(stream, &member)) {
        xx_str_free(name);
        goto fail;
    }
    stream->archive_size = span;
    return stream;

fail:
    xx_zie_stream_free(stream);
    return NULL;
}

static bool xx_zie_decode(Abstractformat *self, const xx_zie_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd)
{
    uint8_t header[XX_ZIE_HEADER_SIZE];
    xx_zie_method method;
    uint8_t *payload;
    size_t written = 0U;

    *out = NULL;
    *out_size = 0U;
    if (!self || !member) return false;
    if (pd && xx_pd_is_stopped(pd)) return false;
    /* The container has no method field: the 16-byte XOR is the only thing
     * it does. parse stamps this one synthetic value and anything else means
     * the member did not come from this parse. */
    if (member->method != XX_ZIE_METHOD_XOR16) return false;
    /* No compression, so the two sizes must be the same number; a member
     * where they differ was tampered with. */
    if (member->compressed_size < 4 || member->compressed_size != member->uncompressed_size || member->compressed_size > XX_ZIE_MAX_DECODED) {
        return false;
    }

    /* The phase is resolved again rather than carried in the member: it is
     * derived from the header and the first payload bytes, not stored, so
     * re-deriving it is what makes an extraction that runs against a changed
     * file fail instead of decrypting with a stale key. */
    if (!xx_zie_read_at(self, member->header_offset, header, sizeof(header))) {
        return false;
    }

    payload = (uint8_t *)xx_mem_alloc((size_t)member->compressed_size);
    if (!payload) return false;
    if (!xx_zie_read_at(self, member->data_offset, payload, (size_t)member->compressed_size)) {
        xx_mem_free(payload);
        return false;
    }
    if (pd && xx_pd_is_stopped(pd)) {
        xx_mem_free(payload);
        return false;
    }

    xx_mem_zero(&method, sizeof(method));
    if (!xx_zie_resolve_method(header, sizeof(header), payload, 4U, (uint64_t)member->compressed_size, &method)) {
        xx_mem_free(payload);
        return false;
    }
    /* In place: the cipher is a byte-for-byte XOR, so the payload buffer is
     * both source and destination and the header's guarantee about full
     * overlap covers it. */
    if (!xx_zie_decode_method(payload, (size_t)member->compressed_size, &method, payload, (size_t)member->compressed_size, &written) ||
        written != (size_t)member->compressed_size) {
        xx_mem_free(payload);
        return false;
    }
    *out = payload;
    *out_size = (size_t)member->compressed_size;
    return true;
}

bool xx_zie_unpack_to_device(xx_zie *archive, xx_io_device *destination, xx_pd_struct *pd)
{
    xx_zie_stream *stream = archive && destination ? xx_zie_parse(&archive->format, pd) : NULL;
    uint8_t *plain = NULL;
    size_t size = 0U, written = 0U;
    bool ok = stream && stream->count == 1U && xx_zie_decode(&archive->format, &stream->items[0], &plain, &size, pd);
    while (ok && written < size) {
        ssize_t amount = xx_io_write(destination, plain + written, size - written);
        if (amount <= 0 || (size_t)amount > size - written) ok = false;
        else written += (size_t)amount;
    }
    if (plain) xx_mem_free(plain);
    if (stream) xx_zie_stream_free(stream);
    return ok;
}

/* ---------------------------------------------------------- lifecycle --- */

void xx_zie_init(xx_zie *archive, xx_io_device *device, int64_t base_address)
XX_ARCHIVE_INIT_BODY(archive, device, base_address, XX_ENDIAN_LITTLE, XX_FILE_TYPE_ZIE,
    "application/x-zie", "zie", xx_zie, archive->format.destroy = xx_zie_vtable_destroy;)

xx_zie *xx_zie_create(xx_io_device *device, int64_t base_address)
XX_ARCHIVE_CREATE_EARLY_BODY(xx_zie, archive, xx_zie_init, device, base_address)

void xx_zie_destroy(xx_zie *archive)
XX_ARCHIVE_DESTROY_BODY(archive)

void xx_zie_free(xx_zie *archive)
XX_ARCHIVE_FREE_BODY(archive, xx_zie_destroy)

static void xx_zie_vtable_destroy(Abstractformat *self)
{
    xx_zie_destroy((xx_zie *)self);
}

/* -------------------------------------------------------------- format -- */

bool xx_zie_check_is_valid(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_VALID_BODY(xx_zie_stream, xx_zie_parse, xx_zie_stream_free)
}

bool xx_zie_handle_base_info(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_HANDLE_BASE_BODY(xx_zie, xx_zie_stream, xx_zie_parse, xx_zie_stream_free)
}

int64_t xx_zie_get_format_size(Abstractformat *self, xx_pd_struct *pd)
{
    return xx_archive_size_cached(self, pd, 0, true);
}

uint64_t xx_zie_get_number_of_archive_records(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_COUNT_CACHED_BODY(self, pd, ((xx_zie *)self)->number_of_records, true)
}

/* ------------------------------------------------------------- records -- */

static bool xx_zie_set_record(xx_archive_record *record, const xx_zie_member *member)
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

xx_archive_record_state *xx_zie_create_archive_records_reading(Abstractformat *self, const xx_list_s *options, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_CREATE_BODY(xx_zie_stream, xx_zie_parse, xx_zie_stream_free, xx_zie_set_record)
}

const xx_archive_record *xx_zie_get_current_archive_record(Abstractformat *self, xx_archive_record_state *state)
{
    return self && state && state->format == self && state->has_record ? &state->current_record : NULL;
}

bool xx_zie_archive_record_move_to_next(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_NEXT_BODY(xx_zie_stream, xx_zie_set_record)
}

XX_ARCHIVE_DEFINE_DECODED_UNPACK_ADAPTERS(xx_zie_unpack, xx_zie_stream, xx_zie_member, xx_zie_decode, xx_zie_path_safe)
bool xx_zie_unpack_current_archive_record(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    return xx_archive_unpack_decoded_legacy(self, state, &xx_zie_unpack_ops, pd);
}

void xx_zie_free_archive_records_reading(Abstractformat *self, xx_archive_record_state *state)
{
    (void)self;
    xx_archive_record_state_free(state);
}
