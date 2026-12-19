/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Second Nature Software Inc. screen-saver resource modules
 * (.SNX picture, .REF reference/credits, .BMX splash).
 *
 *   banner, 32 bytes at 0x00:
 *     0x00  "Second Nature Software Inc. ", 28 bytes
 *     0x1c  three-letter kind: "SNX", "REF" or "BMX"
 *     0x1f  NUL terminator
 *
 * In .BMX the banner and directory are stored plainly; in .SNX and .REF the
 * whole header/directory region is stored as its ONE'S COMPLEMENT, so the
 * banner reads AC 9A 9C 90 ... on disk. Member payloads are never
 * complemented, in any kind.
 *
 * All integers are little-endian and every name field is 13 bytes wide, NUL
 * terminated, with stale bytes of a longer previous name left after the
 * terminator ("2080.JIF\0JIF\0" is a real corpus entry).
 *
 *   BMX  0x20  u16 member count
 *        0x22  count entries of 21 bytes: name[13], u32 offset, u32 size
 *
 *   REF  0x20  u16 text-member count
 *        0x22  u16 image-member count
 *        0x24  (text + image) entries of 31 bytes: name[13], u16 kind,
 *              u32 offset, u32 size, u16 rect[4] (screen placement)
 *        The table is padded to six slots on every known sample, so member
 *        data starts at 222; that constant is not assumed here.
 *
 *   SNX  0x20  title[64], 0x60 caption[128], 0xe0 description[128]
 *        0x160 u16 sequence id, u16 width, u16 height
 *        0x166 exactly three 21-byte slots, same shape as BMX. There is no
 *              count field. Slot 2 usually names the companion .REF with a
 *              zero offset and size, which is a reference, not a member.
 *
 * Members are STORED; the format has no compression and no method field.
 * A .JIF member can contain a 554-byte Second Nature picture wrapper before
 * its JPEG stream. In that case the image payload starts at the JPEG marker,
 * which is what the reference extractor publishes under the .JIF name.
 * .REF and .BMX pictures carry a shorter (42-byte) header tagged
 * 18 30 00 31 at +16; it is stripped the same way, up to the JPEG start.
 * A member whose extent runs past end of file (a truncated module) is
 * listed with its declared size and fails extraction.
 * Member offsets are absolute and unordered, so the archive ends at the
 * furthest member extent rather than at the last entry.
 *
 * The 28-byte banner literal - in its plain or complemented form - plus the
 * terminating NUL and the closed set of three kinds is what keeps a stray
 * file from parsing; the directory shape is chosen by the kind and cannot
 * be guessed from the data.
 */

#include "../../xx_archive_reader_common.h"
#include "../../xx_archive_unpack_helpers.h"
#include "../../xx_archive_reader_templates.h"
#include "../../xx_archive_record_helpers.h"
#include "../../xx_archive_name_policy.h"
#include "../../xx_format_io_helpers.h"
#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/formats/image/secondnature/xx_secondnature.h"
#include "../../common/xx_format_options.h"

#include "xxfclib/algo/store/xx_store.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/strings/xx_string.h"

#include <stdio.h>
#include "xxfclib/data/xx_data.h"

#define XX_SECONDNATURE_COPY_CHUNK (64 * 1024)

typedef struct xx_secondnature_member_s {
    char *name;
    int64_t header_offset;
    int64_t header_size;
    int64_t data_offset;
    int64_t compressed_size;
    int64_t uncompressed_size;
    uint32_t method;
    uint64_t timestamp;
    bool is_folder;
    bool truncated; /* extent runs past EOF: listed, never extracted */
} xx_secondnature_member;

typedef struct xx_secondnature_stream_s {
    xx_secondnature_member *items;
    size_t count;
    size_t index;
    int64_t archive_size;
} xx_secondnature_stream;

static void xx_secondnature_vtable_destroy(Abstractformat *self);

/* ------------------------------------------------------------- helpers -- */

static bool xx_secondnature_read_at(Abstractformat *self, int64_t offset, uint8_t *buffer, size_t size)
{
    return xx_format_read_exact_abs(self ? self->device : NULL, offset, buffer, size, SIZE_MAX);
}

static bool xx_secondnature_range_within(int64_t total, int64_t offset, int64_t size)
{
    return offset >= 0 && size >= 0 && offset <= total && size <= total - offset;
}

