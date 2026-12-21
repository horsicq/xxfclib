/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */
#ifndef XX_FILESYSTEM_SAFE_NAME_H
#define XX_FILESYSTEM_SAFE_NAME_H

#include "xxfclib/io/xx_io.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <limits.h>

/* Legacy filesystem extraction path policy, including trailing dot and space rejection. */
static inline bool xx_filesystem_safe_component_path ( const char * name )
{
    const char *component;
    const char *cursor;
    if (!name || !name[0] || name[0] == '/' || name[0] == '\\') return false;
    component = name;
    for (cursor = name;; ++cursor) {
        unsigned char ch = (unsigned char)*cursor;
        if (!xx_io_extract_names_mapped() && (ch == ':' || ch == '<' || ch == '>' || ch == '"' || ch == '|' || ch == '?' || ch == '*' || (ch != 0U && ch < 32U))) {
            return false;
        }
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

#endif /* XX_FILESYSTEM_SAFE_NAME_H */
