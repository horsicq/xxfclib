#include "../../xx_archive_reader_common.h"
#include "../../xx_extract_names.h"
/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

#include "../../xx_archive_reader_templates.h"
#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/formats/filesystem/iso9660/xx_iso9660.h"
#include "../../common/xx_format_options.h"
#include "xx_iso_zisofs_native.h"

#include "xxfclib/algo/store/xx_store.h"
#include "xxfclib/codepages/xx_codepage.h"
#include "xxfclib/io/xx_io.h"
#include "../../../io/xx_io_policy.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/sort/xx_sort.h"
#include "xxfclib/strings/xx_string.h"
#include "../../xx_archive_output_name.h"

#include <limits.h>
#include <stdio.h>
#include <string.h>
#include "xxfclib/data/xx_data.h"

#define XX_ISO9660_SECTOR_SIZE 2048U
#define XX_ISO9660_PVD_SECTOR 16U
#define XX_ISO9660_MAX_DESCRIPTORS 64U
#define XX_ISO9660_MAX_ENTRIES 100000U
#define XX_ISO9660_MAX_DEPTH 64U
#define XX_ISO9660_MAX_NAME_SIZE 4096U
/* ':' names a drive or a file's stream on Windows; elsewhere it is an
 * ordinary character of a member name ("9:00-notes.txt", "a:b"). */
#include "../../xx_format_arithmetic.h"
#ifdef _WIN32
#define XX_ISO9660_COLON_RESERVED true
#else
#define XX_ISO9660_COLON_RESERVED false
#endif

char *xx_iso9660_get_identifier(xx_iso9660 *iso, int64_t field_offset, size_t field_size, xx_pd_struct *pd)
{
    uint8_t *raw = NULL;
    char *text = NULL;
    int64_t total, span, saved, position;
    size_t first = 0, end = 0, i, out = 0;
    if (!iso || !iso->format.device || field_offset < 0 || field_offset > XX_ISO9660_SECTOR_SIZE || field_size > XX_ISO9660_SECTOR_SIZE - (size_t)field_offset ||
        xx_pd_is_stopped(pd))
        return NULL;
    saved = xx_io_tell(iso->format.device);
    total = xx_io_total_size(iso->format.device);
    if (iso->format.base_address < 0 || total < iso->format.base_address) goto empty;
    span = total - iso->format.base_address;
    if (span < 32768 || field_offset > span - 32768 || (uint64_t)field_size > (uint64_t)(span - 32768 - field_offset)) goto empty;
    if (!field_size) goto empty;
    raw = (uint8_t *)xx_mem_alloc(field_size);
    if (!raw) goto done;
    position = iso->format.base_address + 32768 + field_offset;
    if (xx_io_seek64(iso->format.device, position, SEEK_SET) != 0) goto done;
    while (end < field_size) {
        ssize_t got;
        if (xx_pd_is_stopped(pd)) goto done;
        got = xx_io_read(iso->format.device, raw + end, field_size - end);
        if (got <= 0 || (size_t)got > field_size - end) goto done;
        end += (size_t)got;
    }
    for (end = 0; end < field_size && raw[end]; ++end) {
    }
    /* QChar's Latin-1 whitespace includes NEL and non-breaking space. */
    while (first < end && ((raw[first] >= 9 && raw[first] <= 13) || raw[first] == 32 || raw[first] == 0x85 || raw[first] == 0xA0)) ++first;
    while (end > first && ((raw[end - 1] >= 9 && raw[end - 1] <= 13) || raw[end - 1] == 32 || raw[end - 1] == 0x85 || raw[end - 1] == 0xA0)) --end;
    text = xx_str_create_len((end - first) * 2);
    if (!text) goto done;
    for (i = first; i < end; ++i) {
        if (raw[i] < 0x80) text[out++] = (char)raw[i];
        else {
            text[out++] = (char)(0xC0 | (raw[i] >> 6));
            text[out++] = (char)(0x80 | (raw[i] & 0x3F));
        }
    }
    text[out] = 0;
    goto done;
empty:
    text = xx_str_create("");
done:
    xx_mem_free(raw);
    if (saved >= 0) (void)xx_io_seek64(iso->format.device, saved, SEEK_SET);
    return text;
}

typedef struct xx_iso9660_entry_s {
    char *name;
    char *output_name;
    char *output_key;
    int64_t header_offset;
    int64_t data_offset;
    uint64_t data_size;
    uint8_t flags;
    bool is_zisofs;
    xx_iso_zisofs_info zisofs;
} xx_iso9660_entry;

typedef struct xx_iso9660_visited_s {
    uint32_t extent;
    uint32_t size;
} xx_iso9660_visited;

typedef struct xx_iso9660_private_s {
    xx_iso9660_entry *entries;
    size_t count;
    size_t capacity;
    xx_iso9660_visited *visited;
    size_t visited_count;
    size_t visited_capacity;
    int64_t pvd_offset;
    int64_t volume_end;
    uint32_t block_size;
    uint32_t volume_space_size;
    size_t *output_slots;
    size_t output_capacity;
    bool cut; /* the file ends inside the volume */
    bool joliet;      /* the tree of the Joliet descriptor is read */
    bool short_names; /* a member has no usable Rock Ridge name */
    bool has_zisofs;
    uint8_t *block; /* the directory block at block_offset */
    int64_t block_offset;
    size_t block_bytes;
} xx_iso9660_private;

typedef struct xx_iso9660_archive_stream_s {
    xx_iso9660_private parsed;
    size_t index;
} xx_iso9660_archive_stream;

static void xx_iso9660_vtable_destroy(Abstractformat *self);

static bool xx_iso9660_read_at(xx_io_device *device, int64_t offset, void *data, size_t size)
{
    uint8_t *out = (uint8_t *)data;
    size_t done = 0U;
    if (!device || (!data && size != 0U) || offset < 0 || xx_io_seek64(device, offset, SEEK_SET) != 0) {
        return false;
    }
    while (done < size) {
        ssize_t got = xx_io_read(device, out + done, size - done);
        if (got <= 0 || (size_t)got > size - done) return false;
        done += (size_t)got;
    }
    return true;
}

static bool xx_iso9660_add(int64_t left, uint64_t right, int64_t *result)
{
    return xx_format_add_nonnegative(left, right, result);
}

static bool xx_iso9660_extent_offset(Abstractformat *self, uint32_t extent, uint32_t block_size, int64_t *offset)
{
    uint64_t relative;
    if (!self || !offset || block_size == 0U || extent > UINT64_MAX / block_size) {
        return false;
    }
    relative = (uint64_t)extent * block_size;
    return xx_iso9660_add(self->base_address, relative, offset);
}

static void xx_iso9660_private_cleanup(xx_iso9660_private *parsed)
{
    size_t index;
    if (!parsed) return;
    for (index = 0U; index < parsed->count; ++index) {
        if (parsed->entries[index].name) xx_str_free(parsed->entries[index].name);
        xx_str_free(parsed->entries[index].output_name);
        xx_str_free(parsed->entries[index].output_key);
    }
    if (parsed->entries) xx_mem_free(parsed->entries);
    if (parsed->visited) xx_mem_free(parsed->visited);
    xx_mem_free(parsed->output_slots);
    xx_mem_free(parsed->block);
    xx_mem_zero(parsed, sizeof(*parsed));
    parsed->pvd_offset = -1;
    parsed->volume_end = -1;
}

