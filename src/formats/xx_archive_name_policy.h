/* Private legacy name policies. Deduplication only: do not strengthen these
 * acceptance rules or substitute xx_archive_output_name's device check.
 * XX_NAME_LEGACY_SLASH_PARENT/XX_NAME_LEGACY_SLASH_COMPONENTS split on '/' only; XX_NAME_LEGACY_COMPONENTS/XX_NAME_LEGACY_WINDOWS_STEM recognize both separators.
 * XX_NAME_LEGACY_COMPONENTS rejects trailing separators; XX_NAME_LEGACY_SLASH_PARENT/XX_NAME_LEGACY_SLASH_COMPONENTS/XX_NAME_LEGACY_WINDOWS_STEM accept them.
 * XX_NAME_LEGACY_WINDOWS_STEM's four-byte stem rejects COM10, permits COM0; the reserved
 * component helper below rejects COM0 and permits COM10. DEL and
 * superscript digits retain each legacy body's treatment. */
#ifndef XX_ARCHIVE_NAME_POLICY_H
#define XX_ARCHIVE_NAME_POLICY_H

#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/strings/xx_string.h"
#include "xxfclib/io/xx_io.h"

typedef enum xx_archive_name_policy {
    XX_NAME_LEGACY_SLASH_PARENT,
    XX_NAME_LEGACY_SLASH_COMPONENTS,
    XX_NAME_LEGACY_COMPONENTS,
    XX_NAME_LEGACY_WINDOWS_STEM,
} xx_archive_name_policy;

static inline bool xx_archive_name_policy_ok(const char *name, xx_archive_name_policy policy)
{
    switch (policy) {
    case XX_NAME_LEGACY_SLASH_PARENT: {
        const char *cursor = name;

        if (!name || !name[0] || name[0] == '/') return false;
        while (*cursor) {
            const char *end = cursor;
            size_t length;
            while (*end && *end != '/') ++end;
            length = (size_t)(end - cursor);
            if (length == 2U && cursor[0] == '.' && cursor[1] == '.') return false;
            cursor = *end ? end + 1 : end;
        }
        return true;
    }
    case XX_NAME_LEGACY_SLASH_COMPONENTS: {
        const char *path = name;
        const char *cursor = path;

        if (!path || !path[0] || path[0] == '/') return false;
        if (!xx_io_extract_names_mapped() && path[1] == ':') return false;
        while (*cursor) {
            const char *end = cursor;
            size_t length;
            while (*end && *end != '/') ++end;
            length = (size_t)(end - cursor);
            if (length == 0U) return false;
            if (length == 2U && cursor[0] == '.' && cursor[1] == '.') return false;
            cursor = *end ? end + 1 : end;
        }
        return true;
    }
    case XX_NAME_LEGACY_COMPONENTS: {
        const char *segment;
        const char *at;
        if (!name || !name[0] || name[0] == '/' || name[0] == '\\' || (!xx_io_extract_names_mapped() && name[1] == ':')) return false;
        segment = name;
        for (at = name;; ++at) {
            unsigned char c = (unsigned char)*at;
            if (!xx_io_extract_names_mapped() && (c == ':' || c == '<' || c == '>' || c == '"' || c == '|' || c == '?' || c == '*' || (c != 0U && c < 0x20U))) return false;
            if (c == '/' || c == '\\' || c == 0U) {
                size_t length = (size_t)(at - segment);
                if (length == 0U || (length == 1U && segment[0] == '.') || (length == 2U && segment[0] == '.' && segment[1] == '.')) return false;
                if (c == 0U) return true;
                segment = at + 1;
            }
        }
    }
    case XX_NAME_LEGACY_WINDOWS_STEM: {
        const char *at = name;
        if (!at || !*at || *at == '/' || *at == '\\') return false;
        while (*at) {
            const char *end = at;
            size_t len;
            char stem[5] = {0};
            size_t i;
            while (*end && *end != '/' && *end != '\\') {
                unsigned char c = (unsigned char)*end;
                if (c == 0 || (!xx_io_extract_names_mapped() && (c < 32U || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|'))) return false;
                ++end;
            }
            len = (size_t)(end - at);
            if (!len || (len == 1U && at[0] == '.') || (len == 2U && at[0] == '.' && at[1] == '.')) return false;
            /* When names are mapped (xx_io_extract_map_names), the io layer stores a
             * trailing dot or space and a device name as the Qt XFileUnpacker does. */
            if (xx_io_extract_names_mapped()) {
                at = *end ? end + 1 : end;
                continue;
            }
            if (at[len - 1U] == '.' || at[len - 1U] == ' ') return false;
            for (i = 0; i < len && i < 4U && at[i] != '.'; ++i) {
                char c = at[i];
                stem[i] = (c >= 'a' && c <= 'z') ? (char)(c - 'a' + 'A') : c;
            }
            if ((i == 3U && (!xx_rt_strcmp(stem, "CON") || !xx_rt_strcmp(stem, "PRN") || !xx_rt_strcmp(stem, "AUX") || !xx_rt_strcmp(stem, "NUL"))) ||
                (i == 4U && (!xx_rt_strncmp(stem, "COM", 3U) || !xx_rt_strncmp(stem, "LPT", 3U)) && stem[3] >= '1' && stem[3] <= '9'))
                return false;
            at = *end ? end + 1 : end;
        }
        return true;
    }
    default:
        return false;
    }
}

/* segment has at least length readable bytes; no NUL terminator required.
 * As in the original, a null segment is valid only when length is zero. */
static inline bool xx_archive_reserved_component_legacy(const char *segment, size_t length)
{
    static const char *const devices[] = {"CON", "PRN", "AUX", "NUL", "CLOCK$", "CONIN$", "CONOUT$"};
    char stem[8];
    size_t stem_length = 0U, index;
    /* When names are mapped (xx_io_extract_map_names), the io layer writes '_'
     * before a device name, as the Qt XFileUnpacker does. */
    if (xx_io_extract_names_mapped()) return false;
    while (stem_length < length && segment[stem_length] != '.') ++stem_length;
    while (stem_length != 0U && segment[stem_length - 1U] == ' ') --stem_length;
    if (stem_length < 3U || stem_length > sizeof(stem) - 1U) return false;
    for (index = 0U; index < stem_length; ++index) {
        char c = segment[index];
        stem[index] = (c >= 'a' && c <= 'z') ? (char)(c - 'a' + 'A') : c;
    }
    stem[stem_length] = 0;
    if (stem_length == 4U && stem[3] >= '0' && stem[3] <= '9' &&
        ((stem[0] == 'C' && stem[1] == 'O' && stem[2] == 'M') || (stem[0] == 'L' && stem[1] == 'P' && stem[2] == 'T')))
        return true;
    for (index = 0U; index < sizeof(devices) / sizeof(devices[0]); ++index)
        if (xx_str_len(devices[index]) == stem_length && xx_rt_memcmp(stem, devices[index], stem_length) == 0) return true;
    return false;
}

#endif /* XX_ARCHIVE_NAME_POLICY_H */
