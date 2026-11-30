#include "../../xx_archive_reader_common.h"
#include "../../xx_archive_unpack_helpers.h"
#include "../../xx_archive_reader_templates.h"
#include "../../xx_archive_record_helpers.h"
#include "../../xx_archive_name_policy.h"
#include "../../xx_format_io_helpers.h"
/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * IGF installer containers (*.igf), the multi-member sibling of the
 * single-member IGF compressed file.
 *
 * Header at offset 0:
 *
 *   0x00  u16 LE  magic 0x1324
 *   0x08  i32 LE  total size of the container, which must equal the file
 *   0x0c  i32 LE  a positive count field
 *   0x20  u32 LE  offset of the first member record
 *   0x24  u32 LE  one's complement of that offset
 *
 * Each member record is 0x38 bytes, starting with u16 LE 0xECDB -- the same
 * value that is the whole magic of the single-member IGF file, which is why
 * that magic sits at offset 0 there and never here. The chain ends when the
 * u16 at +0x02 of a record reads 0xFFFF; that terminator is frequently
 * truncated at EOF, so only its first four bytes are ever required.
 *
 * Two record shapes exist. The one the reference extractor hard codes puts
 * the time at +0x14, the sizes at +0x1c/+0x24 and the name at +0x38; a
 * second, otherwise identical shape drops twelve bytes of padding, moving
 * them to +0x10, +0x18/+0x20 and +0x2c. Nothing in the header distinguishes
 * them, so both are walked and the one that reaches the terminator with
 * every extent inside the file wins. The member bytes are identical either
 * way; only the record parse differs.
 *
 * Behind the record sits the NUL-terminated name, and the data then starts
 * at the next multiple of four measured from the record start -- strictly
 * past the terminator, so an already aligned position still advances.
 *
 * Names are absolute DOS paths ("C:\WIN95\~igf0F30.TMP"), so unlike most
 * containers here the raw bytes genuinely may carry a drive colon, a
 * backslash and high-bit codepage characters. They are folded rather than
 * rejected: backslash becomes '/', the colon and the characters a path
 * cannot carry become '_', leading slashes and "../" are neutered.
 *
 * The container states no method number. A member whose raw and packed
 * sizes are both zero is empty and stored; anything else is an LHA -lh4-
 * stream. Those two derived values are what land in member.method.
 *
 * The magic is two bytes, so detection rests on three other things: the
 * stored total size having to equal the real file size (which also rules
 * out an appended overlay), the directory offset having to be the exact
 * one's complement of the word behind it, and the first record carrying the
 * 0xECDB record magic. Those must not be loosened.
 */

#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/formats/installer/igf2/xx_igf2.h"
#include "../../common/xx_format_options.h"

#include "xxfclib/algo/store/xx_store.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/strings/xx_string.h"
#include "xxfclib/algo/lzh/xx_lzh.h"

#include <stdio.h>
#include "xxfclib/data/xx_data.h"

#define XX_IGF2_COPY_CHUNK (64 * 1024)

typedef struct xx_igf2_member_s {
    char *name;
    int64_t header_offset;
    int64_t header_size;
    int64_t data_offset;
    int64_t compressed_size;
    int64_t uncompressed_size;
    uint32_t method;
    uint64_t timestamp;
    bool is_folder;
} xx_igf2_member;

typedef struct xx_igf2_stream_s {
    xx_igf2_member *items;
    size_t count;
    size_t index;
    int64_t archive_size;
} xx_igf2_stream;

static void xx_igf2_vtable_destroy(Abstractformat *self);

/* ------------------------------------------------------------- helpers -- */

static bool xx_igf2_read_at(Abstractformat *self, int64_t offset, uint8_t *buffer, size_t size)
{
    return xx_format_read_exact_abs(self ? self->device : NULL, offset, buffer, size, SIZE_MAX);
}

static bool xx_igf2_range_within(int64_t total, int64_t offset, int64_t size)
{
    return offset >= 0 && size >= 0 && offset <= total && size <= total - offset;
}

/* Refuse anything that would escape the extraction directory. */
static bool xx_igf2_path_safe(const char *name)
{
    return xx_archive_name_policy_ok(name, XX_NAME_LEGACY_SLASH_PARENT);
}

static void xx_igf2_stream_free(void *pointer)
{
    XX_ARCHIVE_STREAM_FREE_BODY(xx_igf2_stream)
}

/* Append a member, taking ownership of @p name. */
static bool xx_igf2_add(xx_igf2_stream *stream, const xx_igf2_member *member)
{
    xx_igf2_member *grown = (xx_igf2_member *)xx_mem_realloc(stream->items, sizeof(*grown) * (stream->count + 1U));

    if (!grown) return false;
    stream->items = grown;
    stream->items[stream->count++] = *member;
    return true;
}