/* Refuse anything that would escape the extraction directory. */
static bool xx_secondnature_path_safe(const char *name)
{
    return xx_archive_name_policy_ok(name, XX_NAME_LEGACY_SLASH_PARENT);
}

static void xx_secondnature_stream_free(void *pointer)
{
    XX_ARCHIVE_STREAM_FREE_BODY(xx_secondnature_stream)
}

/* Append a member, taking ownership of @p name. */
static bool xx_secondnature_add(xx_secondnature_stream *stream, const xx_secondnature_member *member)
{
    xx_secondnature_member *grown = (xx_secondnature_member *)xx_mem_realloc(stream->items, sizeof(*grown) * (stream->count + 1U));

    if (!grown) return false;
    stream->items = grown;
    stream->items[stream->count++] = *member;
    return true;
}

/* Every member is stored verbatim, so extraction is a bounded copy. */
static bool xx_secondnature_decode(Abstractformat *self, const xx_secondnature_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd)
{
    uint8_t *buffer;

    *out = NULL;
    *out_size = 0U;
    /* A member cut by end of file is damaged, not short. */
    if (member->truncated || member->compressed_size < 0 || (uint64_t)member->compressed_size > (uint64_t)SIZE_MAX) {
        return false;
    }
    buffer = (uint8_t *)xx_mem_alloc(member->compressed_size != 0 ? (size_t)member->compressed_size : 1U);
    if (!buffer) return false;
    if (member->compressed_size != 0 && ((pd && xx_pd_is_stopped(pd)) || !xx_secondnature_read_at(self, member->data_offset, buffer, (size_t)member->compressed_size))) {
        xx_mem_free(buffer);
        return false;
    }
    *out = buffer;
    *out_size = (size_t)member->compressed_size;
    return true;
}

#define XX_SECONDNATURE_BANNER_SIZE 32
#define XX_SECONDNATURE_BANNER_TEXT_SIZE 28
#define XX_SECONDNATURE_KIND_OFFSET 28
#define XX_SECONDNATURE_NAME_FIELD 13

#define XX_SECONDNATURE_KIND_SNX 1
#define XX_SECONDNATURE_KIND_REF 2
#define XX_SECONDNATURE_KIND_BMX 3

#define XX_SECONDNATURE_COUNT_OFFSET 0x20
#define XX_SECONDNATURE_BMX_DIR_OFFSET 0x22
#define XX_SECONDNATURE_BMX_ENTRY_SIZE 21
#define XX_SECONDNATURE_REF_DIR_OFFSET 0x24
#define XX_SECONDNATURE_REF_ENTRY_SIZE 31
#define XX_SECONDNATURE_SNX_DIR_OFFSET 0x166
#define XX_SECONDNATURE_SNX_ENTRY_SIZE 21
#define XX_SECONDNATURE_SNX_SLOTS 3

#define XX_SECONDNATURE_MAX_MEMBERS 4096
#define XX_SECONDNATURE_REF_MAX_MEMBERS 64
#define XX_SECONDNATURE_MAX_ENTRY_SIZE 31
#define XX_SECONDNATURE_MAX_MEMBER_SIZE 0x10000000
#define XX_SECONDNATURE_JIF_WRAPPER_SIZE 554

static bool xx_secondnature_wrapped_jpeg(Abstractformat *self, int64_t offset, int64_t size, const char *name)
{
    static const uint8_t wrapper_magic[4] = {0x18U, 0x9cU, 0x9cU, 0x2aU};
    uint8_t header[4];
    uint8_t jpeg_start[2];
    uint8_t jpeg_end[2];
    size_t length;

    if (!name || size < XX_SECONDNATURE_JIF_WRAPPER_SIZE + 4) return false;
    length = xx_rt_strlen(name);
    if (length < 4U || name[length - 4U] != '.' || (name[length - 3U] != 'J' && name[length - 3U] != 'j') || (name[length - 2U] != 'I' && name[length - 2U] != 'i') ||
        (name[length - 1U] != 'F' && name[length - 1U] != 'f')) {
        return false;
    }
    return xx_secondnature_read_at(self, offset, header, sizeof(header)) && xx_rt_memcmp(header, wrapper_magic, sizeof(header)) == 0 &&
           xx_secondnature_read_at(self, offset + XX_SECONDNATURE_JIF_WRAPPER_SIZE, jpeg_start, sizeof(jpeg_start)) && jpeg_start[0] == 0xffU && jpeg_start[1] == 0xd8U &&
           xx_secondnature_read_at(self, offset + size - 2, jpeg_end, sizeof(jpeg_end)) && jpeg_end[0] == 0xffU && jpeg_end[1] == 0xd9U;
}

