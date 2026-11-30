/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * Private legacy unpack workflows. Preserve the callers' historical policies.
 */
#ifndef XX_ARCHIVE_UNPACK_HELPERS_H
#define XX_ARCHIVE_UNPACK_HELPERS_H

#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/formats/xx_format.h"
#include "xxfclib/algo/store/xx_store.h"
#include "xxfclib/io/xx_io.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/strings/xx_string.h"
#include "common/xx_format_options.h"

/* B14 BEGIN E16 */
/* No path: span validation only, without reading or decoding. */
static inline bool xx_archive_unpack_stored_legacy(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    const xx_archive_record *record;
    const xx_var *option;
    const char *name;
    const char *base = NULL;
    char *owned_base = NULL;
    char *destination = NULL;
    bool result = false;
    if (!self || !self->device || !state || state->format != self || !state->has_record || (pd && xx_pd_is_stopped(pd))) {
        return false;
    }
    record = &state->current_record;
    name = xx_archive_record_get_original_name(record);
    if (!name || !name[0]) return false;
    option = xx_format_find_option(&state->options, XX_META_ID_OPT_UNPACK_PATH);
    if (!option) {
        int64_t total = xx_io_total_size(self->device);
        return record->data_offset >= 0 && record->compressed_size >= 0 && record->data_offset <= total && record->compressed_size <= total - record->data_offset;
    }
    if (option->type == XX_VAR_TYPE_STRING || option->type == XX_VAR_TYPE_STRING_VIEW) {
        base = xx_var_get_str(option);
    } else if (option->type == XX_VAR_TYPE_WSTRING || option->type == XX_VAR_TYPE_WSTRING_VIEW) {
        owned_base = xx_str_unicode_to_utf8(xx_var_get_wstr(option));
        base = owned_base;
    }
    if (!base) goto cleanup;
    if (base[0] && base[xx_str_len(base) - 1U] != '/' && base[xx_str_len(base) - 1U] != '\\') {
        destination = xx_str_concat3(base, "/", name);
    } else {
        destination = xx_str_concat(base, name);
    }
    if (!destination) goto cleanup;
    if (!xx_store_create_dirs_a(destination, false)) goto cleanup;
    result = xx_store_unpack_device_to_file(self->device, record->data_offset, record->compressed_size, destination, pd);
cleanup:
    if (owned_base) xx_str_free(owned_base);
    if (destination) xx_str_free(destination);
    return result;
}
/* B14 END E16 */

/* B14 BEGIN S1 */
typedef struct xx_archive_decoded_member {
    const char *name;       /* borrowed */
    const void *member;     /* borrowed; concrete type known to the bridge */
    bool is_folder;
} xx_archive_decoded_member;

typedef struct xx_archive_decoded_ops {
    bool (*current)(xx_archive_record_state *, xx_archive_decoded_member *);
    bool (*name_ok)(const char *);
    bool (*decode)(Abstractformat *, const void *, uint8_t **, size_t *, xx_pd_struct *);
} xx_archive_decoded_ops;

/* No path: decode/discard. Direct wb output, original write loop, close and
 * removal behavior; intentionally no extra cancellation/overwrite policy.
 * The destination decode-failure branch deliberately retains legacy cleanup. */
static inline bool xx_archive_unpack_decoded_legacy(Abstractformat *self, xx_archive_record_state *state,
                                                    const xx_archive_decoded_ops *ops, xx_pd_struct *pd)
{
    xx_archive_decoded_member member;
    const xx_var *path_option;
    const char *base_path = NULL;
    char *converted_path = NULL;
    char *target_path = NULL;
    uint8_t *plain = NULL;
    size_t plain_size = 0U;
    bool result = false;
    bool created = false;

    if (!self || !state || state->format != self || !state->has_record || (pd && xx_pd_is_stopped(pd))) {
        return false;
    }
    if (!ops->current(state, &member)) return false;
    if (!ops->name_ok(member.name)) return false;

    path_option = xx_format_find_option(&state->options, XX_META_ID_OPT_UNPACK_PATH);
    if (!path_option) {
        /* No destination: decode and discard, which verifies the member
         * without writing anything. */
        if (member.is_folder) return true;
        result = ops->decode(self, member.member, &plain, &plain_size, pd);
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
        target_path = xx_str_concat3(base_path, "/", member.name);
    } else {
        target_path = xx_str_concat(base_path, member.name);
    }
    xx_str_free(converted_path);
    if (!target_path) return false;

    if (member.is_folder) {
        result = xx_store_create_dirs_a(target_path, true);
        xx_str_free(target_path);
        return result;
    }
    if (!xx_store_create_dirs_a(target_path, false) || !ops->decode(self, member.member, &plain, &plain_size, pd)) {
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

/* Concrete casts belong in typed bridges, never in function-pointer casts. */
#define XX_ARCHIVE_DEFINE_DECODED_UNPACK_ADAPTERS(tag, Stream, Member, decode_fn, name_ok_fn) \
    static bool tag##_current(xx_archive_record_state *state, xx_archive_decoded_member *out) \
    { \
        Stream *stream = (Stream *)state->internal_state; \
        const Member *member; \
        if (!stream || stream->index >= stream->count) return false; \
        member = &stream->items[stream->index]; \
        out->name = member->name; \
        out->member = member; \
        out->is_folder = member->is_folder; \
        return true; \
    } \
    static bool tag##_decode(Abstractformat *self, const void *member, uint8_t **plain, size_t *plain_size, xx_pd_struct *pd) \
    { \
        return decode_fn(self, (const Member *)member, plain, plain_size, pd); \
    } \
    static const xx_archive_decoded_ops tag##_ops = { tag##_current, name_ok_fn, tag##_decode };
/* B14 END S1 */

/* B14: cluster sections end. */
#endif /* XX_ARCHIVE_UNPACK_HELPERS_H */
