#include "../../xx_archive_reader_common.h"
#include "../../xx_archive_reader_templates.h"
#include "../../xx_archive_record_helpers.h"
#include "../../xx_archive_name_policy.h"
#include "../../xx_format_io_helpers.h"
/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * TWS archives.
 *
 * The whole directory is a table of 25-byte records. Record 0 is the archive
 * header and records 1..n are the members:
 *
 *   header:  u8 name length | ... | u16 LE == 1 at 0x0d | u16 LE == 0 at 0x0f
 *            u32 LE member count minus one at 0x11 | u32 LE payload total at 0x15
 *   member:  u8 name length | name | u32 LE data offset at 0x11
 *            u32 LE data size at 0x15
 *
 * The count is stored one less than the true number of members, which is easy
 * to get wrong in either direction: reading it as the count loses the last
 * member, and the two fixed fields at 0x0d and 0x0f are what keep a file whose
 * first byte happens to be a plausible length from parsing at all.
 */

#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/formats/archive/tws/xx_tws.h"
#include "../../common/xx_format_options.h"

#include "xxfclib/algo/store/xx_store.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/strings/xx_string.h"

#include <stdio.h>
#include "xxfclib/data/xx_data.h"

#define XX_TWS_COPY_CHUNK (64 * 1024)

typedef struct xx_tws_member_s {
    char *name;
    int64_t header_offset;
    int64_t header_size;
    int64_t data_offset;
    int64_t compressed_size;
    int64_t uncompressed_size;
    uint32_t method;
    uint64_t timestamp;
    bool is_folder;
} xx_tws_member;

typedef struct xx_tws_stream_s {
    xx_tws_member *items;
    size_t count;
    size_t index;
    int64_t archive_size;
} xx_tws_stream;

static void xx_tws_vtable_destroy(Abstractformat *self);

/* ------------------------------------------------------------- helpers -- */

static bool xx_tws_read_at(Abstractformat *self, int64_t offset, uint8_t *buffer, size_t size)
{
    return xx_format_read_exact_abs(self ? self->device : NULL, offset, buffer, size, SIZE_MAX);
}

static bool xx_tws_range_within(int64_t total, int64_t offset, int64_t size)
{
    return offset >= 0 && size >= 0 && offset <= total && size <= total - offset;
}

/* Refuse anything that would escape the extraction directory. */
static bool xx_tws_path_safe(const char *name)
{
    return xx_archive_name_policy_ok(name, XX_NAME_LEGACY_SLASH_PARENT);
}

static void xx_tws_stream_free(void *pointer)
{
    XX_ARCHIVE_STREAM_FREE_BODY(xx_tws_stream)
}

/* Append a member, taking ownership of @p name. */
static bool xx_tws_add(xx_tws_stream *stream, const xx_tws_member *member)
{
    xx_tws_member *grown = (xx_tws_member *)xx_mem_realloc(stream->items, sizeof(*grown) * (stream->count + 1U));

    if (!grown) return false;
    stream->items = grown;
    stream->items[stream->count++] = *member;
    return true;
}

/* Every member is stored verbatim, so extraction is a bounded copy. */
static bool xx_tws_decode(Abstractformat *self, const xx_tws_member *member, uint8_t **out, size_t *out_size, xx_pd_struct *pd)
{
    uint8_t *buffer;

    *out = NULL;
    *out_size = 0U;
    if (member->compressed_size < 0 || (uint64_t)member->compressed_size > (uint64_t)SIZE_MAX) {
        return false;
    }
    buffer = (uint8_t *)xx_mem_alloc(member->compressed_size != 0 ? (size_t)member->compressed_size : 1U);
    if (!buffer) return false;
    if (member->compressed_size != 0 && ((pd && xx_pd_is_stopped(pd)) || !xx_tws_read_at(self, member->data_offset, buffer, (size_t)member->compressed_size))) {
        xx_mem_free(buffer);
        return false;
    }
    *out = buffer;
    *out_size = (size_t)member->compressed_size;
    return true;
}

#define XX_TWS_RECORD_SIZE 25
#define XX_TWS_MAX_MEMBERS 100000
#define XX_TWS_NAME_MAX 12

