#include "../../xx_archive_reader_common.h"
#include "../../xx_archive_unpack_helpers.h"
#include "../../xx_archive_reader_templates.h"
#include "../../xx_archive_record_helpers.h"
#include "../../xx_archive_name_policy.h"
#include "../../xx_format_io_helpers.h"
/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * GLU archives. There is NO HEADER AND NO MAGIC of any kind - the file is
 * nothing but a chain of records starting at offset 0:
 *
 *   name     NUL-terminated DOS 8.3 name, 1..12 characters
 *   stream   LZW15V code stream, self-delimiting: it ends at its own END
 *            code, and its length is stored nowhere
 *
 * repeated until the file is exhausted. Neither the packed size nor the
 * plaintext size is recorded for any member, so BOTH have to be measured by
 * walking the code stream; xx_lzw15v_scan_memory() does that walk without
 * materialising the output, and it also reports where the stream ended,
 * which is where the next name begins.
 *
 * The codec is Mark Nelson's variable-width LZW, 9..15 bits, MSB-first, and
 * it differs from Unix compress and GIF in the rule that matters most: the
 * width changes ONLY on an explicit BUMP code (0x101), never implicitly when
 * the next code reaches 1 << width. END is 0x100, CLEAR is 0x102, and the
 * first assignable code is 0x103.
 *
 * DETECTION IS THE WALK. With no magic, no version and no count, the only
 * thing separating a GLU archive from an arbitrary file is that the whole
 * container decomposes into valid name/stream pairs and the last stream's
 * END code lands on the very last byte, with no trailing slack. That is why
 * the scan entry point's strict grammar is used rather than a plain decode:
 * it additionally demands that every segment opens on a literal, that BUMP
 * never fires past fifteen bits, that a used code is never more than one
 * past the next assignable one, and that the stream ends on an explicit END.
 */

#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/formats/archive/glu/xx_glu.h"
#include "../../common/xx_format_options.h"

#include "xxfclib/algo/store/xx_store.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/strings/xx_string.h"
#include "xxfclib/algo/lzw15v/xx_lzw15v.h"

#include <stdio.h>

#define XX_GLU_COPY_CHUNK (64 * 1024)

typedef struct xx_glu_member_s {
    char *name;
    int64_t header_offset;
    int64_t header_size;
    int64_t data_offset;
    int64_t compressed_size;
    int64_t uncompressed_size;
    uint32_t method;
    uint64_t timestamp;
    bool is_folder;
} xx_glu_member;

typedef struct xx_glu_stream_s {
    xx_glu_member *items;
    size_t count;
    size_t index;
    int64_t archive_size;
} xx_glu_stream;

static void xx_glu_vtable_destroy(Abstractformat *self);

/* ------------------------------------------------------------- helpers -- */

static bool xx_glu_read_at(Abstractformat *self, int64_t offset, uint8_t *buffer, size_t size)
{
    return xx_format_read_exact_abs(self ? self->device : NULL, offset, buffer, size, SIZE_MAX);
}

static XXFC_MAYBE_UNUSED bool xx_glu_range_within(int64_t total, int64_t offset, int64_t size)
{
    return offset >= 0 && size >= 0 && offset <= total && size <= total - offset;
}

/* Refuse anything that would escape the extraction directory. */
static bool xx_glu_path_safe(const char *name)
{
    return xx_archive_name_policy_ok(name, XX_NAME_LEGACY_SLASH_PARENT);
}

static void xx_glu_stream_free(void *pointer)
{
    XX_ARCHIVE_STREAM_FREE_BODY(xx_glu_stream)
}

/* Append a member, taking ownership of @p name. */
static bool xx_glu_add(xx_glu_stream *stream, const xx_glu_member *member)
{
    xx_glu_member *grown = (xx_glu_member *)xx_mem_realloc(stream->items, sizeof(*grown) * (stream->count + 1U));

    if (!grown) return false;
    stream->items = grown;
    stream->items[stream->count++] = *member;
    return true;
}