static size_t xx_iso9660_output_hash(const char *key)
{
    uint64_t value = UINT64_C(14695981039346656037);
    while (*key) {
        value ^= (unsigned char)*key++;
        value *= UINT64_C(1099511628211);
    }
    return (size_t)value;
}

/* The directory block at `offset`, of which `size` bytes are read: records are
 * short, and one read for each of them would dominate the listing. */
static const uint8_t *xx_iso9660_directory_block(xx_io_device *device, xx_iso9660_private *parsed, int64_t offset, size_t size)
{
    if (!parsed->block) {
        parsed->block = (uint8_t *)xx_mem_alloc(parsed->block_size);
        if (!parsed->block) return NULL;
    } else if (parsed->block_offset == offset && size <= parsed->block_bytes) {
        return parsed->block;
    }
    parsed->block_offset = -1;
    if (size > parsed->block_size || !xx_iso9660_read_at(device, offset, parsed->block, size)) return NULL;
    parsed->block_offset = offset;
    parsed->block_bytes = size;
    return parsed->block;
}

static char *xx_iso9660_output_key(const char *name)
{
#ifdef _WIN32
    wchar_t *wide = xx_str_utf8_to_unicode(name), *upper;
    char *key;
    int n;
    if (!wide) return NULL;
    n = LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_UPPERCASE, wide, -1, NULL, 0, NULL, NULL, 0);
    if (n <= 0) {
        xx_str_wfree(wide);
        return NULL;
    }
    upper = (wchar_t *)xx_mem_alloc((size_t)n * sizeof(*upper));
    if (!upper) {
        xx_str_wfree(wide);
        return NULL;
    }
    if (LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_UPPERCASE, wide, -1, upper, n, NULL, NULL, 0) != n) {
        xx_str_wfree(wide);
        xx_mem_free(upper);
        return NULL;
    }
    key = xx_str_unicode_to_utf8(upper);
    xx_str_wfree(wide);
    xx_mem_free(upper);
    return key;
#else
    return xx_str_dup(name);
#endif
}

/* The member whose output path has this key, or NULL; *slot is its place in the
 * table, or the free one where it belongs. */
static const xx_iso9660_entry *xx_iso9660_output_find(const xx_iso9660_private *parsed, const char *key, size_t *slot)
{
    if (!parsed->output_capacity) {
        *slot = 0U;
        return NULL;
    }
    for (*slot = xx_iso9660_output_hash(key) & (parsed->output_capacity - 1U); parsed->output_slots[*slot]; *slot = (*slot + 1U) & (parsed->output_capacity - 1U)) {
        const xx_iso9660_entry *entry = &parsed->entries[parsed->output_slots[*slot] - 1U];
        if (!xx_rt_strcmp(entry->output_key, key)) return entry;
    }
    return NULL;
}

/* One namespace for files and directories. Mapped directory prefixes flow
 * into their children. The open-addressed table avoids quadratic scans of
 * large ISO trees; stored names remain unchanged in archive records. */
static bool xx_iso9660_output_unique(xx_iso9660_private *parsed, xx_iso9660_entry *entry)
{
    size_t slot, attempt;
    char *key;
    if ((parsed->count + 1U) * 2U > parsed->output_capacity) {
        size_t capacity = parsed->output_capacity ? parsed->output_capacity * 2U : 64U;
        size_t *slots = (size_t *)xx_mem_calloc(capacity, sizeof(*slots));
        if (!slots) return false;
        for (size_t i = 0; i < parsed->count; ++i) {
            slot = xx_iso9660_output_hash(parsed->entries[i].output_key) & (capacity - 1U);
            while (slots[slot]) slot = (slot + 1U) & (capacity - 1U);
            slots[slot] = i + 1U;
        }
        xx_mem_free(parsed->output_slots);
        parsed->output_slots = slots;
        parsed->output_capacity = capacity;
    }
    for (attempt = 0U;; ++attempt) {
        char *name = entry->output_name;
        if (attempt != 0U) {
            name = xx_str_dup(entry->output_name);
            if (!name || !xx_archive_output_suffix(&name, parsed->count + (attempt - 1U) * XX_ISO9660_MAX_ENTRIES)) {
                xx_str_free(name);
                return false;
            }
        }
        key = xx_iso9660_output_key(name);
        if (key && !xx_iso9660_output_find(parsed, key, &slot)) {
            if (attempt != 0U) {
                xx_str_free(entry->output_name);
                entry->output_name = name;
            }
            break;
        }
        if (attempt != 0U) xx_str_free(name);
        if (!key) return false;
        xx_str_free(key);
    }
    entry->output_key = key;
    parsed->output_slots[slot] = parsed->count + 1U;
    return true;
}

static bool xx_iso9660_append_entry(xx_iso9660_private *parsed, xx_iso9660_entry *entry)
{
    xx_iso9660_entry *grown;
    size_t capacity;
    if (!parsed || !entry || !entry->name || parsed->count >= XX_ISO9660_MAX_ENTRIES) {
        return false;
    }
    if (parsed->count == parsed->capacity) {
        capacity = parsed->capacity ? parsed->capacity * 2U : 32U;
        if (capacity < parsed->count || capacity > SIZE_MAX / sizeof(*parsed->entries)) return false;
        grown = (xx_iso9660_entry *)xx_mem_realloc(parsed->entries, capacity * sizeof(*parsed->entries));
        if (!grown) return false;
        parsed->entries = grown;
        parsed->capacity = capacity;
    }
    parsed->entries[parsed->count++] = *entry;
    xx_mem_zero(entry, sizeof(*entry));
    return true;
}

static bool xx_iso9660_seen_directory(xx_iso9660_private *parsed, uint32_t extent, uint32_t size)
{
    xx_iso9660_visited *grown;
    size_t index;
    size_t capacity;
    if (!parsed) return true;
    for (index = 0U; index < parsed->visited_count; ++index) {
        if (parsed->visited[index].extent == extent && parsed->visited[index].size == size) return true;
    }
    if (parsed->visited_count == parsed->visited_capacity) {
        capacity = parsed->visited_capacity ? parsed->visited_capacity * 2U : 16U;
        if (capacity < parsed->visited_count || capacity > SIZE_MAX / sizeof(*parsed->visited)) return true;
        grown = (xx_iso9660_visited *)xx_mem_realloc(parsed->visited, capacity * sizeof(*parsed->visited));
        if (!grown) return true;
        parsed->visited = grown;
        parsed->visited_capacity = capacity;
    }
    parsed->visited[parsed->visited_count].extent = extent;
    parsed->visited[parsed->visited_count].size = size;
    ++parsed->visited_count;
    return false;
}