static xx_tws_stream *xx_tws_parse(Abstractformat *self, xx_pd_struct *pd)
{
    xx_tws_stream *stream;
    uint8_t record[XX_TWS_RECORD_SIZE];
    char name[XX_TWS_NAME_MAX + 1];
    int64_t total;
    int64_t span;
    int32_t count_minus_one;
    int32_t payload_total;
    int32_t count;
    int32_t index;

    if (!self || !self->device || self->base_address < 0) return NULL;
    total = xx_io_total_size(self->device);
    if (total < self->base_address) return NULL;
    span = total - self->base_address;
    if (span < XX_TWS_RECORD_SIZE) return NULL;
    if (!xx_tws_read_at(self, self->base_address, record, sizeof(record))) {
        return NULL;
    }
    if (record[0] < 1U || record[0] > XX_TWS_NAME_MAX) return NULL;
    /* Two fixed fields: without them a file whose first byte happens to be a
     * plausible name length would start parsing. */
    if (xx_data_get_u16(record + 13, 2, 0, false) != 1U || xx_data_get_u16(record + 15, 2, 0, false) != 0U) {
        return NULL;
    }
    count_minus_one = (int32_t)xx_data_get_u32(record + 17, 4, 0, false);
    payload_total = (int32_t)xx_data_get_u32(record + 21, 4, 0, false);
    if (count_minus_one <= 0 || count_minus_one > XX_TWS_MAX_MEMBERS || payload_total <= 0) {
        return NULL;
    }
    /* Stored one less than the true count. */
    count = count_minus_one + 1;
    if (!xx_tws_range_within(span, 0, (int64_t)(count + 1) * XX_TWS_RECORD_SIZE)) {
        return NULL;
    }

    stream = (xx_tws_stream *)xx_mem_alloc(sizeof(*stream));
    if (!stream) return NULL;
    xx_mem_zero(stream, sizeof(*stream));

    for (index = 1; index <= count; ++index) {
        int64_t record_offset = (int64_t)index * XX_TWS_RECORD_SIZE;
        xx_tws_member member;
        int64_t data_offset;
        int64_t data_size;
        size_t name_length;
        size_t i;

        if ((pd && xx_pd_is_stopped(pd)) || !xx_tws_read_at(self, self->base_address + record_offset, record, sizeof(record))) {
            goto fail;
        }
        name_length = record[0];
        if (name_length < 1U || name_length > XX_TWS_NAME_MAX) goto fail;
        data_offset = (int64_t)(int32_t)xx_data_get_u32(record + 17, 4, 0, false);
        data_size = (int64_t)(int32_t)xx_data_get_u32(record + 21, 4, 0, false);
        if (data_offset < 0 || data_size < 0 || !xx_tws_range_within(span, data_offset, data_size)) {
            goto fail;
        }
        for (i = 0U; i < name_length; ++i) {
            if (record[1 + i] < 0x20U || record[1 + i] > 0x7EU) goto fail;
            name[i] = (char)record[1 + i];
        }
        name[name_length] = '\0';

        xx_mem_zero(&member, sizeof(member));
        member.name = xx_str_dup(name);
        if (!member.name) goto fail;
        member.header_offset = self->base_address + record_offset;
        member.header_size = XX_TWS_RECORD_SIZE;
        member.data_offset = self->base_address + data_offset;
        member.compressed_size = data_size;
        member.uncompressed_size = data_size;
        member.timestamp = (uint64_t)xx_data_get_u16(record + 13, 2, 0, false) | ((uint64_t)xx_data_get_u16(record + 15, 2, 0, false) << 16);
        if (!xx_tws_add(stream, &member)) {
            xx_str_free(member.name);
            goto fail;
        }
    }
    if (stream->count == 0U) goto fail;
    stream->archive_size = span;
    return stream;

fail:
    xx_tws_stream_free(stream);
    return NULL;
}

/* ---------------------------------------------------------- lifecycle --- */

void xx_tws_init(xx_tws *archive, xx_io_device *device, int64_t base_address)
XX_ARCHIVE_INIT_BODY(archive, device, base_address, XX_ENDIAN_LITTLE, XX_FILE_TYPE_TWS,
    "application/x-tws", "tws", xx_tws, archive->format.destroy = xx_tws_vtable_destroy;)

xx_tws *xx_tws_create(xx_io_device *device, int64_t base_address)
{
    xx_tws *archive = (xx_tws *)xx_mem_alloc(sizeof(*archive));

    if (!archive) return NULL;
    xx_tws_init(archive, device, base_address);
    return archive;
}

void xx_tws_destroy(xx_tws *archive)
XX_ARCHIVE_DESTROY_BODY(archive)

void xx_tws_free(xx_tws *archive)
XX_ARCHIVE_FREE_BODY(archive, xx_tws_destroy)

static void xx_tws_vtable_destroy(Abstractformat *self)
{
    xx_tws_destroy((xx_tws *)self);
}

/* -------------------------------------------------------------- format -- */

bool xx_tws_check_is_valid(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_VALID_BODY(xx_tws_stream, xx_tws_parse, xx_tws_stream_free)
}

bool xx_tws_handle_base_info(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_HANDLE_BASE_BODY(xx_tws, xx_tws_stream, xx_tws_parse, xx_tws_stream_free)
}

int64_t xx_tws_get_format_size(Abstractformat *self, xx_pd_struct *pd)
{
    return xx_archive_size_cached(self, pd, 0, true);
}

uint64_t xx_tws_get_number_of_archive_records(Abstractformat *self, xx_pd_struct *pd)
{
    if (!self || (!self->base_info_handled && !xx_format_handle_base_info(self, pd))) {
        return 0U;
    }
    return self->is_valid ? ((xx_tws *)self)->number_of_records : 0U;
}

/* ------------------------------------------------------------- records -- */

static bool xx_tws_set_record(xx_archive_record *record, const xx_tws_member *member)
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

