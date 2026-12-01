/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Reader for the DOS-era .CAT catalogue: a bare uint16 member count followed
 * by that many 24-byte entries {char name[12]; uint32 dos_time; uint32 size;
 * uint32 offset} and then the member bodies, always stored and always laid
 * out back to back starting immediately after the directory.  The format has
 * no signature at all, so validity rests entirely on that chain: the first
 * member must begin exactly at 2 + 24*count and every following member must
 * begin exactly where the previous one ended, with the last one ending at the
 * end of the file.  Layout derived from the corpus in F:\ARC\ARC\CAT.
 */
#include "../../xx_archive_reader_templates.h"
#include "../../xx_archive_names.h"
#include "../../xx_archive_name_policy.h"
#include "../../xx_format_io_helpers.h"
#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/formats/game/cat/xx_cat.h"
#include "../../common/xx_format_options.h"

#include "xxfclib/algo/store/xx_store.h"
#include "xxfclib/io/xx_io.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/strings/xx_string.h"

#include <limits.h>
#include "xxfclib/data/xx_data.h"

#ifdef CAT
#define XX_CAT_FILE_TYPE XX_FILE_TYPE_CAT
#else
#define XX_CAT_FILE_TYPE XX_FILE_TYPE_UNKNOWN
#endif

#define CAT_MAX_MEMBERS 1048576U

typedef struct cat_member_s {
    char *name;
    int64_t header_offset;
    int64_t header_size;
    int64_t data_offset;
    int64_t packed_size;
    uint64_t unpacked_size;
    uint32_t method;
    uint32_t crc;
    uint32_t dos_time;
    bool folder;
} cat_member;

typedef struct cat_stream_s {
    cat_member *items;
    size_t count;
    size_t index;
    int64_t archive_size;
} cat_stream;

static bool cat_read_at(xx_io_device *device, int64_t offset, void *buffer, size_t size)
{
    return (buffer || size == 0U) && xx_format_read_exact_abs(device, offset, buffer, size, SIZE_MAX);
}

/* Every name field in these containers is a fixed-width buffer whose tail is
 * uninitialised builder heap, so only the bytes before the first NUL are ever
 * surfaced, and separators and traversal components are made harmless. */
static char *cat_normalize_name(const uint8_t *bytes, size_t size)
{
    return xx_archive_normalize_legacy_name(bytes, size, true);
}

/* A member name that survives to the filesystem must be a plain relative
 * path; anything else makes the member invalid rather than renamed. */
static bool cat_safe_output_name(const char *name)
{
    return xx_archive_name_policy_ok(name, XX_NAME_LEGACY_COMPONENTS);
}

/* The raw 8.3 fields of these DOS-era containers are the only evidence that a
 * candidate offset really is a header, so a byte that cannot appear in a name
 * rejects the file instead of being scrubbed. */
static bool cat_plausible_raw_name(const uint8_t *bytes, size_t size)
{
    size_t index;
    if (!bytes || size == 0U || bytes[0] == 0U) return false;
    for (index = 0U; index < size; ++index) {
        uint8_t c = bytes[index];
        if (c == 0U) return true;
        if (c < 0x20U || c == 0x7fU) return false;
    }
    return true;
}

static void cat_stream_free(void *opaque)
{
    cat_stream *stream = (cat_stream *)opaque;
    size_t index;
    if (!stream) return;
    for (index = 0U; index < stream->count; ++index)
        if (stream->items[index].name) xx_str_free(stream->items[index].name);
    if (stream->items) xx_mem_free(stream->items);
    xx_mem_free(stream);
}

static bool cat_add_member(cat_stream *stream, const cat_member *member)
{
    cat_member *grown;
    if (!stream || !member || stream->count >= CAT_MAX_MEMBERS || stream->count > SIZE_MAX / sizeof(*grown) - 1U) return false;
    grown = (cat_member *)xx_mem_realloc(stream->items, (stream->count + 1U) * sizeof(*grown));
    if (!grown) return false;
    stream->items = grown;
    stream->items[stream->count++] = *member;
    return true;
}