#define XX_GLU_MIN_FILE_SIZE 8
#define XX_GLU_MAX_FILE_SIZE ((int64_t)16 * 1024 * 1024)
#define XX_GLU_MAX_MEMBERS 65536
#define XX_GLU_MAX_NAME_LENGTH 12
#define XX_GLU_METHOD_LZW15V 1U
#define XX_GLU_MAX_DECODED ((int64_t)64 * 1024 * 1024)

/* Forward declarations: the parse and the decode
 * call into each other's helpers. */
static bool xx_glu_name_byte_ok(uint8_t value);
static bool xx_glu_name_ok(const uint8_t *name, int64_t length);
static xx_glu_stream *xx_glu_parse(Abstractformat *self, xx_pd_struct *pd);
static bool xx_glu_decode(Abstractformat *self, const xx_glu_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd);

/* Shortest imaginable container: a one-character name, its NUL, and a code
 * stream carrying at least one literal plus the END code. */
/* Detection has to decode the WHOLE file - there is no header to sample - so
 * the input itself is capped rather than the walk being cut short. The
 * reference corpus tops out around 86 KB. */
/* A DOS-era name field; the whole corpus is plain 8.3. */

/* Name bytes are printable ASCII minus space and minus the characters DOS
 * never allowed in a name. Rejecting these costs nothing and cuts a large
 * slice of random byte strings - which matters more here than in any other
 * reader in this tree, because the name grammar is HALF of all the
 * structure this format has. */
static bool xx_glu_name_byte_ok(uint8_t value)
{
    if (value < 0x21U || value > 0x7EU) return false;
    return value != (uint8_t)'/' && value != (uint8_t)'\\' && value != (uint8_t)':' && value != (uint8_t)'*' && value != (uint8_t)'?' && value != (uint8_t)'"' &&
           value != (uint8_t)'<' && value != (uint8_t)'>' && value != (uint8_t)'|' && value != (uint8_t)'%';
}

static bool xx_glu_name_ok(const uint8_t *name, int64_t length)
{
    int64_t index;
    int64_t dots = 0;

    if (length < 1 || length > XX_GLU_MAX_NAME_LENGTH) return false;
    for (index = 0; index < length; ++index) {
        if (!xx_glu_name_byte_ok(name[index])) return false;
        if (name[index] == (uint8_t)'.') ++dots;
    }
    /* A DOS name carries at most one extension separator and never leads
     * with it. Both rules are free and both cut random data hard. */
    if (dots > 1) return false;
    return name[0] != (uint8_t)'.';
}

