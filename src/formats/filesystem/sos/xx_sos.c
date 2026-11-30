#include "../../xx_archive_reader_common.h"
#include "../../xx_archive_unpack_helpers.h"
#include "../../xx_archive_reader_templates.h"
#include "../../xx_archive_record_helpers.h"
#include "../../xx_format_io_helpers.h"
/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * SOS bootable Amiga disk images.
 *
 * The container is a whole floppy image -- a whole number of 512-byte sectors,
 * at least thirty-one of them -- that begins with an AmigaDOS bootblock:
 *
 *   +0x00  "DOS"
 *   +0x03  u8 filesystem flag, 0..5
 *   +0x10  "SOS1", the loader's own version tag
 *
 * There is no pointer to the directory anywhere in the bootblock. The
 * directory is found by probing the start of sectors 1..30 (0x200..0x3C00) for
 * a record whose name is "loader"; that record is the first directory entry as
 * well as the anchor.
 *
 * Directory records are 32 bytes, laid out big-endian and consecutive:
 *
 *   +0x00  i32 BE data offset from the start of the image
 *   +0x04  i32 BE data size
 *   +0x08  24 bytes of name, NUL-terminated only when shorter than the field
 *
 * The table ends at the first record whose data offset is zero or whose name
 * is empty; that record is not a member and carries no other meaning.
 *
 * Every member is stored verbatim. There are no timestamps, no checksums and
 * no folders, so a record's only integrity check before the data is read is
 * that its extent lies inside the image.
 */

#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/formats/filesystem/sos/xx_sos.h"
#include "../../common/xx_format_options.h"

#include "xxfclib/algo/store/xx_store.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/strings/xx_string.h"

#include <stdio.h>
#include "xxfclib/data/xx_data.h"

#define XX_SOS_COPY_CHUNK (64 * 1024)

typedef struct xx_sos_member_s {
    char *name;
    int64_t header_offset;
    int64_t header_size;
    int64_t data_offset;
    int64_t compressed_size;
    int64_t uncompressed_size;
    uint32_t method;
    uint64_t timestamp;
    bool is_folder;
    bool unavailable;
} xx_sos_member;

typedef struct xx_sos_stream_s {
    xx_sos_member *items;
    size_t count;
    size_t index;
    int64_t archive_size;
} xx_sos_stream;

static void xx_sos_vtable_destroy(Abstractformat *self);

/* ------------------------------------------------------------- helpers -- */

static bool xx_sos_read_at(Abstractformat *self, int64_t offset, uint8_t *buffer, size_t size)
{
    return xx_format_read_exact_abs(self ? self->device : NULL, offset, buffer, size, SIZE_MAX);
}

static bool xx_sos_range_within(int64_t total, int64_t offset, int64_t size)
{
    return offset >= 0 && size >= 0 && offset <= total && size <= total - offset;
}

/* SOS names are single Amiga filename components, never paths. Keep them
 * single components on Windows too, including its reserved device names. */
static bool xx_sos_path_safe(const char *name)
{
    size_t length, stem_length = 0U, i;
    char stem[5] = {0};
    if (!name || !(length = xx_str_len(name)) || name[length - 1U] == '.' || name[length - 1U] == ' ') return false;
    for (i = 0U; i < length; ++i) {
        unsigned char c = (unsigned char)name[i];
        if (c < 32U || c == 127U || c == '/' || c == '\\' || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|' ||
            (c == ' ' && name[i + 1U] == '.'))
            return false;
        if (stem_length == i && c != '.') {
            if (stem_length < sizeof(stem) - 1U) stem[stem_length] = (char)(c >= 'a' && c <= 'z' ? c - 32U : c);
            ++stem_length;
        }
    }
    if (stem_length == 3U && (!xx_rt_strcmp(stem, "CON") || !xx_rt_strcmp(stem, "PRN") || !xx_rt_strcmp(stem, "AUX") || !xx_rt_strcmp(stem, "NUL"))) return false;
    if (stem_length == 4U && (!xx_rt_strncmp(stem, "COM", 3U) || !xx_rt_strncmp(stem, "LPT", 3U)) && stem[3] >= '1' && stem[3] <= '9') return false;
    return true;
}

static void xx_sos_stream_free(void *pointer)
{
    XX_ARCHIVE_STREAM_FREE_BODY(xx_sos_stream)
}

/* Append a member, taking ownership of @p name. */
static bool xx_sos_add(xx_sos_stream *stream, const xx_sos_member *member)
{
    xx_sos_member *grown = (xx_sos_member *)xx_mem_realloc(stream->items, sizeof(*grown) * (stream->count + 1U));

    if (!grown) return false;
    stream->items = grown;
    stream->items[stream->count++] = *member;
    return true;
}