/* The other Second Nature picture header, the one .REF and .BMX members
 * carry (42 bytes on every known sample): it starts with 0x18 and holds the
 * tag 18 30 00 31 at +16, and the JFIF stream follows it.  As in the
 * reference reader, the JPEG start (FF D8 FF) is searched for inside the
 * first 1 KiB instead of being assumed at +42.  Returns the number of
 * wrapper bytes to skip, or 0 when the member is not wrapped this way. */
#define XX_SECONDNATURE_JIF_MIN_HEADER 20
#define XX_SECONDNATURE_JIF_TAG_OFFSET 16
#define XX_SECONDNATURE_JIF_SCAN_WINDOW 1024
static int64_t xx_secondnature_jif_header_size(Abstractformat *self, int64_t offset, int64_t size)
{
    static const uint8_t tag[4] = {0x18U, 0x30U, 0x00U, 0x31U};
    uint8_t probe[XX_SECONDNATURE_JIF_SCAN_WINDOW];
    size_t probe_size;
    size_t index;

    if (size < XX_SECONDNATURE_JIF_MIN_HEADER) return 0;
    probe_size = size > XX_SECONDNATURE_JIF_SCAN_WINDOW ? (size_t)XX_SECONDNATURE_JIF_SCAN_WINDOW : (size_t)size;
    if (!xx_secondnature_read_at(self, offset, probe, probe_size)) return 0;
    if (probe[0] != 0x18U || xx_rt_memcmp(probe + XX_SECONDNATURE_JIF_TAG_OFFSET, tag, sizeof(tag)) != 0) return 0;
    for (index = 0U; index + 3U <= probe_size; ++index) {
        if (probe[index] == 0xffU && probe[index + 1U] == 0xd8U && probe[index + 2U] == 0xffU) return (int64_t)index;
    }
    return 0;
}

/* .SNX and .REF store the whole header/directory region as its one's
 * complement; member payloads are plain in every kind, which is why the JPEG
 * streams are visible unaltered in a raw dump of a .REF. */
static void xx_secondnature_unmask(uint8_t *data, size_t size, bool complemented)
{
    size_t index;

    if (!complemented) return;
    for (index = 0U; index < size; ++index) {
        data[index] = (uint8_t)(~data[index]);
    }
}

static bool xx_secondnature_name_valid(const uint8_t *name, size_t length)
{
    size_t index;

    /* The name must end before the 13th byte: a field filled edge to edge
     * carries no terminator and is misparsed data, not a name. */
    if (length == 0U || length >= (size_t)XX_SECONDNATURE_NAME_FIELD) {
        return false;
    }
    for (index = 0U; index < length; ++index) {
        uint8_t character = name[index];

        if (character < 0x20U || character > 0x7EU) return false;
        /* DOS 8.3 names only - the format has no directories, so rejecting
         * the separators here also makes a path escape unrepresentable. */
        if (character == '/' || character == '\\' || character == ':' || character == '*' || character == '?' || character == '"' || character == '<' ||
            character == '>' || character == '|') {
            return false;
        }
    }
    return true;
}