static xx_glu_stream *xx_glu_parse(Abstractformat *self, xx_pd_struct *pd)
{
    xx_glu_stream *stream = NULL;
    xx_glu_member member;
    uint8_t *data = NULL;
    char *name;
    int64_t total;
    int64_t span;
    int64_t offset = 0;
    int64_t name_offset;
    int64_t name_end;
    int64_t name_length;

    if (!self || !self->device || self->base_address < 0) return NULL;
    if (pd && xx_pd_is_stopped(pd)) return NULL;
    total = xx_io_total_size(self->device);
    if (total < self->base_address) return NULL;
    span = total - self->base_address;
    if (span < XX_GLU_MIN_FILE_SIZE || span > XX_GLU_MAX_FILE_SIZE) {
        return NULL;
    }

    /* The whole container is read at once because detection has to walk all
     * of it anyway: the scan is the detector. */
    data = (uint8_t *)xx_mem_alloc((size_t)span);
    if (!data) return NULL;
    if (!xx_glu_read_at(self, self->base_address, data, (size_t)span)) {
        xx_mem_free(data);
        return NULL;
    }

    stream = (xx_glu_stream *)xx_mem_alloc(sizeof(*stream));
    if (!stream) {
        xx_mem_free(data);
        return NULL;
    }
    xx_mem_zero(stream, sizeof(*stream));

    while (offset < span) {
        size_t consumed = 0U;
        size_t produced = 0U;

        if (pd && xx_pd_is_stopped(pd)) goto fail;
        if (stream->count >= (size_t)XX_GLU_MAX_MEMBERS) goto fail;

        name_offset = offset;
        name_end = offset;
        while (name_end < span && data[name_end] != 0U) ++name_end;
        /* An unterminated name means the chain ran off the end of the file;
         * there is no other way to notice, since nothing records how many
         * members there are. */
        if (name_end >= span) goto fail;

        name_length = name_end - name_offset;
        offset = name_end + 1;
        /* The reference skips an empty name string before starting a member.
         * Nothing in the corpus produces one, but keeping the rule costs
         * nothing and cannot loop: offset always advanced past the NUL. */
        if (name_length == 0) continue;
        if (!xx_glu_name_ok(data + name_offset, name_length)) goto fail;

        /* THE DETECTOR. With no magic anywhere, the fact that the bytes at
         * this offset form a grammatically valid LZW15V stream - opening on
         * a literal, bumping only within fifteen bits, never using a code
         * more than one past the next assignable one, and ending on an
         * explicit END - is most of what separates a GLU archive from an
         * arbitrary file. The strict scan entry point is used rather than a
         * plain decode precisely for those extra rules. */
        if (!xx_lzw15v_scan_memory(data + offset, (size_t)(span - offset), (size_t)XX_GLU_MAX_DECODED, &consumed, &produced)) {
            goto fail;
        }
        if (consumed == 0U || produced == 0U) goto fail;
        if ((int64_t)consumed > span - offset) goto fail;
        if ((int64_t)produced > XX_GLU_MAX_DECODED) goto fail;

        /* The container's own NUL terminator sits at name_end inside this
         * buffer, so the name is already a C string in place. */
        name = xx_str_dup((const char *)(data + name_offset));
        if (!name) goto fail;
        if (!xx_glu_path_safe(name)) {
            xx_str_free(name);
            goto fail;
        }

        xx_mem_zero(&member, sizeof(member));
        member.name = name;
        member.header_offset = self->base_address + name_offset;
        /* The "header" is the name and its terminator; there is nothing
         * else. */
        member.header_size = (name_end + 1) - name_offset;
        member.data_offset = self->base_address + offset;
        member.compressed_size = (int64_t)consumed;
        member.uncompressed_size = (int64_t)produced;
        member.method = XX_GLU_METHOD_LZW15V;
        /* GLU records no timestamp anywhere; reporting anything but zero
         * would be an invention. */
        member.timestamp = 0U;
        /* Flat names only: the format has no directory entries. */
        member.is_folder = false;

        if (!xx_glu_add(stream, &member)) {
            xx_str_free(name);
            goto fail;
        }
        offset += (int64_t)consumed;
    }

    if (stream->count == 0U) goto fail;
    /* THE OTHER HALF OF THE DETECTOR, and the single check a later reader
     * will most want to loosen into "close enough". The chain must consume
     * the container EXACTLY: the last END code lands on the last byte, with
     * no trailing slack and no overlay. Allowing slack here would let any
     * file beginning with one plausible name/stream pair be claimed as a
     * GLU archive. */
    if (offset != span) goto fail;

    xx_mem_free(data);
    stream->archive_size = span;
    return stream;

fail:
    xx_mem_free(data);
    xx_glu_stream_free(stream);
    return NULL;
}

/* The container carries no method field - it carries no fields at all - so
 * parse stamps this one synthetic value and decode refuses anything else.
 * Treating an unrecognised value as stored would hand the caller LZW codes
 * and call them the file. */

/* LZW may legitimately expand a lot, but a member running into the hundreds
 * of megabytes is a runaway, not a file. This is both the scan ceiling in
 * parse and the allocation cap here, so the two can never disagree. */

/* A member's packed extent and plaintext length were both MEASURED by parse,
 * not read from the container, so the equality test below is not a
 * cross-check against a stored value - it is a check that the second pass
 * reproduced the first. A disagreement means the file changed underneath us
 * or the two entry points diverge; either way it is a failure. */