/* Every member is stored verbatim, so extraction is a bounded copy. */
static bool xx_sos_decode(Abstractformat *self, const xx_sos_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd)
{
    uint8_t *buffer;

    *out = NULL;
    *out_size = 0U;
    if (member->unavailable || member->compressed_size < 0 || (uint64_t)member->compressed_size > (uint64_t)SIZE_MAX) {
        return false;
    }
    buffer = (uint8_t *)xx_mem_alloc(member->compressed_size != 0 ? (size_t)member->compressed_size : 1U);
    if (!buffer) return false;
    if (member->compressed_size != 0 && ((pd && xx_pd_is_stopped(pd)) || !xx_sos_read_at(self, member->data_offset, buffer, (size_t)member->compressed_size))) {
        xx_mem_free(buffer);
        return false;
    }
    *out = buffer;
    *out_size = (size_t)member->compressed_size;
    return true;
}

#define XX_SOS_SECTOR_SIZE 512
#define XX_SOS_BOOTBLOCK_SIZE 0x14
#define XX_SOS_RECORD_SIZE 32
#define XX_SOS_NAME_SIZE 24
#define XX_SOS_FIRST_PROBE_SECTOR 1
#define XX_SOS_LAST_PROBE_SECTOR 0x1E
#define XX_SOS_MAX_DOS_FLAG 5
#define XX_SOS_MAX_MEMBERS 100000

/* The name occupies the whole 24-byte field when it is that long, so there is
 * not always a NUL to stop at. */
static size_t xx_sos_name_length(const uint8_t *record)
{
    size_t length = 0U;

    while (length < (size_t)XX_SOS_NAME_SIZE && record[8 + length] != 0U) {
        ++length;
    }
    return length;
}

static xx_sos_stream *xx_sos_parse(Abstractformat *self, xx_pd_struct *pd)
{
    xx_sos_stream *stream;
    uint8_t boot[XX_SOS_BOOTBLOCK_SIZE];
    uint8_t record[XX_SOS_RECORD_SIZE];
    char name[XX_SOS_NAME_SIZE + 1];
    int64_t total;
    int64_t span;
    int64_t directory_offset = -1;
    int64_t offset;
    int32_t sector;
    size_t length;
    size_t i;
    size_t complete_count = 0U;

    if (!self || !self->device || self->base_address < 0) return NULL;
    total = xx_io_total_size(self->device);
    if (total < self->base_address) return NULL;
    span = total - self->base_address;
    /* A floppy image is a whole number of sectors and has to be long enough
     * for the directory probe to have all thirty sectors to look at. Both are
     * cheap shape checks that a truncated or padded file fails. */
    if (span < (int64_t)(XX_SOS_LAST_PROBE_SECTOR + 1) * XX_SOS_SECTOR_SIZE) {
        return NULL;
    }
    if ((span % XX_SOS_SECTOR_SIZE) != 0) return NULL;

    if (!xx_sos_read_at(self, self->base_address, boot, sizeof(boot))) {
        return NULL;
    }
    if (xx_rt_memcmp(boot, "DOS", 3) != 0) return NULL;
    /* AmigaDOS filesystem flag; values above 5 were never defined. */
    if (boot[3] > XX_SOS_MAX_DOS_FLAG) return NULL;
    /* "SOS1" at +0x10 is what separates this from every other bootable Amiga
     * disk -- "DOS" alone matches all of them, so this is the signature. */
    if (xx_rt_memcmp(boot + 0x10, "SOS1", 4) != 0) return NULL;

    for (sector = XX_SOS_FIRST_PROBE_SECTOR; sector <= XX_SOS_LAST_PROBE_SECTOR; ++sector) {
        int64_t probe = (int64_t)sector * XX_SOS_SECTOR_SIZE;

        if (pd && xx_pd_is_stopped(pd)) return NULL;
        if (!xx_sos_range_within(span, probe, XX_SOS_RECORD_SIZE)) break;
        if (!xx_sos_read_at(self, self->base_address + probe, record, sizeof(record))) {
            return NULL;
        }
        /* Nothing points at the directory: it is located by its first record
         * being named "loader" at the very start of a sector. Together with
         * "SOS1" this is the whole of the format's identification, and a
         * sector-aligned exact-length match is what keeps it narrow. */
        if (xx_sos_name_length(record) == 6U && xx_rt_memcmp(record + 8, "loader", 6) == 0) {
            directory_offset = probe;
            break;
        }
    }
    if (directory_offset < 0) return NULL;

    stream = (xx_sos_stream *)xx_mem_alloc(sizeof(*stream));
    if (!stream) return NULL;
    xx_mem_zero(stream, sizeof(*stream));

    offset = directory_offset;
    for (;;) {
        xx_sos_member member;
        int64_t data_offset;
        int64_t size;

        if (pd && xx_pd_is_stopped(pd)) goto fail;
        /* Running out of image before a terminating record is reached is a
         * damaged directory, not a clean end. */
        if (!xx_sos_range_within(span, offset, XX_SOS_RECORD_SIZE)) goto fail;
        if (!xx_sos_read_at(self, self->base_address + offset, record, sizeof(record))) {
            goto fail;
        }

        /* Both fields are signed 32-bit in the original, so a word with the
         * top bit set is a negative value, not a four-gigabyte one. */
        data_offset = (int64_t)(int32_t)xx_data_get_u32(record, 4, 0, true);
        size = (int64_t)(int32_t)xx_data_get_u32(record + 4, 4, 0, true);
        length = xx_sos_name_length(record);
        /* A zero data offset or an empty name ends the table. Both are a
         * clean stop in the original, not an error. */
        if (data_offset == 0) break;
        if (length == 0U) break;
        if (data_offset < 0 || size < 0) goto fail;
        if (stream->count >= (size_t)XX_SOS_MAX_MEMBERS) goto fail;
        /* The reference decodes the name as Latin-1 and accepts every byte.
         * These are Amiga filenames, ASCII in practice, and a control byte
         * here means the probe has locked onto noise that merely happened to
         * spell "loader" a sector earlier. */
        for (i = 0U; i < length; ++i) {
            if (record[8 + i] < 0x20U || record[8 + i] > 0x7EU) goto fail;
        }
        for (i = 0U; i < length; ++i) name[i] = (char)record[8 + i];
        name[length] = '\0';

        xx_mem_zero(&member, sizeof(member));
        member.name = xx_str_dup(name);
        if (!member.name) goto fail;
        member.header_offset = self->base_address + offset;
        member.header_size = XX_SOS_RECORD_SIZE;
        member.data_offset = self->base_address + data_offset;
        member.compressed_size = size;
        member.uncompressed_size = size;
        member.unavailable = !xx_sos_range_within(span, data_offset, size);
        if (!member.unavailable) ++complete_count;
        if (!xx_sos_add(stream, &member)) {
            xx_str_free(member.name);
            goto fail;
        }
        offset += XX_SOS_RECORD_SIZE;
    }

    /* A short disk image can retain its complete directory and early files.
     * Keep the out-of-range records visible, but never read past the image. */
    if (stream->count == 0U || complete_count == 0U) goto fail;
    /* The members never fill the floppy, but the image IS the container, so
     * its whole span is the format size. */
    stream->archive_size = span;
    return stream;

fail:
    xx_sos_stream_free(stream);
    return NULL;
}