static xx_secondnature_stream *xx_secondnature_parse(Abstractformat *self, xx_pd_struct *pd)
{
    static const uint8_t banner_text[XX_SECONDNATURE_BANNER_TEXT_SIZE] = {'S', 'e', 'c', 'o', 'n', 'd', ' ', 'N', 'a', 't', 'u', 'r', 'e', ' ',
                                                                          'S', 'o', 'f', 't', 'w', 'a', 'r', 'e', ' ', 'I', 'n', 'c', '.', ' '};
    static const uint8_t kind_snx[3] = {'S', 'N', 'X'};
    static const uint8_t kind_ref[3] = {'R', 'E', 'F'};
    static const uint8_t kind_bmx[3] = {'B', 'M', 'X'};
    xx_secondnature_stream *stream = NULL;
    uint8_t banner[XX_SECONDNATURE_BANNER_SIZE];
    uint8_t counts[4];
    uint8_t entry[XX_SECONDNATURE_MAX_ENTRY_SIZE];
    bool complemented = false;
    int kind = 0;
    int64_t total;
    int64_t span;
    int64_t count;
    int64_t index;
    int64_t dir_offset;
    int64_t entry_size;
    int64_t dir_size;
    int64_t dir_end;
    int64_t archive_end;

    if (!self || !self->device || self->base_address < 0) return NULL;
    total = xx_io_total_size(self->device);
    if (total < self->base_address) return NULL;
    span = total - self->base_address;
    /* A banner with nowhere for even one directory entry is not an archive. */
    if (span < XX_SECONDNATURE_BANNER_SIZE + XX_SECONDNATURE_BMX_ENTRY_SIZE) {
        return NULL;
    }
    if (!xx_secondnature_read_at(self, self->base_address, banner, sizeof(banner))) {
        return NULL;
    }

    /* The banner literal is the format's only real signature. It appears
     * plainly in .BMX and as its one's complement in .SNX/.REF, and which of
     * the two matched also decides how the rest of the header is read - so
     * this test cannot be loosened to a prefix or a case-insensitive match
     * without losing the mask decision with it. */
    if (xx_rt_memcmp(banner, banner_text, sizeof(banner_text)) != 0) {
        xx_secondnature_unmask(banner, sizeof(banner), true);
        if (xx_rt_memcmp(banner, banner_text, sizeof(banner_text)) != 0) {
            return NULL;
        }
        complemented = true;
    }
    /* Exactly 32 bytes: the literal, a three-letter kind and a terminator.
     * The NUL is what stops a longer sentence starting with the literal. */
    if (banner[XX_SECONDNATURE_BANNER_SIZE - 1] != 0U) return NULL;

    if (xx_rt_memcmp(banner + XX_SECONDNATURE_KIND_OFFSET, kind_snx, sizeof(kind_snx)) == 0) {
        kind = XX_SECONDNATURE_KIND_SNX;
    } else if (xx_rt_memcmp(banner + XX_SECONDNATURE_KIND_OFFSET, kind_ref, sizeof(kind_ref)) == 0) {
        kind = XX_SECONDNATURE_KIND_REF;
    } else if (xx_rt_memcmp(banner + XX_SECONDNATURE_KIND_OFFSET, kind_bmx, sizeof(kind_bmx)) == 0) {
        kind = XX_SECONDNATURE_KIND_BMX;
    } else {
        /* The kind set is closed: an unknown kind gives no directory shape,
         * so there is nothing to fall back to. */
        return NULL;
    }

    if (kind == XX_SECONDNATURE_KIND_BMX) {
        if (!xx_secondnature_read_at(self, self->base_address + XX_SECONDNATURE_COUNT_OFFSET, counts, 2U)) {
            return NULL;
        }
        xx_secondnature_unmask(counts, 2U, complemented);
        count = (int64_t)xx_data_get_u16(counts, 2, 0, false);
        if (count < 1 || count > XX_SECONDNATURE_MAX_MEMBERS) return NULL;
        dir_offset = XX_SECONDNATURE_BMX_DIR_OFFSET;
        entry_size = XX_SECONDNATURE_BMX_ENTRY_SIZE;
    } else if (kind == XX_SECONDNATURE_KIND_REF) {
        int64_t text_count;
        int64_t image_count;

        if (!xx_secondnature_read_at(self, self->base_address + XX_SECONDNATURE_COUNT_OFFSET, counts, 4U)) {
            return NULL;
        }
        xx_secondnature_unmask(counts, 4U, complemented);
        /* Two counts - text members first, then image members - but the
         * entries themselves are one run in that same order, so the sum is
         * the entry count. */
        text_count = (int64_t)xx_data_get_u16(counts, 2, 0, false);
        image_count = (int64_t)xx_data_get_u16(counts + 2, 2, 0, false);
        if (text_count > XX_SECONDNATURE_REF_MAX_MEMBERS) return NULL;
        if (image_count > XX_SECONDNATURE_REF_MAX_MEMBERS) return NULL;
        count = text_count + image_count;
        if (count < 1 || count > XX_SECONDNATURE_REF_MAX_MEMBERS) return NULL;
        dir_offset = XX_SECONDNATURE_REF_DIR_OFFSET;
        entry_size = XX_SECONDNATURE_REF_ENTRY_SIZE;
    } else {
        /* .SNX carries no count: the table is exactly three slots, and an
         * empty slot is recognised by an empty name or a zero size. */
        count = XX_SECONDNATURE_SNX_SLOTS;
        dir_offset = XX_SECONDNATURE_SNX_DIR_OFFSET;
        entry_size = XX_SECONDNATURE_SNX_ENTRY_SIZE;
    }

    dir_size = count * entry_size;
    if (!xx_secondnature_range_within(span, dir_offset, dir_size)) return NULL;
    dir_end = dir_offset + dir_size;

    stream = (xx_secondnature_stream *)xx_mem_alloc(sizeof(*stream));
    if (!stream) return NULL;
    xx_mem_zero(stream, sizeof(*stream));

    archive_end = dir_end;

    for (index = 0; index < count; ++index) {
        xx_secondnature_member member;
        char *name;
        size_t name_length = 0U;
        size_t copy;
        int64_t entry_offset;
        int64_t value_offset;
        int64_t data_offset;
        int64_t data_size;
        bool truncated;

        if (pd && xx_pd_is_stopped(pd)) goto fail;
        entry_offset = dir_offset + (index * entry_size);
        if (!xx_secondnature_read_at(self, self->base_address + entry_offset, entry, (size_t)entry_size)) {
            goto fail;
        }
        xx_secondnature_unmask(entry, (size_t)entry_size, complemented);

        while (name_length < (size_t)XX_SECONDNATURE_NAME_FIELD && entry[name_length] != 0U) {
            ++name_length;
        }

        /* .REF puts a u16 member kind between the name and the values; the
         * other two shapes do not. */
        value_offset = (kind == XX_SECONDNATURE_KIND_REF) ? (XX_SECONDNATURE_NAME_FIELD + 2) : XX_SECONDNATURE_NAME_FIELD;
        data_offset = (int64_t)xx_data_get_u32(entry + value_offset, 4, 0, false);
        data_size = (int64_t)xx_data_get_u32(entry + value_offset + 4, 4, 0, false);

        /* Some SNX writers leave all-one offset/size sentinels in unused
         * picture slots and companion REF slots. Accept only those exact
         * sentinels, with either a valid name or an all-one name field. */
        if (kind == XX_SECONDNATURE_KIND_SNX && data_offset == (int64_t)UINT32_MAX && data_size == (int64_t)UINT32_MAX) {
            bool all_ones = true;
            size_t byte;
            for (byte = 0U; byte < XX_SECONDNATURE_NAME_FIELD; ++byte)
                if (entry[byte] != 0xffU) all_ones = false;
            if (all_ones || xx_secondnature_name_valid(entry, name_length)) continue;
            goto fail;
        }

        /* Unused slot: .SNX pads its table to three, and a .REF slot that
         * merely names a companion file carries a zero offset and size. */
        if (name_length == 0U && data_offset == 0 && data_size == 0) continue;
        if (!xx_secondnature_name_valid(entry, name_length)) {
            /* A .SNX slot may name a companion module with no payload; a
             * malformed name anywhere else means this is not our format. */
            if (kind == XX_SECONDNATURE_KIND_SNX && data_size == 0) continue;
            goto fail;
        }
        if (data_size == 0) continue; /* reference-only slot, not a member */
        if (data_size > XX_SECONDNATURE_MAX_MEMBER_SIZE) goto fail;
        /* Offsets are absolute and must land past the directory: a member
         * overlapping its own table is the strongest structural check the
         * directory offers once the banner has matched. */
        if (data_offset < dir_end) goto fail;
        /* A truncated file keeps its original directory (one corpus .REF is
         * the first 518 bytes of a 19417-byte module).  The reference reader
         * lists such a file and so does this one, but a member whose extent
         * runs past EOF is marked truncated: it is listed with its declared
         * size and its extraction fails, instead of producing a silently
         * shortened (or empty) file the way the reference reader does. */
        truncated = !xx_secondnature_range_within(span, data_offset, data_size);

        copy = name_length;
        name = (char *)xx_mem_alloc(copy + 1U);
        if (!name) goto fail;
        for (value_offset = 0; value_offset < (int64_t)copy; ++value_offset) {
            name[value_offset] = (char)entry[value_offset];
        }
        name[copy] = '\0';

        xx_mem_zero(&member, sizeof(member));
        member.name = name;
        member.header_offset = self->base_address + entry_offset;
        member.header_size = entry_size;
        member.data_offset = self->base_address + data_offset;
        member.compressed_size = data_size;
        member.uncompressed_size = data_size;
        member.truncated = truncated;
        if (truncated) {
            /* Nothing is probed past EOF: no wrapper is stripped. */
        } else if (xx_secondnature_wrapped_jpeg(self, member.data_offset, data_size, name)) {
            member.data_offset += XX_SECONDNATURE_JIF_WRAPPER_SIZE;
            member.compressed_size -= XX_SECONDNATURE_JIF_WRAPPER_SIZE;
            member.uncompressed_size -= XX_SECONDNATURE_JIF_WRAPPER_SIZE;
        } else {
            int64_t skip = xx_secondnature_jif_header_size(self, member.data_offset, data_size);
            member.data_offset += skip;
            member.compressed_size -= skip;
            member.uncompressed_size -= skip;
        }
        if (!xx_secondnature_add(stream, &member)) {
            xx_str_free(name);
            goto fail;
        }
        if (data_offset + data_size > archive_end) {
            archive_end = data_offset + data_size;
        }
    }

    /* A directory of nothing but empty slots is not an archive. */
    if (stream->count == 0U) goto fail;
    stream->archive_size = (archive_end < span) ? archive_end : span;
    return stream;

fail:
    xx_secondnature_stream_free(stream);
    return NULL;
}