static bool xx_iso9660_safe_name(const char *name)
{
    const char *component;
    const char *cursor;
    if (!name || !name[0] || name[0] == '/' || name[0] == '\\') return false;
    component = name;
    for (cursor = name;; ++cursor) {
        unsigned char ch = (unsigned char)*cursor;
        if ((ch == ':' && XX_ISO9660_COLON_RESERVED) || ch == '<' || ch == '>' || ch == '"' || ch == '|' || ch == '?' || ch == '*' || (ch != 0U && ch < 32U))
            return false;
        if (ch == '/' || ch == '\\' || ch == 0U) {
            size_t length = (size_t)(cursor - component);
            if (length == 0U || (length == 1U && component[0] == '.') || (length == 2U && component[0] == '.' && component[1] == '.') || component[length - 1U] == ' ' ||
                component[length - 1U] == '.') {
                return false;
            }
            if (ch == 0U) return true;
            component = cursor + 1;
        }
    }
}

static char *xx_iso9660_name_from_identifier(const uint8_t *identifier, size_t size, bool strip_version)
{
    char *name;
    size_t length = size;
    size_t index;
    if (!identifier || size == 0U || size > 255U || identifier[0] == 0U || identifier[0] == 1U) return NULL;
    for (index = 0U; index < size; ++index) {
        if (strip_version && identifier[index] == ';') {
            length = index;
            break;
        }
        if (identifier[index] == 0U || (identifier[index] < 32U && !xx_extract_maps_names()) || identifier[index] == '/' || identifier[index] == '\\') return NULL;
    }
    /* ECMA-119 writes the '.' between name and extension even when the
     * extension is empty: "README.;1" is the file README. */
    if (strip_version && length > 1U && identifier[length - 1U] == '.') --length;
    if (length == 0U) return NULL;
    name = (char *)xx_mem_alloc(length + 1U);
    if (!name) return NULL;
    for (index = 0U; index < length; ++index) {
        uint8_t c = identifier[index];
        /* Keep a valid ISO entry listable on Windows when its recorded name
         * contains a character that cannot be used in a local path. */
        name[index] = c < 32U || (c == ':' && XX_ISO9660_COLON_RESERVED) || c == '<' || c == '>' || c == '"' || c == '|' || c == '?' || c == '*' ? '_' : (char)c;
    }
    name[length] = '\0';
    if (!xx_iso9660_safe_name(name)) {
        xx_str_free(name);
        return NULL;
    }
    return name;
}

/* Rock Ridge NM carries the original name when the ISO identifier was
 * shortened. Read only complete SUSP entries; an absent or malformed NM
 * simply falls back to the ISO identifier. A long name does not fit in the
 * directory record, so writers continue it in a CE continuation area (SUSP
 * 5.1), which is followed for a bounded number of areas, each within one
 * logical block. */
#define XX_ISO9660_MAX_CONTINUATIONS 8U

static char *xx_iso9660_name_from_rock_ridge(Abstractformat *self, uint32_t block_size, const uint8_t *record, size_t record_size, size_t identifier_size)
{
    uint8_t name[XX_ISO9660_MAX_NAME_SIZE];
    uint8_t area[XX_ISO9660_SECTOR_SIZE];
    const uint8_t *entries = record;
    size_t entries_size = record_size;
    size_t offset = 33U + identifier_size + (identifier_size % 2U == 0U);
    size_t length = 0U;
    unsigned continuations = 0U;
    bool found = false;
    bool continued = false;
    if (!record || offset > record_size) return NULL;
    for (;;) {
        bool has_next = false;
        uint32_t next_extent = 0U;
        uint32_t next_offset = 0U;
        uint32_t next_size = 0U;
        int64_t position;
        while (offset + 4U <= entries_size) {
            size_t entry_size = entries[offset + 2U];
            if (entry_size < 4U || entry_size > entries_size - offset) break;
            if (entries[offset] == 'S' && entries[offset + 1U] == 'T') break;
            if (entries[offset] == 'N' && entries[offset + 1U] == 'M' && entries[offset + 3U] == 1U && entry_size >= 5U) {
                uint8_t flags = entries[offset + 4U];
                size_t piece = entry_size - 5U;
                if ((flags & 0x0eU) != 0U || piece == 0U || piece > sizeof(name) - length) return NULL;
                xx_mem_copy(name + length, entries + offset + 5U, piece);
                length += piece;
                found = true;
                continued = (flags & 1U) != 0U;
            } else if (entries[offset] == 'C' && entries[offset + 1U] == 'E' && entries[offset + 3U] == 1U && entry_size >= 28U) {
                next_extent = xx_data_get_u32(entries + offset + 4U, 4, 0, false);
                next_offset = xx_data_get_u32(entries + offset + 12U, 4, 0, false);
                next_size = xx_data_get_u32(entries + offset + 20U, 4, 0, false);
                has_next = true;
            }
            offset += entry_size;
        }
        if (!has_next || (found && !continued)) break;
        if (++continuations > XX_ISO9660_MAX_CONTINUATIONS || !self || block_size == 0U || block_size > sizeof(area) || next_size < 4U || next_offset >= block_size ||
            next_size > block_size - next_offset || !xx_iso9660_extent_offset(self, next_extent, block_size, &position) ||
            !xx_iso9660_add(position, next_offset, &position) || !xx_iso9660_read_at(self->device, position, area, next_size)) {
            return NULL;
        }
        entries = area;
        entries_size = next_size;
        offset = 0U;
    }
    return found && !continued ? xx_iso9660_name_from_identifier(name, length, false) : NULL;
}

static bool xx_iso9660_is_utf8(const char *text)
{
    const xx_codepage *utf8 = xx_codepage_by_number(65001);
    size_t size = xx_str_len(text), at = 0U, used;
    uint32_t scalar;
    if (!utf8) return false;
    for (; at < size; at += used) {
        if (xx_codepage_decode(utf8, (const unsigned char *)text + at, size - at, &used, &scalar) != XX_CODEPAGE_OK || !used) return false;
    }
    return true;
}

/* Joliet is a second tree of the same files whose names are UCS-2BE. Its
 * descriptor names the level (1 to 3) in an escape sequence; 0 is returned
 * for any other descriptor. */
static unsigned xx_iso9660_joliet_level(const uint8_t *descriptor)
{
    if (descriptor[0] != 2U || (descriptor[7] & 1U) != 0U || descriptor[88] != '%' || descriptor[89] != '/') return 0U;
    return descriptor[90] == '@' ? 1U : descriptor[90] == 'C' ? 2U : descriptor[90] == 'E' ? 3U : 0U;
}

/* A Joliet identifier as UTF-8. Characters that a member name cannot hold
 * become '_'; a version (";1") and the dots and spaces that Windows drops at
 * the end of a name are cut. NULL: not UCS-2, or no memory. */