#define XX_IGF2_HEADER_SIZE 0x28
#define XX_IGF2_RECORD_SIZE 0x38
#define XX_IGF2_MAGIC 0x1324U
#define XX_IGF2_RECORD_MAGIC 0xECDBU
#define XX_IGF2_END_TAG 0xFFFFU
#define XX_IGF2_MAX_NAME 1024
#define XX_IGF2_MAX_MEMBERS 65536
#define XX_IGF2_MAX_DECODED (256 * 1024 * 1024)
#define XX_IGF2_METHOD_STORE 0U
#define XX_IGF2_METHOD_LZH4 4U

typedef struct {
    int32_t time_offset;
    int32_t raw_offset;
    int32_t packed_offset;
    int32_t name_offset;
} xx_igf2_layout;

/* Forward declarations: the parse and the decode
 * call into each other's helpers. */
static void xx_igf2_fix_name(const uint8_t *raw, size_t raw_length, char *out, size_t index);
static bool xx_igf2_walk(Abstractformat *self, xx_pd_struct *pd, int64_t span, int64_t directory_offset, const xx_igf2_layout *layout, xx_igf2_stream *stream);
static xx_igf2_stream *xx_igf2_parse(Abstractformat *self, xx_pd_struct *pd);
static bool xx_igf2_decode(Abstractformat *self, const xx_igf2_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd);

/* Shape 0 is what the reference extractor hard codes; shape 1 drops twelve
 * bytes of padding. Nothing in the header says which is in use. */
static const xx_igf2_layout xx_igf2_layouts[2] = {{0x14, 0x1c, 0x24, 0x38}, {0x10, 0x18, 0x20, 0x2c}};

/* Names are absolute DOS paths, so bytes outside 0x20..0x7E are NOT a
 * rejection here: the format genuinely stores a drive colon, backslashes
 * and OEM codepage characters. They are folded to something a destination
 * path can hold instead, exactly as the reference reader does. */
static void xx_igf2_fix_name(const uint8_t *raw, size_t raw_length, char *out, size_t index)
{
    size_t read_at;
    size_t write_at = 0U;
    size_t scan;

    for (read_at = 0U; read_at < raw_length; ++read_at) {
        uint8_t byte = raw[read_at];

        if (byte == (uint8_t)'\\') {
            out[write_at++] = '/';
        } else if (byte == (uint8_t)':' || byte < 0x20U || byte == (uint8_t)'*' || byte == (uint8_t)'?' || byte == (uint8_t)'"' || byte == (uint8_t)'<' ||
                   byte == (uint8_t)'>' || byte == (uint8_t)'|') {
            out[write_at++] = '_';
        } else {
            out[write_at++] = (char)byte;
        }
    }
    out[write_at] = '\0';

    /* An absolute path must not anchor at the destination root. */
    scan = 0U;
    while (out[scan] == '/') ++scan;
    if (scan != 0U) {
        size_t move = 0U;

        while (out[scan + move] != '\0') {
            out[move] = out[scan + move];
            ++move;
        }
        out[move] = '\0';
        write_at = move;
    }

    /* Neuter every component that could climb out of the destination. */
    scan = 0U;
    while ((scan + 2U) < (write_at + 1U) && out[scan] != '\0') {
        if (out[scan] == '.' && out[scan + 1] == '.' && out[scan + 2] == '/') {
            out[scan] = '_';
            out[scan + 1] = '_';
            scan += 3U;
        } else {
            ++scan;
        }
    }

    if (out[0] == '\0') {
        xx_rt_snprintf(out, 32U, "record%u", (unsigned)index);
    }
}

/* Walks the record chain under one candidate layout. Returns true only when
 * the chain ends on the 0xFFFF terminator; whatever could be parsed is left
 * in *stream either way, so a damaged walk is still comparable. */