/* ---------------------------------------------------------- lifecycle --- */

void xx_secondnature_init(xx_secondnature *archive, xx_io_device *device, int64_t base_address)
XX_ARCHIVE_INIT_BODY(archive, device, base_address, XX_ENDIAN_LITTLE, XX_FILE_TYPE_SECONDNATURE,
    "application/x-second-nature", "snx", xx_secondnature, archive->format.destroy = xx_secondnature_vtable_destroy;)

xx_secondnature *xx_secondnature_create(xx_io_device *device, int64_t base_address)
XX_ARCHIVE_CREATE_EARLY_BODY(xx_secondnature, archive, xx_secondnature_init, device, base_address)

void xx_secondnature_destroy(xx_secondnature *archive)
XX_ARCHIVE_DESTROY_BODY(archive)

void xx_secondnature_free(xx_secondnature *archive)
{
    if (!archive) return;
    xx_secondnature_destroy(archive);
    xx_mem_free(archive);
}

static void xx_secondnature_vtable_destroy(Abstractformat *self)
{
    xx_secondnature_destroy((xx_secondnature *)self);
}

/* -------------------------------------------------------------- format -- */

bool xx_secondnature_check_is_valid(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_VALID_BODY(xx_secondnature_stream, xx_secondnature_parse, xx_secondnature_stream_free)
}