static char *xx_iso9660_name_from_joliet(const uint8_t *identifier, size_t size)
{
    const xx_codepage *utf16 = xx_codepage_by_number(1201), *utf8 = xx_codepage_by_number(65001);
    size_t capacity = size / 2U * 3U + 2U;
    size_t at = 0U, length = 0U, end, used, written;
    char *name;
    if (!identifier || size < 2U || size % 2U != 0U || (identifier[0] == 0U && identifier[1] == 0U) || !utf16 || !utf8) return NULL;
    name = (char *)xx_mem_alloc(capacity);
    if (!name) return NULL;
    while (at < size && (identifier[at] != 0U || identifier[at + 1U] != 0U)) {
        uint32_t scalar;
        if (xx_codepage_decode(utf16, identifier + at, size - at, &used, &scalar) != XX_CODEPAGE_OK || used < 2U) {
            scalar = 0xFFFDU; /* half of a surrogate pair */
            used = 2U;
        }
        if (scalar < 32U || scalar == '/' || scalar == '\\' || scalar == ':' || scalar == '<' || scalar == '>' || scalar == '"' || scalar == '|' || scalar == '?' ||
            scalar == '*')
            scalar = '_';
        if (xx_codepage_encode(utf8, scalar, (unsigned char *)name + length, capacity - 1U - length, &written) != XX_CODEPAGE_OK) {
            xx_mem_free(name);
            return NULL;
        }
        length += written;
        at += used;
    }
    end = length;
    while (end > 0U && name[end - 1U] >= '0' && name[end - 1U] <= '9') --end;
    if (end > 0U && end < length && name[end - 1U] == ';') length = end - 1U;
    while (length > 0U && (name[length - 1U] == '.' || name[length - 1U] == ' ')) --length;
    if (length == 0U) name[length++] = '_';
    name[length] = '\0';
    return name;
}

static char *xx_iso9660_join_name(const char *prefix, const char *name)
{
    size_t prefix_size = prefix ? xx_str_len(prefix) : 0U;
    size_t name_size = name ? xx_str_len(name) : 0U;
    char *combined;
    if (!name || name_size == 0U || prefix_size >= XX_ISO9660_MAX_NAME_SIZE || name_size > XX_ISO9660_MAX_NAME_SIZE - prefix_size - (prefix_size != 0U ? 1U : 0U)) {
        return NULL;
    }
    combined = (char *)xx_mem_alloc(prefix_size + name_size + (prefix_size != 0U ? 2U : 1U));
    if (!combined) return NULL;
    if (prefix_size != 0U) {
        xx_mem_copy(combined, prefix, prefix_size);
        combined[prefix_size] = '/';
        xx_mem_copy(combined + prefix_size + 1U, name, name_size);
        combined[prefix_size + 1U + name_size] = '\0';
    } else {
        xx_mem_copy(combined, name, name_size);
        combined[name_size] = '\0';
    }
    return combined;
}

static bool xx_iso9660_parse_directory(Abstractformat *self, xx_iso9660_private *parsed, uint32_t extent, uint32_t size, const char *prefix, const char *output_prefix,
                                       unsigned depth, xx_pd_struct *pd)
{
    int64_t directory_offset;
    int64_t total_size;
    uint64_t position = 0U;
    uint8_t continuation_name[222], continuation_length = 0;
    size_t continuation_entry = 0;
    bool rest_cut = false;
    if (!self || !parsed || depth > XX_ISO9660_MAX_DEPTH || size == 0U || (pd && xx_pd_is_stopped(pd)) ||
        !xx_iso9660_extent_offset(self, extent, parsed->block_size, &directory_offset)) {
        return false;
    }
    if (xx_iso9660_seen_directory(parsed, extent, size)) return true;
    total_size = xx_io_total_size(self->device);
    if (directory_offset > total_size || size > (uint64_t)(total_size - directory_offset)) {
        /* What the image still has of a folder is read; the folder itself
         * fails when it is unpacked. The root has no record that could. */
        if (self->base_address != 0 || depth == 0U) return false;
        rest_cut = true;
        size = directory_offset > total_size ? 0U : (uint32_t)((total_size - directory_offset) / parsed->block_size * parsed->block_size);
    }
    while (position < size) {
        uint8_t record[255];
        const uint8_t *block;
        size_t block_rest;
        uint8_t record_length;
        uint8_t identifier_length;
        uint32_t data_extent;
        uint32_t data_extent_be;
        uint32_t data_size;
        uint32_t data_size_be;
        int64_t record_offset;
        int64_t data_offset;
        uint64_t sector_position;
        char *component = NULL;
        char *full_name = NULL;
        xx_iso9660_entry entry;
        xx_iso_zisofs_info zisofs = {0};
        bool is_zisofs = false;

        if ((pd && xx_pd_is_stopped(pd)) || position > (uint64_t)INT64_MAX || !xx_iso9660_add(directory_offset, position, &record_offset)) return false;
        sector_position = position % parsed->block_size;
        block_rest = size - (size_t)(position - sector_position);
        if (block_rest > parsed->block_size) block_rest = parsed->block_size;
        block = xx_iso9660_directory_block(self->device, parsed, record_offset - (int64_t)sector_position, block_rest);
        if (!block) return false;
        record_length = block[sector_position];
        if (record_length == 0U) {
            position += parsed->block_size - sector_position;
            continue;
        }
        if (record_length < 34U || record_length > size - position || record_length > parsed->block_size - sector_position) return false;
        xx_mem_copy(record, block + sector_position, record_length);
        identifier_length = record[32];
        if ((size_t)33U + identifier_length > record_length) {
            return false;
        }
        /* The records of the folder itself and of its parent name no member,
         * and nothing is read through them: one with a damaged extent (a game
         * disc has it) must not cost the whole image. */
        if (identifier_length == 1U && (record[33] == 0U || record[33] == 1U)) {
            if (continuation_length) return false;
            position += record_length;
            continue;
        }
        data_extent = xx_data_get_u32(record + 2U, 4, 0, false);
        data_extent_be = xx_data_get_u32(record + 6U, 4, 0, true);
        data_size = xx_data_get_u32(record + 10U, 4, 0, false);
        data_size_be = xx_data_get_u32(record + 14U, 4, 0, true);
        if (data_extent != data_extent_be || data_size != data_size_be) {
            return false;
        }
        /* Some ISO writers leave an out-of-range extent in an empty regular
         * file. No sector is read for that entry; give it a bounded offset
         * while retaining the extent check for nonempty files and
         * directories. */
        if (data_size == 0U && (record[25] & UINT8_C(0x02)) == 0U) {
            data_offset = self->base_address;
        } else if (!xx_iso9660_extent_offset(self, data_extent, parsed->block_size, &data_offset)) {
            return false;
        } else {
            /* Copy protections put files with impossible sizes on a disc. Like
             * those behind the end of a cut image they are listed, and fail
             * when they are unpacked; the others stay readable. An image
             * inside another file has to be whole. */
            if (self->base_address != 0 && (data_offset > total_size || data_size > (uint64_t)(total_size - data_offset))) return false;
        }
        if ((record[25] & UINT8_C(0x02)) == 0U && !xx_iso_zisofs_parse_record(record, record_length, &zisofs, &is_zisofs)) return false;
        if (continuation_length || (record[25] & UINT8_C(0x80))) {
            if (!identifier_length || !data_size || (record[25] & UINT8_C(0x02)) || is_zisofs ||
                record[26] || record[27] || ((record[25] & UINT8_C(0x80)) && (data_size % parsed->block_size))) return false;
            if (continuation_length) {
                xx_iso9660_entry *previous = &parsed->entries[continuation_entry];
                if (identifier_length != continuation_length || xx_rt_memcmp(continuation_name, record + 33U, identifier_length) ||
                    (uint64_t)(data_offset - self->base_address) != (uint64_t)(previous->data_offset - self->base_address) + previous->data_size)
                    return false;
                previous->data_size += data_size;
                if (!(record[25] & UINT8_C(0x80))) continuation_length = 0U;
                position += record_length;
                continue;
            }
        }
        component = parsed->joliet ? xx_iso9660_name_from_joliet(record + 33U, identifier_length)
                                   : xx_iso9660_name_from_rock_ridge(self, parsed->block_size, record, record_length, identifier_length);
        if (!parsed->joliet && (!component || !xx_iso9660_is_utf8(component))) {
            if (!component) component = xx_iso9660_name_from_identifier(record + 33U, identifier_length, true);
            if (component) parsed->short_names = true;
        }
        if (component) {
            char *safe_component, *output_name;
            xx_mem_zero(&entry, sizeof(entry));
            full_name = xx_iso9660_join_name(prefix, component);
            /* '%' and '~' are ordinary in a Joliet name and stay. */
            safe_component = xx_archive_output_name(component, 65001, parsed->joliet ? XX_ARCHIVE_NAME_NATIVE_TAR : 0U);
            output_name = safe_component ? xx_iso9660_join_name(output_prefix, safe_component) : NULL;
            xx_str_free(safe_component);
            xx_str_free(component);
            if (!full_name || !output_name) {
                xx_str_free(full_name);
                xx_str_free(output_name);
                return false;
            }
            entry.name = full_name;
            entry.output_name = output_name;
            entry.header_offset = record_offset;
            entry.data_offset = data_offset;
            entry.data_size = data_size;
            entry.flags = record[25];
            if (record[25] & UINT8_C(0x80)) {
                continuation_entry = parsed->count;
                continuation_length = identifier_length;
                xx_mem_copy(continuation_name, record + 33U, identifier_length);
                entry.flags &= (uint8_t)~UINT8_C(0x80);
            }
            entry.is_zisofs = is_zisofs;
            entry.zisofs = zisofs;
            if (is_zisofs) parsed->has_zisofs = true;
            if (!xx_iso9660_output_unique(parsed, &entry) || !xx_iso9660_append_entry(parsed, &entry)) {
                xx_str_free(full_name);
                xx_str_free(entry.output_name);
                xx_str_free(entry.output_key);
                return false;
            }
            output_name = parsed->entries[parsed->count - 1U].output_name;
            if ((record[25] & UINT8_C(0x02)) != 0U && !xx_iso9660_parse_directory(self, parsed, data_extent, data_size, full_name, output_name, depth + 1U, pd)) {
                return false;
            }
        } else {
            return false;
        }
        position += record_length;
    }
    if (continuation_length && rest_cut) {
        /* The records of the file's other parts are cut off: it fails, as
         * nothing of the image is behind its end or that of the volume. */
        parsed->entries[continuation_entry].data_offset = total_size > parsed->volume_end ? total_size : parsed->volume_end;
        continuation_length = 0U;
    }
    return continuation_length == 0U;
}