#define CAT_ENTRY_SIZE 24U
#define CAT_NAME_SIZE 12U

static bool cat_parse(Abstractformat *format, cat_stream **result)
{
    uint8_t header[2];
    uint8_t *directory = NULL;
    cat_stream *stream = NULL;
    int64_t total, size, cursor;
    uint32_t count, index;
    size_t directory_size;
    if (!format || !format->device || !result || format->base_address < 0) return false;
    total = xx_io_total_size(format->device);
    if (total < format->base_address) return false;
    size = total - format->base_address;
    if (size < (int64_t)sizeof(header) || !cat_read_at(format->device, format->base_address, header, sizeof(header))) return false;
    count = xx_data_get_u16(header, 2, 0, false);
    /* Bound the directory against the real file before allocating it. */
    if (count == 0U || count > CAT_MAX_MEMBERS || (int64_t)count > (size - 2) / (int64_t)CAT_ENTRY_SIZE) return false;
    directory_size = (size_t)count * CAT_ENTRY_SIZE;
    directory = (uint8_t *)xx_mem_alloc(directory_size);
    if (!directory || !cat_read_at(format->device, format->base_address + 2, directory, directory_size)) {
        if (directory) xx_mem_free(directory);
        return false;
    }
    stream = (cat_stream *)xx_mem_calloc(1U, sizeof(*stream));
    if (!stream) {
        xx_mem_free(directory);
        return false;
    }
    cursor = 2 + (int64_t)directory_size;
    for (index = 0U; index < count; ++index) {
        const uint8_t *entry = directory + (size_t)index * CAT_ENTRY_SIZE;
        cat_member member;
        uint32_t member_size = xx_data_get_u32(entry + 16U, 4, 0, false);
        uint32_t member_offset = xx_data_get_u32(entry + 20U, 4, 0, false);
        if (!cat_plausible_raw_name(entry, CAT_NAME_SIZE)) goto fail;
        /* The contiguity chain is the whole signature; a gap, an overlap or a
         * member that runs past the end all mean this is not a .CAT. */
        if ((int64_t)member_offset != cursor || (int64_t)member_size > size - cursor) goto fail;
        xx_mem_zero(&member, sizeof(member));
        member.name = cat_normalize_name(entry, CAT_NAME_SIZE);
        if (!member.name) goto fail;
        member.header_offset = format->base_address + 2 + (int64_t)index * (int64_t)CAT_ENTRY_SIZE;
        member.header_size = (int64_t)CAT_ENTRY_SIZE;
        member.data_offset = format->base_address + (int64_t)member_offset;
        member.packed_size = (int64_t)member_size;
        member.unpacked_size = member_size;
        member.dos_time = xx_data_get_u32(entry + 12U, 4, 0, false);
        if (!cat_add_member(stream, &member)) {
            xx_str_free(member.name);
            goto fail;
        }
        cursor += (int64_t)member_size;
    }
    if (cursor != size) goto fail;
    xx_mem_free(directory);
    stream->archive_size = size;
    *result = stream;
    return true;
fail:
    if (directory) xx_mem_free(directory);
    cat_stream_free(stream);
    return false;
}

static bool cat_set_record(xx_archive_record *record, const cat_member *member)
{
    xx_archive_record_cleanup(record);
    xx_archive_record_init(record);
    record->header_offset = member->header_offset;
    record->header_size = member->header_size;
    record->data_offset = member->data_offset;
    record->compressed_size = member->packed_size;
    return xx_archive_record_set_original_name(record, member->name) &&
           xx_archive_record_set_meta_u64(record, XX_META_ID_COMPRESSED_SIZE, (uint64_t)member->packed_size) &&
           xx_archive_record_set_meta_u64(record, XX_META_ID_UNCOMPRESSED_SIZE, member->unpacked_size) &&
           xx_archive_record_set_meta_u64(record, XX_META_ID_COMPRESSION_METHOD, member->method) &&
           xx_archive_record_set_meta_u64(record, XX_META_ID_CRC32, member->crc) && xx_archive_record_set_meta_u64(record, XX_META_ID_TIMESTAMP, member->dos_time) &&
           /* Also the packed DOS words: the listing reads TIMESTAMP as Unix seconds. */
           xx_archive_record_set_meta_u64(record, XX_META_ID_LAST_MOD_DATE, (member->dos_time >> 16) & 0xFFFFU) &&
           xx_archive_record_set_meta_u64(record, XX_META_ID_LAST_MOD_TIME, member->dos_time & 0xFFFFU) &&
           xx_archive_record_set_meta_bool(record, XX_META_ID_IS_FOLDER, member->folder);
}

