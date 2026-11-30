#include "../../xx_archive_reader_common.h"
#include "../../xx_archive_unpack_helpers.h"
#include "../../xx_archive_reader_templates.h"
#include "../../xx_archive_record_helpers.h"
#include "../../xx_archive_name_policy.h"
#include "../../xx_format_io_helpers.h"
/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * KolibriOS kpack ("KPCK") containers.
 *
 *   header, 12 bytes at offset 0, little-endian:
 *     0x00  4 bytes  magic, "KPCK"
 *     0x04  u32 LE   unpacked size
 *     0x08  u32 LE   method flags
 *                      0x01  LZMA, always set
 *                      0x40  call-trick filter 1
 *                      0x80  call-trick filter 2
 *                    No other bit may be set, and the two call-trick bits
 *                    are mutually exclusive - kpack's own unpacker accepts
 *                    nothing else.
 *
 *   payload: from offset 12 to end of file. LZMA1 with hard-wired
 *     lc=3 lp=0 pb=2 and NO 13-byte LZMA header; the range coder is
 *     initialised from the first four payload bytes read little-endian.
 *
 *   trailer: when a call-trick bit is set, the last five bytes of the
 *     container are the filter's parameters.
 *
 * That trailer is why the member's data extent is the WHOLE container from
 * the magic, not the payload alone: xx_kolibrikpack_decode_memory() is
 * documented to take the container from byte zero and to read the trailer
 * from the very end of the buffer it is given. Handing it only the bytes
 * after the header would silently decode a call-tricked stream without its
 * filter.
 *
 * The container stores no name; kpack relies on the file name and strips a
 * ".kpack" or ".kpck" suffix from it. That name is not available here, so
 * the single member is listed as "kpack_data", matching the reference
 * fallback.
 */

#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/formats/archive/kolibrikpack/xx_kolibrikpack.h"
#include "../../common/xx_format_options.h"

#include "xxfclib/algo/store/xx_store.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/strings/xx_string.h"
#include "xxfclib/algo/kolibrikpack/xx_kolibrikpack.h"

#include <stdio.h>
#include "xxfclib/data/xx_data.h"

#define XX_KOLIBRIKPACK_COPY_CHUNK (64 * 1024)

typedef struct xx_kolibrikpack_member_s {
    char *name;
    int64_t header_offset;
    int64_t header_size;
    int64_t data_offset;
    int64_t compressed_size;
    int64_t uncompressed_size;
    uint32_t method;
    uint64_t timestamp;
    bool is_folder;
} xx_kolibrikpack_member;

typedef struct xx_kolibrikpack_stream_s {
    xx_kolibrikpack_member *items;
    size_t count;
    size_t index;
    int64_t archive_size;
} xx_kolibrikpack_stream;

static void xx_kolibrikpack_vtable_destroy(Abstractformat *self);

/* ------------------------------------------------------------- helpers -- */

static bool xx_kolibrikpack_read_at(Abstractformat *self, int64_t offset, uint8_t *buffer, size_t size)
{
    return xx_format_read_exact_abs(self ? self->device : NULL, offset, buffer, size, SIZE_MAX);
}

static XXFC_MAYBE_UNUSED bool xx_kolibrikpack_range_within(int64_t total, int64_t offset, int64_t size)
{
    return offset >= 0 && size >= 0 && offset <= total && size <= total - offset;
}

/* Refuse anything that would escape the extraction directory. */
static bool xx_kolibrikpack_path_safe(const char *name)
{
    return xx_archive_name_policy_ok(name, XX_NAME_LEGACY_SLASH_PARENT);
}

static void xx_kolibrikpack_stream_free(void *pointer)
{
    XX_ARCHIVE_STREAM_FREE_BODY(xx_kolibrikpack_stream)
}

/* Append a member, taking ownership of @p name. */
static bool xx_kolibrikpack_add(xx_kolibrikpack_stream *stream, const xx_kolibrikpack_member *member)
{
    xx_kolibrikpack_member *grown = (xx_kolibrikpack_member *)xx_mem_realloc(stream->items, sizeof(*grown) * (stream->count + 1U));

    if (!grown) return false;
    stream->items = grown;
    stream->items[stream->count++] = *member;
    return true;
}