/* All members below the root directory that a volume descriptor names. */
static bool xx_iso9660_parse_tree(Abstractformat *self, xx_iso9660_private *parsed, const uint8_t *descriptor, xx_pd_struct *pd)
{
    uint32_t extent = xx_data_get_u32(descriptor + 158U, 4, 0, false);
    uint32_t size = xx_data_get_u32(descriptor + 166U, 4, 0, false);
    return descriptor[156] >= 34U && extent == xx_data_get_u32(descriptor + 162U, 4, 0, true) && size == xx_data_get_u32(descriptor + 170U, 4, 0, true) &&
           (descriptor[181] & UINT8_C(0x02)) != 0U && xx_iso9660_parse_directory(self, parsed, extent, size, "", "", 0U, pd);
}

typedef struct xx_iso9660_extent_s {
    int64_t offset;
    uint64_t size;
} xx_iso9660_extent;

static int xx_iso9660_compare_extents(const void *left, const void *right)
{
    const xx_iso9660_extent *a = (const xx_iso9660_extent *)left, *b = (const xx_iso9660_extent *)right;
    if (a->offset != b->offset) return a->offset < b->offset ? -1 : 1;
    return a->size == b->size ? 0 : a->size < b->size ? -1 : 1;
}

#define XX_ISO9660_MAX_FOLDER_SUFFIXES 64U

/* A folder of the primary tree can have the path of a Joliet file, in which
 * nothing can be written: it gets a suffix, the same for all that is in it. */
static bool xx_iso9660_output_folders(const xx_iso9660_private *parsed, char **name)
{
    size_t at, slot, attempt;
    for (at = 0U; (*name)[at]; ++at) {
        if ((*name)[at] != '/') continue;
        for (attempt = 0U;; ++attempt) {
            const xx_iso9660_entry *taken;
            char *key, *folder;
            if (attempt > XX_ISO9660_MAX_FOLDER_SUFFIXES) return false;
            folder = xx_str_create_len(at);
            if (!folder) return false;
            xx_mem_copy(folder, *name, at);
            folder[at] = '\0';
            if (attempt != 0U && !xx_archive_output_suffix(&folder, attempt - 1U)) {
                xx_str_free(folder);
                return false;
            }
            key = xx_iso9660_output_key(folder);
            taken = key ? xx_iso9660_output_find(parsed, key, &slot) : NULL;
            if (key && (!taken || (taken->flags & UINT8_C(0x02)) != 0U)) {
                char *joined = attempt != 0U ? xx_str_concat(folder, *name + at) : NULL;
                size_t length = xx_str_len(folder);
                xx_str_free(key);
                xx_str_free(folder);
                if (attempt == 0U) break;
                if (!joined) return false;
                xx_str_free(*name);
                *name = joined;
                at = length;
                break;
            }
            xx_str_free(folder);
            if (!key) return false;
            xx_str_free(key);
        }
    }
    return true;
}

/* Both trees name the same files as a rule. A file that only the primary tree
 * names is not lost: a copy of its entry follows the Joliet members. */