/* Every .CAT member is stored verbatim. */
static bool cat_decode_member(Abstractformat *format, const cat_member *member, uint8_t **plain, size_t *plain_size)
{
    uint8_t *output;
    size_t output_size;
    if (!format || !member || !plain || !plain_size || member->packed_size < 0 || member->unpacked_size > SIZE_MAX ||
        (uint64_t)member->packed_size != member->unpacked_size)
        return false;
    output_size = (size_t)member->unpacked_size;
    output = (uint8_t *)xx_mem_alloc(output_size != 0U ? output_size : 1U);
    if (!output) return false;
    if (output_size != 0U && !cat_read_at(format->device, member->data_offset, output, output_size)) {
        xx_mem_free(output);
        return false;
    }
    *plain = output;
    *plain_size = output_size;
    return true;
}

void xx_cat_init(xx_cat *archive, xx_io_device *device, int64_t base_address)
XX_ARCHIVE_INIT_BODY(archive, device, base_address, XX_ENDIAN_LITTLE, XX_CAT_FILE_TYPE,
    "application/x-cat-catalogue", "cat", xx_cat, archive->archive_end = -1;)

xx_cat *xx_cat_create(xx_io_device *device, int64_t base_address)
XX_ARCHIVE_CREATE_BODY(xx_cat, archive, xx_cat_init, device, base_address)

void xx_cat_destroy(xx_cat *archive)
{
    if (archive) xx_format_cleanup_extra_parameters(&archive->format);
}

void xx_cat_free(xx_cat *archive)
{
    if (!archive) return;
    xx_cat_destroy(archive);
    xx_mem_free(archive);
}

bool xx_cat_check_is_valid(Abstractformat *format, xx_pd_struct *pd)
{
    cat_stream *stream;
    (void)pd;
    if (!cat_parse(format, &stream)) return false;
    cat_stream_free(stream);
    return true;
}

bool xx_cat_handle_base_info(Abstractformat *format, xx_pd_struct *pd)
{
    cat_stream *stream;
    xx_cat *archive;
    (void)pd;
    if (!format || !cat_parse(format, &stream)) return false;
    archive = (xx_cat *)format;
    archive->number_of_records = stream->count;
    archive->archive_end = format->base_address + stream->archive_size;
    format->number_of_archive_records = stream->count;
    format->format_size = stream->archive_size;
    format->is_valid = true;
    format->base_info_handled = true;
    cat_stream_free(stream);
    return true;
}

int64_t xx_cat_get_format_size(Abstractformat *format, xx_pd_struct *pd)
{
    return format && (format->base_info_handled || xx_cat_handle_base_info(format, pd)) ? format->format_size : -1;
}

uint64_t xx_cat_get_number_of_archive_records(Abstractformat *format, xx_pd_struct *pd)
{
    return format && (format->base_info_handled || xx_cat_handle_base_info(format, pd)) ? ((xx_cat *)format)->number_of_records : 0U;
}