xx_archive_record_state *xx_tws_create_archive_records_reading(Abstractformat *self, const xx_list_s *options, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_CREATE_BODY(xx_tws_stream, xx_tws_parse, xx_tws_stream_free, xx_tws_set_record)
}

const xx_archive_record *xx_tws_get_current_archive_record(Abstractformat *self, xx_archive_record_state *state)
{
    return self && state && state->format == self && state->has_record ? &state->current_record : NULL;
}

bool xx_tws_archive_record_move_to_next(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    XX_ARCHIVE_RECORDS_NEXT_BODY(xx_tws_stream, xx_tws_set_record)
}

bool xx_tws_unpack_current_archive_record(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    xx_tws_stream *stream;
    const xx_tws_member *member;
    const xx_var *path_option;
    const char *base_path = NULL;
    const char *output_name;
    char comment_name[64];
    char *converted_path = NULL;
    char *target_path = NULL;
    uint8_t *plain = NULL;
    size_t plain_size = 0U;
    bool result = false;
    bool created = false;

    if (!self || !state || state->format != self || !state->has_record || (pd && xx_pd_is_stopped(pd))) {
        return false;
    }
    stream = (xx_tws_stream *)state->internal_state;
    if (!stream || stream->index >= stream->count) return false;
    member = &stream->items[stream->index];
    if (!xx_tws_path_safe(member->name)) return false;
    output_name = member->name;
    if (xx_rt_strcmp(member->name, "**COMMENT**") == 0) {
        size_t attempt, i;
        /* The comment is a metadata member with a DOS-invalid name. Choose
         * a distinct output leaf even when an ordinary file uses our name. */
        for (attempt = 0; attempt <= stream->count; ++attempt) {
            bool collision = false;
            xx_rt_snprintf(comment_name, sizeof(comment_name), "archive-comment-%u.txt", (unsigned)attempt);
            for (i = 0; i < stream->count; ++i) {
                const char *a = stream->items[i].name, *b = comment_name;
                bool equal = true;
                while (*a && *b) {
                    unsigned char ca = (unsigned char)*a++, cb = (unsigned char)*b++;
                    if (ca >= 'A' && ca <= 'Z') ca += 'a' - 'A';
                    if (cb >= 'A' && cb <= 'Z') cb += 'a' - 'A';
                    if (ca != cb) {
                        equal = false;
                        break;
                    }
                }
                if (equal && !*a && !*b) {
                    collision = true;
                    break;
                }
            }
            if (!collision) break;
        }
        if (attempt > stream->count) return false;
        output_name = comment_name;
    }

    path_option = xx_format_find_option(&state->options, XX_META_ID_OPT_UNPACK_PATH);
    if (!path_option) {
        /* No destination: decode and discard, which verifies the member
         * without writing anything. */
        if (member->is_folder) return true;
        result = xx_tws_decode(self, member, &plain, &plain_size, pd);
        xx_mem_free(plain);
        return result;
    }
    if (path_option->type == XX_VAR_TYPE_STRING || path_option->type == XX_VAR_TYPE_STRING_VIEW) {
        base_path = xx_var_get_str(path_option);
    } else if (path_option->type == XX_VAR_TYPE_WSTRING || path_option->type == XX_VAR_TYPE_WSTRING_VIEW) {
        converted_path = xx_str_unicode_to_utf8(xx_var_get_wstr(path_option));
        base_path = converted_path;
    }
    if (!base_path) {
        xx_str_free(converted_path);
        return false;
    }
    if (base_path[0] != '\0' && base_path[xx_str_len(base_path) - 1U] != '/' && base_path[xx_str_len(base_path) - 1U] != '\\') {
        target_path = xx_str_concat3(base_path, "/", output_name);
    } else {
        target_path = xx_str_concat(base_path, output_name);
    }
    xx_str_free(converted_path);
    if (!target_path) return false;

    if (member->is_folder) {
        result = xx_store_create_dirs_a(target_path, true);
        xx_str_free(target_path);
        return result;
    }
    if (!xx_store_create_dirs_a(target_path, false) || !xx_tws_decode(self, member, &plain, &plain_size, pd)) {
        xx_str_free(target_path);
        return false;
    }
    {
        xx_io_device *output = xx_io_file_open(target_path, "wb");
        created = output != NULL;
        size_t completed = 0U;

        result = output != NULL;
        while (result && completed < plain_size) {
            ssize_t sent = xx_io_write(output, plain + completed, plain_size - completed);
            if (sent <= 0 || (size_t)sent > plain_size - completed) {
                result = false;
                break;
            }
            completed += (size_t)sent;
        }
        if (output && xx_io_close(output) != 0) result = false;
    }
    xx_mem_free(plain);
    if (!result && created) xx_rt_remove(target_path);
    xx_str_free(target_path);
    return result;
}

void xx_tws_free_archive_records_reading(Abstractformat *self, xx_archive_record_state *state)
{
    (void)self;
    xx_archive_record_state_free(state);
}