static bool xx_iso9660_take_unnamed(xx_iso9660_private *parsed, const xx_iso9660_private *primary, int64_t total_size)
{
    xx_iso9660_extent *extents;
    size_t count = 0U, index;
    bool result = true;
    extents = (xx_iso9660_extent *)xx_mem_alloc((parsed->count + 1U) * sizeof(*extents));
    if (!extents) return false;
    for (index = 0U; index < parsed->count; ++index) {
        const xx_iso9660_entry *entry = &parsed->entries[index];
        if ((entry->flags & UINT8_C(0x02)) != 0U || entry->data_size == 0U) continue;
        extents[count].offset = entry->data_offset;
        extents[count++].size = entry->data_size;
    }
    xx_sort(extents, count, sizeof(*extents), xx_iso9660_compare_extents);
    for (index = 0U; result && index < primary->count; ++index) {
        const xx_iso9660_entry *entry = &primary->entries[index];
        xx_iso9660_entry copy;
        xx_iso9660_extent wanted;
        size_t low = 0U, high = count;
        /* A size that the image cannot hold is a lie, or its end is cut off:
         * the file is the one that starts at the same place. */
        bool complete = entry->data_offset <= total_size && entry->data_size <= (uint64_t)(total_size - entry->data_offset);
        if ((entry->flags & UINT8_C(0x02)) != 0U || entry->data_size == 0U) continue;
        wanted.offset = entry->data_offset;
        wanted.size = complete ? entry->data_size : 0U;
        while (low < high) {
            size_t middle = low + (high - low) / 2U;
            if (xx_iso9660_compare_extents(&extents[middle], &wanted) < 0) low = middle + 1U;
            else high = middle;
        }
        if (low < count && extents[low].offset == wanted.offset && (!complete || extents[low].size == wanted.size)) continue;
        copy = *entry;
        copy.name = xx_str_dup(entry->name);
        copy.output_name = xx_str_dup(entry->output_name);
        copy.output_key = NULL;
        result = copy.name && copy.output_name && xx_iso9660_output_folders(parsed, &copy.output_name) && xx_iso9660_output_unique(parsed, &copy) &&
                 xx_iso9660_append_entry(parsed, &copy);
        if (!result) {
            xx_str_free(copy.name);
            xx_str_free(copy.output_name);
            xx_str_free(copy.output_key);
        }
    }
    xx_mem_free(extents);
    return result;
}

/* names: false when only the answer counts, not the members. */
static bool xx_iso9660_parse(Abstractformat *self, xx_iso9660_private *parsed, bool names, xx_pd_struct *pd)
{
    uint8_t descriptor[XX_ISO9660_SECTOR_SIZE];
    uint8_t pvd[XX_ISO9660_SECTOR_SIZE];
    uint8_t joliet[XX_ISO9660_SECTOR_SIZE];
    xx_iso9660_private other;
    unsigned joliet_level = 0U;
    bool primary;
    uint32_t volume_space_le;
    uint32_t volume_space_be;
    uint16_t block_size_le;
    uint16_t block_size_be;
    int64_t total_size;
    int64_t descriptor_offset;
    bool have_pvd = false;
    bool have_terminator = false;
    unsigned index;
    /* Initialise before the guard clause: callers such as
     * xx_iso9660_check_is_valid() run xx_iso9660_private_cleanup() on their
     * stack copy whatever this returns, and cleaning up an uninitialised one
     * would free indeterminate pointers. */
    if (parsed) {
        xx_mem_zero(parsed, sizeof(*parsed));
        parsed->pvd_offset = -1;
        parsed->volume_end = -1;
    }
    if (!self || !self->device || !parsed || self->base_address < 0 || (pd && xx_pd_is_stopped(pd))) return false;
    total_size = xx_io_total_size(self->device);
    if (total_size < self->base_address || total_size - self->base_address < (int64_t)(XX_ISO9660_PVD_SECTOR + 1U) * XX_ISO9660_SECTOR_SIZE) {
        return false;
    }
    for (index = 0U; index < XX_ISO9660_MAX_DESCRIPTORS; ++index) {
        uint64_t sector = (uint64_t)XX_ISO9660_PVD_SECTOR + index;
        if (sector > UINT64_MAX / XX_ISO9660_SECTOR_SIZE || !xx_iso9660_add(self->base_address, sector * XX_ISO9660_SECTOR_SIZE, &descriptor_offset) ||
            !xx_iso9660_read_at(self->device, descriptor_offset, descriptor, sizeof(descriptor)) || xx_rt_memcmp(descriptor + 1U, "CD001", 5U) != 0 ||
            descriptor[6] != 1U) {
            goto fail;
        }
        if (descriptor[0] == 1U && !have_pvd) {
            xx_mem_copy(pvd, descriptor, sizeof(pvd));
            parsed->pvd_offset = descriptor_offset;
            have_pvd = true;
        }
        if (xx_iso9660_joliet_level(descriptor) != 0U && xx_iso9660_joliet_level(descriptor) >= joliet_level &&
            xx_data_get_u16(descriptor + 128U, 2, 0, false) == XX_ISO9660_SECTOR_SIZE) {
            joliet_level = xx_iso9660_joliet_level(descriptor);
            xx_mem_copy(joliet, descriptor, sizeof(joliet));
        }
        if (descriptor[0] == 255U) {
            have_terminator = true;
            break;
        }
    }
    if (!have_pvd || !have_terminator) goto fail;
    volume_space_le = xx_data_get_u32(pvd + 80U, 4, 0, false);
    volume_space_be = xx_data_get_u32(pvd + 84U, 4, 0, true);
    block_size_le = xx_data_get_u16(pvd + 128U, 2, 0, false);
    block_size_be = xx_data_get_u16(pvd + 130U, 2, 0, true);
    if (volume_space_le == 0U || volume_space_le != volume_space_be || block_size_le != XX_ISO9660_SECTOR_SIZE || block_size_le != block_size_be ||
        volume_space_le > UINT64_MAX / block_size_le || !xx_iso9660_add(self->base_address, (uint64_t)volume_space_le * block_size_le, &parsed->volume_end))
        goto fail;
    /* A cut image: all members are there, and those behind the cut fail. */
    parsed->cut = parsed->volume_end > total_size;
    if (parsed->cut && self->base_address != 0) goto fail; /* one inside another file is whole */
    parsed->block_size = block_size_le;
    parsed->volume_space_size = volume_space_le;
    xx_mem_zero(&other, sizeof(other));
    other.pvd_offset = parsed->pvd_offset;
    other.volume_end = parsed->volume_end;
    other.block_size = parsed->block_size;
    other.volume_space_size = parsed->volume_space_size;
    other.cut = parsed->cut;
    other.joliet = true;
    primary = xx_iso9660_parse_tree(self, parsed, pvd, pd);
    if (pd && xx_pd_is_stopped(pd)) goto fail;
    /* Rock Ridge names are complete, and only that tree tells which files
     * zisofs has packed. Without them the Joliet names are the long ones; a
     * damaged Joliet tree leaves the short names of the primary tree. */
    if (joliet_level != 0U && (!primary || (names && (parsed->count == 0U || (parsed->short_names && !parsed->has_zisofs))))) {
        if (xx_iso9660_parse_tree(self, &other, joliet, pd) && (!primary || (other.count != 0U && xx_iso9660_take_unnamed(&other, parsed, total_size)))) {
            xx_iso9660_private_cleanup(parsed);
            *parsed = other;
            return true;
        }
        xx_iso9660_private_cleanup(&other);
        if (pd && xx_pd_is_stopped(pd)) goto fail;
    }
    if (primary) return true;
fail:
    xx_iso9660_private_cleanup(parsed);
    return false;
}