static bool xx_glu_decode(Abstractformat *self, const xx_glu_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd)
{
    uint8_t *input;
    uint8_t *output;
    size_t written = 0U;

    *out = NULL;
    *out_size = 0U;
    if (!self || !member) return false;
    if (pd && xx_pd_is_stopped(pd)) return false;
    if (member->method != XX_GLU_METHOD_LZW15V) return false;
    if (member->compressed_size < 1 || member->uncompressed_size < 1) {
        return false;
    }
    if (member->compressed_size > XX_GLU_MAX_DECODED || member->uncompressed_size > XX_GLU_MAX_DECODED) {
        return false;
    }

    input = (uint8_t *)xx_mem_alloc((size_t)member->compressed_size);
    if (!input) return false;
    if (!xx_glu_read_at(self, member->data_offset, input, (size_t)member->compressed_size)) {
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
    /* compressed_size is the exact extent the scan reported, so the decoder
     * sees this member's bytes and not the next member's name. */
    if (!xx_lzw15v_decode_memory(input, (size_t)member->compressed_size, output, (size_t)member->uncompressed_size, &written) ||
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

void xx_glu_init(xx_glu *archive, xx_io_device *device, int64_t base_address)
XX_ARCHIVE_INIT_BODY(archive, device, base_address, XX_ENDIAN_LITTLE, XX_FILE_TYPE_GLU,
    "application/x-glu", "glu", xx_glu, archive->format.destroy = xx_glu_vtable_destroy;)

xx_glu *xx_glu_create(xx_io_device *device, int64_t base_address)
{
    xx_glu *archive = (xx_glu *)xx_mem_alloc(sizeof(*archive));

    if (!archive) return NULL;
    xx_glu_init(archive, device, base_address);
    return archive;
}

void xx_glu_destroy(xx_glu *archive)
XX_ARCHIVE_DESTROY_BODY(archive)

void xx_glu_free(xx_glu *archive)
XX_ARCHIVE_FREE_BODY(archive, xx_glu_destroy)

static void xx_glu_vtable_destroy(Abstractformat *self)
{
    xx_glu_destroy((xx_glu *)self);
}

/* -------------------------------------------------------------- format -- */

bool xx_glu_check_is_valid(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_VALID_BODY(xx_glu_stream, xx_glu_parse, xx_glu_stream_free)
}

bool xx_glu_handle_base_info(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_HANDLE_BASE_BODY(xx_glu, xx_glu_stream, xx_glu_parse, xx_glu_stream_free)
}

int64_t xx_glu_get_format_size(Abstractformat *self, xx_pd_struct *pd)
{
    return xx_archive_size_cached(self, pd, 0, true);
}

uint64_t xx_glu_get_number_of_archive_records(Abstractformat *self, xx_pd_struct *pd)
{
    if (!self || (!self->base_info_handled && !xx_format_handle_base_info(self, pd))) {
        return 0U;
    }
    return self->is_valid ? ((xx_glu *)self)->number_of_records : 0U;
}

/* ------------------------------------------------------------- records -- */

static bool xx_glu_set_record(xx_archive_record *record, const xx_glu_member *member)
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

xx_archive_record_state *xx_glu_create_archive_records_reading(Abstractformat *self, const xx_list_s *options, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_CREATE_BODY(xx_glu_stream, xx_glu_parse, xx_glu_stream_free, xx_glu_set_record)
}

const xx_archive_record *xx_glu_get_current_archive_record(Abstractformat *self, xx_archive_record_state *state)
{
    return self && state && state->format == self && state->has_record ? &state->current_record : NULL;
}

bool xx_glu_archive_record_move_to_next(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_NEXT_BODY(xx_glu_stream, xx_glu_set_record)
}

XX_ARCHIVE_DEFINE_DECODED_UNPACK_ADAPTERS(xx_glu_unpack_current_archive_record_b14, xx_glu_stream, xx_glu_member, xx_glu_decode, xx_glu_path_safe)
bool xx_glu_unpack_current_archive_record(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    return xx_archive_unpack_decoded_legacy(self, state, &xx_glu_unpack_current_archive_record_b14_ops, pd);
}

void xx_glu_free_archive_records_reading(Abstractformat *self, xx_archive_record_state *state)
{
    (void)self;
    xx_archive_record_state_free(state);
}