static bool xx_igf2_walk(Abstractformat *self, xx_pd_struct *pd, int64_t span, int64_t directory_offset, const xx_igf2_layout *layout, xx_igf2_stream *stream)
{
    uint8_t record[XX_IGF2_RECORD_SIZE];
    uint8_t raw_name[XX_IGF2_MAX_NAME];
    char name[XX_IGF2_MAX_NAME + 32];
    int64_t position = directory_offset;

    while ((position + 4) <= span) {
        xx_igf2_member member;
        int64_t raw_size;
        int64_t packed_size;
        int64_t name_offset;
        int64_t name_room;
        int64_t terminator;
        int64_t relative;
        int64_t data_offset;
        int64_t scan;

        if (pd && xx_pd_is_stopped(pd)) return false;
        if (!xx_igf2_read_at(self, self->base_address + position, record, 4U)) {
            return false;
        }
        /* The terminator is often truncated at EOF, so its tag is checked
         * before a whole record is required. */
        if (xx_data_get_u16(record + 2, 2, 0, false) == XX_IGF2_END_TAG) return true;
        /* Every non-terminator record repeats the 0xECDB record magic; this
         * is what stops a wrong layout from walking off into data. */
        if (xx_data_get_u16(record, 2, 0, false) != XX_IGF2_RECORD_MAGIC) return false;
        if (!xx_igf2_range_within(span, position, (int64_t)XX_IGF2_RECORD_SIZE)) {
            return false;
        }
        if (!xx_igf2_read_at(self, self->base_address + position, record, (size_t)XX_IGF2_RECORD_SIZE)) {
            return false;
        }

        raw_size = (int64_t)(int32_t)xx_data_get_u32(record + layout->raw_offset, 4, 0, false);
        packed_size = (int64_t)(int32_t)xx_data_get_u32(record + layout->packed_offset, 4, 0, false);
        if (raw_size < 0 || packed_size < 0) return false;

        name_offset = position + layout->name_offset;
        name_room = span - name_offset;
        if (name_room > XX_IGF2_MAX_NAME) name_room = XX_IGF2_MAX_NAME;
        if (name_room <= 0) return false;
        if (!xx_igf2_read_at(self, self->base_address + name_offset, raw_name, (size_t)name_room)) {
            return false;
        }
        terminator = -1;
        for (scan = 0; scan < name_room; ++scan) {
            if (raw_name[scan] == 0) {
                terminator = scan;
                break;
            }
        }
        /* Terminator at 0 means an empty name, which is also how a wrong
         * layout usually shows itself: it lands on padding. */
        if (terminator <= 0) return false;

        /* The data starts at the next multiple of four measured from the
         * record start, strictly past the terminator, so an already aligned
         * position still advances by four. */
        relative = (name_offset + terminator + 1) - position;
        relative = (relative + 4) & ~(int64_t)3;
        data_offset = position + relative;
        if (data_offset < 0 || data_offset > span) return false;
        if (!xx_igf2_range_within(span, data_offset, packed_size)) return false;

        xx_mem_zero(&member, sizeof(member));
        xx_igf2_fix_name(raw_name, (size_t)terminator, name, stream->count);
        member.name = xx_str_dup(name);
        if (!member.name) return false;
        member.header_offset = self->base_address + position;
        member.header_size = data_offset - position;
        member.data_offset = self->base_address + data_offset;
        member.compressed_size = packed_size;
        if (raw_size == 0 && packed_size == 0) {
            /* The record states no method. Both sizes zero is how this
             * container spells an empty stored member. */
            member.method = XX_IGF2_METHOD_STORE;
            member.uncompressed_size = 0;
        } else {
            member.method = XX_IGF2_METHOD_LZH4;
            member.uncompressed_size = raw_size;
        }
        /* Seconds since the Unix epoch already; 0 means "no timestamp". */
        member.timestamp = (uint64_t)xx_data_get_u32(record + layout->time_offset, 4, 0, false);
        member.is_folder = false;
        if (!xx_igf2_add(stream, &member)) {
            xx_str_free(member.name);
            return false;
        }
        if (stream->count > (size_t)XX_IGF2_MAX_MEMBERS) return false;

        position = data_offset + packed_size;
    }
    /* Ran out of file without meeting a terminator. */
    return false;
}