static bool xx_iso9660_populate_record(xx_archive_record *record, const xx_iso9660_entry *entry)
{
    bool folder;
    if (!record || !entry || !entry->name) return false;
    folder = (entry->flags & UINT8_C(0x02)) != 0U;
    xx_archive_record_cleanup(record);
    xx_archive_record_init(record);
    record->header_offset = entry->header_offset;
    record->header_size = -1;
    record->data_offset = entry->data_offset;
    record->compressed_size = entry->data_size;
    return xx_archive_record_set_original_name(record, entry->name) &&
           xx_archive_record_set_meta_u64(record, XX_META_ID_UNCOMPRESSED_SIZE, entry->is_zisofs ? entry->zisofs.uncompressed_size : entry->data_size) &&
           xx_archive_record_set_meta_u64(record, XX_META_ID_COMPRESSED_SIZE, entry->data_size) &&
           xx_archive_record_set_meta_u64(record, XX_META_ID_COMPRESSION_METHOD, entry->is_zisofs ? entry->zisofs.version : 0U) &&
           xx_archive_record_set_meta_bool(record, XX_META_ID_IS_FOLDER, folder);
}

static void xx_iso9660_archive_stream_free(void *pointer)
{
    xx_iso9660_archive_stream *stream = (xx_iso9660_archive_stream *)pointer;
    if (!stream) return;
    xx_iso9660_private_cleanup(&stream->parsed);
    xx_mem_free(stream);
}

void xx_iso9660_init(xx_iso9660 *iso, xx_io_device *dev, int64_t base_address)
XX_ARCHIVE_INIT_BODY(iso, dev, base_address, XX_ENDIAN_LITTLE, XX_FILE_TYPE_ISO9660,
    "application/x-iso9660-image", "iso", xx_iso9660, iso->format.destroy = xx_iso9660_vtable_destroy; iso->volume_end = -1;)

xx_iso9660 *xx_iso9660_create(xx_io_device *dev, int64_t base_address)
XX_ARCHIVE_CREATE_BODY(xx_iso9660, iso, xx_iso9660_init, dev, base_address)

void xx_iso9660_destroy(xx_iso9660 *iso)
{
    if (!iso) return;
    if (iso->internal) {
        xx_iso9660_private_cleanup((xx_iso9660_private *)iso->internal);
        xx_mem_free(iso->internal);
        iso->internal = NULL;
    }
    xx_format_cleanup_extra_parameters(&iso->format);
}

static void xx_iso9660_vtable_destroy(Abstractformat *self)
{
    xx_iso9660_destroy((xx_iso9660 *)self);
}

void xx_iso9660_free(xx_iso9660 *iso)
{
    if (!iso) return;
    xx_iso9660_destroy(iso);
    xx_mem_free(iso);
}

bool xx_iso9660_check_is_valid(Abstractformat *self, xx_pd_struct *pd)
{
    xx_iso9660_private parsed;
    bool result = xx_iso9660_parse(self, &parsed, false, pd);
    xx_iso9660_private_cleanup(&parsed);
    return result;
}

bool xx_iso9660_handle_base_info(Abstractformat *self, xx_pd_struct *pd)
{
    xx_iso9660_private *parsed;
    xx_iso9660 *iso = (xx_iso9660 *)self;
    int64_t total_size;
    if (!self || !iso) return false;
    parsed = (xx_iso9660_private *)xx_mem_alloc(sizeof(*parsed));
    if (!parsed || !xx_iso9660_parse(self, parsed, true, pd)) {
        if (parsed) xx_mem_free(parsed);
        self->is_valid = false;
        self->base_info_handled = false;
        return false;
    }
    if (iso->internal) {
        xx_iso9660_private_cleanup((xx_iso9660_private *)iso->internal);
        xx_mem_free(iso->internal);
    }
    iso->internal = parsed;
    iso->number_of_records = parsed->count;
    iso->number_of_members = parsed->count;
    iso->logical_block_size = parsed->block_size;
    iso->volume_space_size = parsed->volume_space_size;
    iso->volume_end = parsed->volume_end;
    total_size = xx_io_total_size(self->device);
    self->format_size = (parsed->cut ? total_size : parsed->volume_end) - self->base_address;
    if (total_size > parsed->volume_end) {
        self->overlay_offset = parsed->volume_end;
        self->overlay_size = total_size - parsed->volume_end;
    } else {
        self->overlay_offset = -1;
        self->overlay_size = 0;
    }
    self->number_of_archive_records = parsed->count;
    self->is_valid = true;
    self->base_info_handled = true;
    return true;
}

int64_t xx_iso9660_get_format_size(Abstractformat *self, xx_pd_struct *pd)
{
    return xx_archive_size_cached(self, pd, -1, false);
}

uint64_t xx_iso9660_get_number_of_archive_records(Abstractformat *self, xx_pd_struct *pd)
{
    XX_ARCHIVE_COUNT_CACHED_BODY(self, pd, ((xx_iso9660 *)self)->number_of_records, false)
}

xx_archive_record_state *xx_iso9660_create_archive_records_reading(Abstractformat *self, const xx_list_s *options, xx_pd_struct *pd)
{
    xx_archive_record_state *state;
    xx_iso9660_archive_stream *stream;
    if (!self || !self->device || (!self->base_info_handled && !xx_format_handle_base_info(self, pd))) {
        return NULL;
    }
    state = (xx_archive_record_state *)xx_mem_alloc(sizeof(*state));
    stream = (xx_iso9660_archive_stream *)xx_mem_calloc(1U, sizeof(*stream));
    if (!state || !stream) {
        if (state) xx_mem_free(state);
        if (stream) xx_mem_free(stream);
        return NULL;
    }
    xx_archive_record_state_init(state, self);
    if (!xx_format_append_options(&state->options, options) || !xx_iso9660_parse(self, &stream->parsed, true, pd)) {
        xx_iso9660_archive_stream_free(stream);
        xx_archive_record_state_free(state);
        return NULL;
    }
    stream->index = 0U;
    state->internal_state = stream;
    state->free_internal = xx_iso9660_archive_stream_free;
    state->total_records = (int64_t)stream->parsed.count;
    if (stream->parsed.count != 0U && xx_iso9660_populate_record(&state->current_record, &stream->parsed.entries[0])) {
        state->has_record = true;
        state->current_index = 0;
    }
    return state;
}

const xx_archive_record *xx_iso9660_get_current_archive_record(Abstractformat *self, xx_archive_record_state *state)
{
    return self && state && state->format == self && state->has_record ? &state->current_record : NULL;
}

bool xx_iso9660_archive_record_move_to_next(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    xx_iso9660_archive_stream *stream;
    if (!self || !state || state->format != self || !state->has_record || !state->internal_state || (pd && xx_pd_is_stopped(pd))) return false;
    stream = (xx_iso9660_archive_stream *)state->internal_state;
    ++stream->index;
    if (stream->index >= stream->parsed.count) {
        xx_archive_record_cleanup(&state->current_record);
        xx_archive_record_init(&state->current_record);
        state->has_record = false;
        return false;
    }
    if (!xx_iso9660_populate_record(&state->current_record, &stream->parsed.entries[stream->index])) {
        state->has_record = false;
        return false;
    }
    ++state->current_index;
    return true;
}