#define XX_KOLIBRIKPACK_MAX_MEMBERS 1
#define XX_KOLIBRIKPACK_HEADER_SIZE 12
#define XX_KOLIBRIKPACK_MIN_SIZE (XX_KOLIBRIKPACK_HEADER_SIZE + 4)
#define XX_KOLIBRIKPACK_TRAILER_SIZE 5
#define XX_KOLIBRIKPACK_FLAG_LZMA 0x01U
#define XX_KOLIBRIKPACK_FLAG_CALLTRICK1 0x40U
#define XX_KOLIBRIKPACK_FLAG_CALLTRICK2 0x80U
#define XX_KOLIBRIKPACK_METHOD_MASK (XX_KOLIBRIKPACK_FLAG_LZMA | XX_KOLIBRIKPACK_FLAG_CALLTRICK1 | XX_KOLIBRIKPACK_FLAG_CALLTRICK2)
#define XX_KOLIBRIKPACK_MAX_COMPRESSED ((int64_t)0x10000000)
#define XX_KOLIBRIKPACK_MAX_DECODED ((int64_t)0x20000000)

/* Forward declarations: the parse and the decode
 * call into each other's helpers. */
static xx_kolibrikpack_stream *xx_kolibrikpack_parse(Abstractformat *self, xx_pd_struct *pd);
static bool xx_kolibrikpack_decode(Abstractformat *self, const xx_kolibrikpack_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd);

/* The container holds exactly one stream; the cap keeps the shared shape of
 * these readers. */

static xx_kolibrikpack_stream *xx_kolibrikpack_parse(Abstractformat *self, xx_pd_struct *pd)
{
    static const uint8_t magic[4] = {(uint8_t)'K', (uint8_t)'P', (uint8_t)'C', (uint8_t)'K'};
    xx_kolibrikpack_stream *stream = NULL;
    xx_kolibrikpack_member member;
    uint8_t header[XX_KOLIBRIKPACK_HEADER_SIZE];
    char *name = NULL;
    int64_t total;
    int64_t span;
    int64_t minimum;
    uint32_t unpacked_size;
    uint32_t flags;

    if (!self || !self->device || self->base_address < 0) return NULL;
    total = xx_io_total_size(self->device);
    if (total < self->base_address) return NULL;
    span = total - self->base_address;
    if (span < XX_KOLIBRIKPACK_MIN_SIZE) return NULL;
    if (span > XX_KOLIBRIKPACK_MAX_COMPRESSED) return NULL;
    if (pd && xx_pd_is_stopped(pd)) return NULL;
    if (!xx_kolibrikpack_read_at(self, self->base_address, header, sizeof(header))) {
        return NULL;
    }
    if (xx_rt_memcmp(header, magic, sizeof(magic)) != 0) return NULL;

    unpacked_size = xx_data_get_u32(header + 4, 4, 0, false);
    flags = xx_data_get_u32(header + 8, 4, 0, false);

    /* Four printable magic bytes are weak on their own; the flags dword is
     * what carries the discrimination. kpack's unpacker accepts LZMA plus at
     * most one call-trick filter and nothing else, so the upper 24 bits and
     * bits 1..5 must all be clear. Loosening this to "bit 0 set" would make
     * any file starting with "KPCK" match. */
    if ((flags & ~(XX_KOLIBRIKPACK_FLAG_CALLTRICK1 | XX_KOLIBRIKPACK_FLAG_CALLTRICK2)) != XX_KOLIBRIKPACK_FLAG_LZMA) {
        return NULL;
    }
    /* The two call-trick filters are alternatives, never both. */
    if ((flags & (XX_KOLIBRIKPACK_FLAG_CALLTRICK1 | XX_KOLIBRIKPACK_FLAG_CALLTRICK2)) == (XX_KOLIBRIKPACK_FLAG_CALLTRICK1 | XX_KOLIBRIKPACK_FLAG_CALLTRICK2)) {
        return NULL;
    }
    if (unpacked_size == 0U || (int64_t)unpacked_size > XX_KOLIBRIKPACK_MAX_DECODED) {
        return NULL;
    }

    /* A filtered container must additionally have room for the five-byte
     * trailer the filter reads from its end. */
    minimum = XX_KOLIBRIKPACK_MIN_SIZE;
    if (flags & (XX_KOLIBRIKPACK_FLAG_CALLTRICK1 | XX_KOLIBRIKPACK_FLAG_CALLTRICK2)) {
        minimum += XX_KOLIBRIKPACK_TRAILER_SIZE;
    }
    if (span < minimum) return NULL;

    stream = (xx_kolibrikpack_stream *)xx_mem_alloc(sizeof(*stream));
    if (!stream) return NULL;
    xx_mem_zero(stream, sizeof(*stream));

    /* The container stores no name. kpack derives one from the file name by
     * stripping ".kpack"/".kpck"; that is unavailable here, so the reference
     * fallback is used unconditionally. */
    name = xx_str_dup("kpack_data");
    if (!name) goto fail;

    xx_mem_zero(&member, sizeof(member));
    member.name = name;
    member.header_offset = self->base_address;
    member.header_size = XX_KOLIBRIKPACK_HEADER_SIZE;
    /* Deliberately the WHOLE container, magic included: the decoder reads
     * the call-trick trailer from the end of the buffer it is handed, so the
     * member's data extent has to be everything from the magic to EOF. */
    member.data_offset = self->base_address;
    member.compressed_size = span;
    member.uncompressed_size = (int64_t)unpacked_size;
    /* The flags dword, unchanged. */
    member.method = flags;
    /* No timestamp anywhere in the container. */
    member.timestamp = 0U;
    member.is_folder = false;

    if (!xx_kolibrikpack_add(stream, &member)) {
        xx_str_free(name);
        goto fail;
    }
    stream->archive_size = span;
    return stream;

fail:
    xx_kolibrikpack_stream_free(stream);
    return NULL;
}