static xx_igf2_stream *xx_igf2_parse(Abstractformat *self, xx_pd_struct *pd)
{
    xx_igf2_stream *stream = NULL;
    xx_igf2_stream *other = NULL;
    uint8_t header[XX_IGF2_HEADER_SIZE];
    uint8_t first[XX_IGF2_RECORD_SIZE];
    int64_t total;
    int64_t span;
    int64_t directory_offset;
    uint32_t directory_raw;
    uint32_t directory_not;
    bool terminated;

    if (!self || !self->device || self->base_address < 0) return NULL;
    total = xx_io_total_size(self->device);
    if (total < self->base_address) return NULL;
    span = total - self->base_address;
    if (span < (XX_IGF2_HEADER_SIZE + XX_IGF2_RECORD_SIZE)) return NULL;

    if (pd && xx_pd_is_stopped(pd)) return NULL;
    if (!xx_igf2_read_at(self, self->base_address, header, (size_t)XX_IGF2_HEADER_SIZE)) {
        return NULL;
    }
    if (xx_data_get_u16(header, 2, 0, false) != XX_IGF2_MAGIC) return NULL;
    /* The stored size must be the real size: this is what makes a two byte
     * magic safe to detect on, and it also rules out an appended overlay.
     * Loosening it to "<= span" would match on any file that happens to
     * start 24 13. */
    if ((int64_t)(int32_t)xx_data_get_u32(header + 8, 4, 0, false) != span) return NULL;
    if ((int32_t)xx_data_get_u32(header + 0x0c, 4, 0, false) <= 0) return NULL;

    directory_raw = xx_data_get_u32(header + 0x20, 4, 0, false);
    directory_not = xx_data_get_u32(header + 0x24, 4, 0, false);
    if (directory_raw == 0U || directory_raw > 0x7FFFFFFFU) return NULL;
    /* The one's-complement word at 0x24 is the second half of the
     * detection: 32 bits that must invert the directory offset exactly. */
    if (directory_raw != (uint32_t)~directory_not) return NULL;
    directory_offset = (int64_t)directory_raw;
    if (!xx_igf2_range_within(span, directory_offset, (int64_t)XX_IGF2_RECORD_SIZE)) {
        return NULL;
    }

    /* The first record must carry the record magic before any walking is
     * attempted; this is the third leg of the detection. */
    if (!xx_igf2_read_at(self, self->base_address + directory_offset, first, (size_t)XX_IGF2_RECORD_SIZE)) {
        return NULL;
    }
    if (xx_data_get_u16(first, 2, 0, false) != XX_IGF2_RECORD_MAGIC) return NULL;

    stream = (xx_igf2_stream *)xx_mem_alloc(sizeof(*stream));
    if (!stream) return NULL;
    xx_mem_zero(stream, sizeof(*stream));

    terminated = xx_igf2_walk(self, pd, span, directory_offset, &xx_igf2_layouts[0], stream);
    if (!terminated) {
        other = (xx_igf2_stream *)xx_mem_alloc(sizeof(*other));
        if (!other) goto fail;
        xx_mem_zero(other, sizeof(*other));
        if (xx_igf2_walk(self, pd, span, directory_offset, &xx_igf2_layouts[1], other) || (other->count > stream->count)) {
            /* Either the second shape reached the terminator, or neither
             * did and this damaged walk recovered more; the reference
             * layout wins a tie. */
            xx_igf2_stream_free(stream);
            stream = other;
            other = NULL;
        }
        xx_igf2_stream_free(other);
        other = NULL;
    }

    if (stream->count == 0U) goto fail;
    if (pd && xx_pd_is_stopped(pd)) goto fail;

    /* The header's own size field is the archive size, and it was already
     * required to equal the span. */
    stream->archive_size = span;
    return stream;

fail:
    xx_igf2_stream_free(other);
    xx_igf2_stream_free(stream);
    return NULL;
}

/* Refuse to allocate more than this for one member, whatever the record
 * claims: the raw size is attacker-controlled. */

/* The container has no method field; parse derives these two from the
 * stated sizes, so they are the only values that can appear here. */