xx_archive_record_state *xx_cat_create_archive_records_reading(Abstractformat *format, const xx_list_s *options, xx_pd_struct *pd)
{
    cat_stream *stream;
    xx_archive_record_state *state;
    (void)pd;
    if (!cat_parse(format, &stream)) return NULL;
    state = (xx_archive_record_state *)xx_mem_alloc(sizeof(*state));
    if (!state) {
        cat_stream_free(stream);
        return NULL;
    }
    xx_archive_record_state_init(state, format);
    state->internal_state = stream;
    state->free_internal = cat_stream_free;
    state->total_records = stream->count;
    if (!xx_format_append_options(&state->options, options) || !cat_set_record(&state->current_record, &stream->items[0])) {
        xx_archive_record_state_free(state);
        return NULL;
    }
    state->has_record = true;
    return state;
}

const xx_archive_record *xx_cat_get_current_archive_record(Abstractformat *format, xx_archive_record_state *state)
{
    return format && state && state->format == format && state->has_record ? &state->current_record : NULL;
}

bool xx_cat_archive_record_move_to_next(Abstractformat *format, xx_archive_record_state *state, xx_pd_struct *pd)
{
    cat_stream *stream;
    (void)pd;
    if (!format || !state || state->format != format || !(stream = (cat_stream *)state->internal_state) || ++stream->index >= stream->count) {
        if (state) state->has_record = false;
        return false;
    }
    ++state->current_index;
    state->has_record = cat_set_record(&state->current_record, &stream->items[stream->index]);
    return state->has_record;
}

bool xx_cat_unpack_current_archive_record(Abstractformat *format, xx_archive_record_state *state, xx_pd_struct *pd)
{
    cat_stream *stream;
    cat_member *member;
    const xx_var *path_option;
    const char *base = NULL;
    char *owned_base = NULL;
    char *path = NULL;
    uint8_t *plain = NULL;
    size_t plain_size = 0U, written = 0U;
    bool result = false;
    bool created = false;
    if (!format || !state || state->format != format || !state->has_record || !(stream = (cat_stream *)state->internal_state) || stream->index >= stream->count ||
        (pd && xx_pd_is_stopped(pd)))
        return false;
    member = &stream->items[stream->index];
    if (!cat_safe_output_name(member->name) || !cat_decode_member(format, member, &plain, &plain_size)) goto done;
    path_option = xx_format_find_option(&state->options, XX_META_ID_OPT_UNPACK_PATH);
    if (!path_option) {
        result = true;
        goto done;
    }
    if (path_option->type == XX_VAR_TYPE_STRING || path_option->type == XX_VAR_TYPE_STRING_VIEW) base = xx_var_get_str(path_option);
    else if (path_option->type == XX_VAR_TYPE_WSTRING || path_option->type == XX_VAR_TYPE_WSTRING_VIEW) {
        owned_base = xx_str_unicode_to_utf8(xx_var_get_wstr(path_option));
        base = owned_base;
    }
    if (!base) goto done;
    path = (base[0] && base[xx_str_len(base) - 1U] != '/' && base[xx_str_len(base) - 1U] != '\\') ? xx_str_concat3(base, "/", member->name)
                                                                                                  : xx_str_concat(base, member->name);
    if (!path) goto done;
    if (member->folder) {
        result = xx_store_create_dirs_a(path, true);
        goto done;
    }
    if (!xx_store_create_dirs_a(path, false)) goto done;
    {
        xx_io_device *destination = xx_io_file_open(path, "wb");
        created = destination != NULL;
        if (!destination) goto done;
        result = true;
        while (written < plain_size) {
            ssize_t amount = xx_io_write(destination, plain + written, plain_size - written);
            if (amount <= 0 || (size_t)amount > plain_size - written) {
                result = false;
                break;
            }
            written += (size_t)amount;
        }
        if (xx_io_close(destination) != 0) result = false;
    }
done:
    if (!result && path && !member->folder && created) xx_rt_remove(path);
    if (plain) xx_mem_free(plain);
    if (path) xx_str_free(path);
    if (owned_base) xx_str_free(owned_base);
    return result;
}

void xx_cat_free_archive_records_reading(Abstractformat *format, xx_archive_record_state *state)
{
    (void)format;
    xx_archive_record_state_free(state);
}