/* The range coder alone needs four payload bytes, so this is the shortest
 * container that could possibly decode. */

/* The container's own flags dword is published unchanged as the method, so a
 * listing shows exactly what the archive says. Bit 0 is always set. */

/* The reference decoder's own ceilings. */

/* One headerless LZMA1 stream per container. The whole container, magic
 * included, is handed to the decoder: the call-trick filter reads its
 * five-byte parameter block from the END of that buffer, so trimming the
 * header off the front would shift nothing but would make the reader's
 * contract differ from the codec's. */
static bool xx_kolibrikpack_decode(Abstractformat *self, const xx_kolibrikpack_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd)
{
    uint8_t *input;
    uint8_t *output;
    size_t written = 0U;
    size_t declared = 0U;

    *out = NULL;
    *out_size = 0U;
    if (!self || !member) return false;
    if (pd && xx_pd_is_stopped(pd)) return false;
    /* A flags dword this reader does not implement must fail here rather
     * than be treated as plain LZMA. Two separate conditions: no bit outside
     * the known set, and the LZMA bit actually present.
     *
     * These were previously one test, comparing the UNKNOWN bits against
     * FLAG_LZMA. The unknown bits are zero for every valid method word, so
     * that compared 0 against 1 and failed every time -- this decoder could
     * never succeed on any input. */
    if ((member->method & ~XX_KOLIBRIKPACK_METHOD_MASK) != 0U || (member->method & XX_KOLIBRIKPACK_FLAG_LZMA) != XX_KOLIBRIKPACK_FLAG_LZMA ||
        (member->method & (XX_KOLIBRIKPACK_FLAG_CALLTRICK1 | XX_KOLIBRIKPACK_FLAG_CALLTRICK2)) == (XX_KOLIBRIKPACK_FLAG_CALLTRICK1 | XX_KOLIBRIKPACK_FLAG_CALLTRICK2)) {
        return false;
    }
    if (member->compressed_size < XX_KOLIBRIKPACK_MIN_SIZE || member->uncompressed_size < 1) {
        return false;
    }
    if (member->compressed_size > XX_KOLIBRIKPACK_MAX_COMPRESSED || member->uncompressed_size > XX_KOLIBRIKPACK_MAX_DECODED) {
        return false;
    }

    input = (uint8_t *)xx_mem_alloc((size_t)member->compressed_size);
    if (!input) return false;
    /* data_offset is the magic, not the payload. */
    if (!xx_kolibrikpack_read_at(self, member->data_offset, input, (size_t)member->compressed_size)) {
        xx_mem_free(input);
        return false;
    }
    if (pd && xx_pd_is_stopped(pd)) {
        xx_mem_free(input);
        return false;
    }

    /* Re-check the header against the bytes actually read: parse validated a
     * snapshot, and this keeps the decode self-contained if the device
     * changed underneath. */
    if (!xx_kolibrikpack_check_header(input, (size_t)member->compressed_size, &declared) || declared != (size_t)member->uncompressed_size) {
        xx_mem_free(input);
        return false;
    }

    output = (uint8_t *)xx_mem_alloc((size_t)member->uncompressed_size);
    if (!output) {
        xx_mem_free(input);
        return false;
    }
    if (!xx_kolibrikpack_decode_memory(input, (size_t)member->compressed_size, output, (size_t)member->uncompressed_size, &written) ||
        written != (size_t)member->uncompressed_size) {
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

void xx_kolibrikpack_init(xx_kolibrikpack *archive, xx_io_device *device, int64_t base_address)
XX_ARCHIVE_INIT_BODY(archive, device, base_address, XX_ENDIAN_LITTLE, XX_FILE_TYPE_KOLIBRIKPACK,
    "application/x-kolibri-kpack", "kpack", xx_kolibrikpack, archive->format.destroy = xx_kolibrikpack_vtable_destroy;)

xx_kolibrikpack *xx_kolibrikpack_create(xx_io_device *device, int64_t base_address)
{
    xx_kolibrikpack *archive = (xx_kolibrikpack *)xx_mem_alloc(sizeof(*archive));

    if (!archive) return NULL;
    xx_kolibrikpack_init(archive, device, base_address);
    return archive;
}

void xx_kolibrikpack_destroy(xx_kolibrikpack *archive)
XX_ARCHIVE_DESTROY_BODY(archive)

void xx_kolibrikpack_free(xx_kolibrikpack *archive)
XX_ARCHIVE_FREE_BODY(archive, xx_kolibrikpack_destroy)

static void xx_kolibrikpack_vtable_destroy(Abstractformat *self)
{
    xx_kolibrikpack_destroy((xx_kolibrikpack *)self);
}

/* -------------------------------------------------------------- format -- */

bool xx_kolibrikpack_check_is_valid(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_VALID_BODY(xx_kolibrikpack_stream, xx_kolibrikpack_parse, xx_kolibrikpack_stream_free)
}

bool xx_kolibrikpack_handle_base_info(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_HANDLE_BASE_BODY(xx_kolibrikpack, xx_kolibrikpack_stream, xx_kolibrikpack_parse, xx_kolibrikpack_stream_free)
}

int64_t xx_kolibrikpack_get_format_size(Abstractformat *self, xx_pd_struct *pd)
{
    return xx_archive_size_cached(self, pd, 0, true);
}

uint64_t xx_kolibrikpack_get_number_of_archive_records(Abstractformat *self, xx_pd_struct *pd)
{
    if (!self || (!self->base_info_handled && !xx_format_handle_base_info(self, pd))) {
        return 0U;
    }
    return self->is_valid ? ((xx_kolibrikpack *)self)->number_of_records : 0U;
}

/* ------------------------------------------------------------- records -- */

static bool xx_kolibrikpack_set_record(xx_archive_record *record, const xx_kolibrikpack_member *member)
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

xx_archive_record_state *xx_kolibrikpack_create_archive_records_reading(Abstractformat *self, const xx_list_s *options, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_CREATE_BODY(xx_kolibrikpack_stream, xx_kolibrikpack_parse, xx_kolibrikpack_stream_free, xx_kolibrikpack_set_record)
}

const xx_archive_record *xx_kolibrikpack_get_current_archive_record(Abstractformat *self, xx_archive_record_state *state)
{
    return self && state && state->format == self && state->has_record ? &state->current_record : NULL;
}

bool xx_kolibrikpack_archive_record_move_to_next(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_NEXT_BODY(xx_kolibrikpack_stream, xx_kolibrikpack_set_record)
}

XX_ARCHIVE_DEFINE_DECODED_UNPACK_ADAPTERS(xx_kolibrikpack_unpack_current_archive_record_b14, xx_kolibrikpack_stream, xx_kolibrikpack_member, xx_kolibrikpack_decode, xx_kolibrikpack_path_safe)
bool xx_kolibrikpack_unpack_current_archive_record(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    return xx_archive_unpack_decoded_legacy(self, state, &xx_kolibrikpack_unpack_current_archive_record_b14_ops, pd);
}

void xx_kolibrikpack_free_archive_records_reading(Abstractformat *self, xx_archive_record_state *state)
{
    (void)self;
    xx_archive_record_state_free(state);
}