bool xx_secondnature_handle_base_info(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_HANDLE_BASE_BODY(xx_secondnature, xx_secondnature_stream, xx_secondnature_parse, xx_secondnature_stream_free)
}

int64_t xx_secondnature_get_format_size(Abstractformat *self, xx_pd_struct *pd)
{
    return xx_archive_size_cached(self, pd, 0, true);
}

uint64_t xx_secondnature_get_number_of_archive_records(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_COUNT_CACHED_BODY(self, pd, ((xx_secondnature *)self)->number_of_records, true)
}

/* ------------------------------------------------------------- records -- */

static bool xx_secondnature_set_record(xx_archive_record *record, const xx_secondnature_member *member)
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

xx_archive_record_state *xx_secondnature_create_archive_records_reading(Abstractformat *self, const xx_list_s *options, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_CREATE_BODY(xx_secondnature_stream, xx_secondnature_parse, xx_secondnature_stream_free, xx_secondnature_set_record)
}

const xx_archive_record *xx_secondnature_get_current_archive_record(Abstractformat *self, xx_archive_record_state *state)
{
    return self && state && state->format == self && state->has_record ? &state->current_record : NULL;
}

bool xx_secondnature_archive_record_move_to_next(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_NEXT_BODY(xx_secondnature_stream, xx_secondnature_set_record)
}

XX_ARCHIVE_DEFINE_DECODED_UNPACK_ADAPTERS(xx_secondnature_unpack, xx_secondnature_stream, xx_secondnature_member, xx_secondnature_decode, xx_secondnature_path_safe)
bool xx_secondnature_unpack_current_archive_record(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    return xx_archive_unpack_decoded_legacy(self, state, &xx_secondnature_unpack_ops, pd);
}

void xx_secondnature_free_archive_records_reading(Abstractformat *self, xx_archive_record_state *state)
{
    (void)self;
    xx_archive_record_state_free(state);
}