/* A stage beside `destination`, in its folder (so that the final rename
 * stays on one filesystem), whose name is `suffix` alone: a member name of
 * up to 255 bytes leaves no room for a suffix after it. */
static char *xx_iso9660_stage_candidate(const char *destination, const char *suffix)
{
    size_t folder = 0U;
    size_t index;
    size_t length = xx_str_len(suffix);
    char *candidate;
    for (index = 0U; destination[index]; ++index) {
        if (destination[index] == '/' || destination[index] == '\\') folder = index + 1U;
    }
    candidate = (char *)xx_mem_alloc(folder + length + 1U);
    if (!candidate) return NULL;
    xx_rt_memcpy(candidate, destination, folder);
    xx_rt_memcpy(candidate + folder, suffix, length + 1U);
    return candidate;
}

static xx_io_device *xx_iso9660_open_stage_file(const char *destination, char **stage_path)
{
    unsigned int attempt;
    if (!destination || !stage_path) return NULL;
    *stage_path = NULL;
    for (attempt = 0U; attempt < 10000U; ++attempt) {
        char suffix[48];
        char *candidate;
        xx_io_device *device;
        bool retry;
        int length = xx_rt_snprintf(suffix, sizeof(suffix), ".xxfclib.tmp.%u", attempt);
        if (length <= 0 || (size_t)length >= sizeof(suffix)) return NULL;
        candidate = xx_iso9660_stage_candidate(destination, suffix);
        if (!candidate) return NULL;
        device = xx_io_stage_open(destination, candidate, &retry);
        if (device) {
            *stage_path = candidate;
            return device;
        }
        xx_str_free(candidate);
        if (!retry) return NULL;
    }
    return NULL;
}

bool xx_iso9660_unpack_current_archive_record(Abstractformat *self, xx_archive_record_state *state, xx_pd_struct *pd)
{
    const xx_archive_record *record;
    xx_iso9660_archive_stream *stream;
    const xx_iso9660_entry *entry;
    const xx_var *option;
    const xx_var *overwrite_option;
    const char *name;
    const char *base = NULL;
    char *owned_base = NULL;
    char *owned_name = NULL;
    char *destination = NULL;
    int64_t total;
    bool complete;
    bool folder;
    bool overwrite;
    bool result;
    if (!self || !self->device || !state || state->format != self || !state->has_record || !state->internal_state || (pd && xx_pd_is_stopped(pd))) return false;
    stream = (xx_iso9660_archive_stream *)state->internal_state;
    if (stream->index >= stream->parsed.count) return false;
    entry = &stream->parsed.entries[stream->index];
    record = &state->current_record;
    name = xx_archive_record_get_original_name(record);
    if (!xx_iso9660_safe_name(name)) return false;
    option = xx_format_find_option(&state->options, XX_META_ID_OPT_UNPACK_PATH);
    /* Nothing is written for a member that is not wholly in the image. */
    total = xx_io_total_size(self->device);
    complete = record->data_offset >= 0 && record->compressed_size >= 0 && record->data_offset <= total && record->compressed_size <= total - record->data_offset;
    if (!option || !complete) return complete;
    if (option->type == XX_VAR_TYPE_STRING || option->type == XX_VAR_TYPE_STRING_VIEW) {
        base = xx_var_get_str(option);
    } else if (option->type == XX_VAR_TYPE_WSTRING || option->type == XX_VAR_TYPE_WSTRING_VIEW) {
        owned_base = xx_str_unicode_to_utf8(xx_var_get_wstr(option));
        base = owned_base;
    }
    if (!base) goto cleanup;
    {
        size_t n = xx_str_len(name), raw = xx_str_len(entry->name), prefix;
        if (n < raw || xx_rt_strcmp(name + n - raw, entry->name)) goto cleanup;
        prefix = n - raw;
        if (prefix && name[prefix - 1U] != '/') goto cleanup;
        owned_name = xx_str_create_len(prefix + xx_str_len(entry->output_name));
        if (!owned_name) goto cleanup;
        xx_mem_copy(owned_name, name, prefix);
        xx_mem_copy(owned_name + prefix, entry->output_name, xx_str_len(entry->output_name) + 1U);
        name = owned_name;
    }
    if (base[0] && base[xx_str_len(base) - 1U] != '/' && base[xx_str_len(base) - 1U] != '\\') {
        destination = xx_str_concat(base, "/");
        if (!destination) goto cleanup;
        {
            char *joined = xx_str_concat(destination, name);
            xx_str_free(destination);
            destination = joined;
        }
    } else {
        destination = xx_str_concat(base, name);
    }
    if (!destination) goto cleanup;
    folder = xx_archive_record_get_meta_bool(record, XX_META_ID_IS_FOLDER, false);
    overwrite_option = xx_format_resolve_extra_parameter(self, &state->options, XX_META_ID_OPT_OVERWRITE);
    overwrite = overwrite_option && xx_var_get_bool(overwrite_option);
    if (folder) {
        result = xx_store_create_dirs_a(destination, true);
    } else if (xx_store_create_dirs_a(destination, false)) {
        if (entry->is_zisofs) {
            char *stage_path = NULL;
            xx_io_device *output = NULL;
            result = false;
            if (overwrite || !xx_io_file_exists_a(destination)) output = xx_iso9660_open_stage_file(destination, &stage_path);
            if (output) {
                result = xx_iso_zisofs_extract(self->device, entry->data_offset, (uint32_t)entry->data_size, &entry->zisofs, output, pd);
                if (xx_io_close(output) != 0) result = false;
                if (pd && xx_pd_is_stopped(pd)) result = false;
                if (result) result = xx_io_file_replace_a(stage_path, destination, overwrite);
            }
            if (stage_path) {
                if (xx_io_file_exists_a(stage_path)) (void)xx_io_file_remove_a(stage_path);
                xx_str_free(stage_path);
            }
        } else {
            result = xx_store_unpack_device_to_file(self->device, record->data_offset, record->compressed_size, destination, pd);
        }
    } else {
        result = false;
    }
    xx_str_free(owned_name);
    if (owned_base) xx_str_free(owned_base);
    xx_str_free(destination);
    return result;
cleanup:
    xx_str_free(owned_name);
    if (owned_base) xx_str_free(owned_base);
    if (destination) xx_str_free(destination);
    return false;
}

void xx_iso9660_free_archive_records_reading(Abstractformat *self, xx_archive_record_state *state)
{
    (void)self;
    xx_archive_record_state_free(state);
}

uint64_t xx_iso9660_get_number_of_records(const xx_iso9660 *iso)
{
    return iso ? iso->number_of_records : 0U;
}
uint64_t xx_iso9660_get_number_of_members(const xx_iso9660 *iso)
{
    return iso ? iso->number_of_members : 0U;
}
uint32_t xx_iso9660_get_logical_block_size(const xx_iso9660 *iso)
{
    return iso ? iso->logical_block_size : 0U;
}
uint32_t xx_iso9660_get_volume_space_size(const xx_iso9660 *iso)
{
    return iso ? iso->volume_space_size : 0U;
}
int64_t xx_iso9660_get_volume_end(const xx_iso9660 *iso)
{
    return iso ? iso->volume_end : -1;
}