static bool xx_igf2_decode(Abstractformat *self, const xx_igf2_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd)
{
    uint8_t *packed = NULL;
    uint8_t *plain = NULL;
    size_t written = 0U;

    *out = NULL;
    *out_size = 0U;
    if (!self || !member) return false;
    if (pd && xx_pd_is_stopped(pd)) return false;
    /* Any method but the two parse can produce would mean a reader change
     * that forgot this switch; treating an unknown one as stored hands the
     * caller LZH-coded bytes dressed up as data. */
    if (member->method != XX_IGF2_METHOD_STORE && member->method != XX_IGF2_METHOD_LZH4) {
        return false;
    }
    if (member->compressed_size < 0 || member->uncompressed_size < 0 || member->uncompressed_size > XX_IGF2_MAX_DECODED ||
        (uint64_t)member->compressed_size > (uint64_t)SIZE_MAX) {
        return false;
    }
    if (member->uncompressed_size == 0) {
        /* A member that claims nothing decodes to nothing; the caller still
         * gets a block it can free. No decoder is run, so no decoder can
         * disagree about a length of zero. */
        plain = (uint8_t *)xx_mem_alloc(1U);
        if (!plain) return false;
        plain[0] = 0U;
        *out = plain;
        *out_size = 0U;
        return true;
    }
    if (member->compressed_size <= 0) return false;

    packed = (uint8_t *)xx_mem_alloc((size_t)member->compressed_size);
    if (!packed) return false;
    if (!xx_igf2_read_at(self, member->data_offset, packed, (size_t)member->compressed_size)) {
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

    if (member->method == XX_IGF2_METHOD_STORE) {
        size_t index;
        /* parse only marks a member stored when both sizes are zero, so this
         * path is unreachable for a nonzero length; it is kept so that a
         * future stored variant cannot silently fall through to the LZH
         * decoder. */
        if (member->uncompressed_size != member->compressed_size) {
            xx_mem_free(packed);
            xx_mem_free(plain);
            return false;
        }
        for (index = 0U; index < (size_t)member->uncompressed_size; ++index) {
            plain[index] = packed[index];
        }
        written = (size_t)member->uncompressed_size;
    } else if (!xx_lzh5_decode_memory(packed, (size_t)member->compressed_size, plain, (size_t)member->uncompressed_size, 4, &written)) {
        written = 0U;
        xx_mem_free(packed);
        xx_mem_free(plain);
        return false;
    }
    xx_mem_free(packed);

    /* A short decode reported as success is the one failure a caller cannot
     * detect, so the decoded length must match the record exactly. */
    if (written != (size_t)member->uncompressed_size) {
        xx_mem_free(plain);
        return false;
    }
    *out = plain;
    *out_size = written;
    return true;
}

/* ---------------------------------------------------------- lifecycle --- */

void xx_igf2_init(xx_igf2 *archive, xx_io_device *device, int64_t base_address)
XX_ARCHIVE_INIT_BODY(archive, device, base_address, XX_ENDIAN_LITTLE, XX_FILE_TYPE_IGF2,
    "application/x-igf", "igf", xx_igf2, archive->format.destroy = xx_igf2_vtable_destroy;)

xx_igf2 *xx_igf2_create(xx_io_device *device, int64_t base_address)
{
    xx_igf2 *archive = (xx_igf2 *)xx_mem_alloc(sizeof(*archive));

    if (!archive) return NULL;
    xx_igf2_init(archive, device, base_address);
    return archive;
}

void xx_igf2_destroy(xx_igf2 *archive)
XX_ARCHIVE_DESTROY_BODY(archive)

void xx_igf2_free(xx_igf2 *archive)
{
    if (!archive) return;
    xx_igf2_destroy(archive);
    xx_mem_free(archive);
}

static void xx_igf2_vtable_destroy(Abstractformat *self)
{
    xx_igf2_destroy((xx_igf2 *)self);
}

/* -------------------------------------------------------------- format -- */

bool xx_igf2_check_is_valid(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_VALID_BODY(xx_igf2_stream, xx_igf2_parse, xx_igf2_stream_free)
}

bool xx_igf2_handle_base_info(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_HANDLE_BASE_BODY(xx_igf2, xx_igf2_stream, xx_igf2_parse, xx_igf2_stream_free)
}

int64_t xx_igf2_get_format_size(Abstractformat *self, xx_pd_struct *pd)
{
    return xx_archive_size_cached(self, pd, 0, true);
}

uint64_t xx_igf2_get_number_of_archive_records(Abstractformat *self, xx_pd_struct *pd)
{
    if (!self || (!self->base_info_handled && !xx_format_handle_base_info(self, pd))) {
        return 0U;
    }
    return self->is_valid ? ((xx_igf2 *)self)->number_of_records : 0U;
}

/* ------------------------------------------------------------- records -- */

static bool xx_igf2_set_record(xx_archive_record *record, const xx_igf2_member *member)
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

xx_archive_record_state *xx_igf2_create_archive_records_reading(Abstractformat *self, const xx_list_s *options, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_CREATE_BODY(xx_igf2_stream, xx_igf2_parse, xx_igf2_stream_free, xx_igf2_set_record)
}

const xx_archive_record *xx_igf2_get_current_archive_record(Abstractformat *self, xx_archive_record_state *state)
{
    return self && state && state->format == self && state->has_record ? &state->current_record : NULL;
}

bool xx_igf2_archive_record_move_to_next(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_NEXT_BODY(xx_igf2_stream, xx_igf2_set_record)
}

XX_ARCHIVE_DEFINE_DECODED_UNPACK_ADAPTERS(xx_igf2_unpack_current_archive_record_b14, xx_igf2_stream, xx_igf2_member, xx_igf2_decode, xx_igf2_path_safe)
bool xx_igf2_unpack_current_archive_record(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    return xx_archive_unpack_decoded_legacy(self, state, &xx_igf2_unpack_current_archive_record_b14_ops, pd);
}

void xx_igf2_free_archive_records_reading(Abstractformat *self, xx_archive_record_state *state)
{
    (void)self;
    xx_archive_record_state_free(state);
}