/* ---------------------------------------------------------- lifecycle --- */

void xx_sos_init(xx_sos *archive, xx_io_device *device, int64_t base_address)
XX_ARCHIVE_INIT_BODY(archive, device, base_address, XX_ENDIAN_BIG, XX_FILE_TYPE_SOS,
    "application/x-sos-adf", "adf", xx_sos, archive->format.destroy = xx_sos_vtable_destroy;)

xx_sos *xx_sos_create(xx_io_device *device, int64_t base_address)
{
    xx_sos *archive = (xx_sos *)xx_mem_alloc(sizeof(*archive));

    if (!archive) return NULL;
    xx_sos_init(archive, device, base_address);
    return archive;
}

void xx_sos_destroy(xx_sos *archive)
XX_ARCHIVE_DESTROY_BODY(archive)

void xx_sos_free(xx_sos *archive)
{
    if (!archive) return;
    xx_sos_destroy(archive);
    xx_mem_free(archive);
}

static void xx_sos_vtable_destroy(Abstractformat *self)
{
    xx_sos_destroy((xx_sos *)self);
}

/* -------------------------------------------------------------- format -- */

bool xx_sos_check_is_valid(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_VALID_BODY(xx_sos_stream, xx_sos_parse, xx_sos_stream_free)
}

bool xx_sos_handle_base_info(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_HANDLE_BASE_BODY(xx_sos, xx_sos_stream, xx_sos_parse, xx_sos_stream_free)
}

int64_t xx_sos_get_format_size(Abstractformat *self, xx_pd_struct *pd)
{
    return xx_archive_size_cached(self, pd, 0, true);
}

uint64_t xx_sos_get_number_of_archive_records(Abstractformat *self, xx_pd_struct *pd)
{
    if (!self || (!self->base_info_handled && !xx_format_handle_base_info(self, pd))) {
        return 0U;
    }
    return self->is_valid ? ((xx_sos *)self)->number_of_records : 0U;
}

/* ------------------------------------------------------------- records -- */

static bool xx_sos_set_record(xx_archive_record *record, const xx_sos_member *member)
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

xx_archive_record_state *xx_sos_create_archive_records_reading(Abstractformat *self, const xx_list_s *options, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_CREATE_BODY(xx_sos_stream, xx_sos_parse, xx_sos_stream_free, xx_sos_set_record)
}

const xx_archive_record *xx_sos_get_current_archive_record(Abstractformat *self, xx_archive_record_state *state)
{
    return self && state && state->format == self && state->has_record ? &state->current_record : NULL;
}

bool xx_sos_archive_record_move_to_next(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_NEXT_BODY(xx_sos_stream, xx_sos_set_record)
}

XX_ARCHIVE_DEFINE_DECODED_UNPACK_ADAPTERS(xx_sos_unpack_current_archive_record_b14, xx_sos_stream, xx_sos_member, xx_sos_decode, xx_sos_path_safe)
bool xx_sos_unpack_current_archive_record(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    return xx_archive_unpack_decoded_legacy(self, state, &xx_sos_unpack_current_archive_record_b14_ops, pd);
}

void xx_sos_free_archive_records_reading(Abstractformat *self, xx_archive_record_state *state)
{
    (void)self;
    xx_archive_record_state_free(state);
}
