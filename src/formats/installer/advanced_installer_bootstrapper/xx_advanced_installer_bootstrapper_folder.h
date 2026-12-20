/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Private to xx_advanced_installer_bootstrapper.c: the absolute folder of
 * the input file, where its companion files are read from.  xxfclib has no
 * public absolute-path helper (the GetFullPathNameW users in src/io and
 * src/fs are static to those files), so this is the smallest local one:
 *   - Win32: '\' and '/' separate (only '\' after a \\?\ or \\.\ prefix);
 *     "C:name" lies in the current folder of drive C; the folder is made
 *     absolute with GetFullPathNameW (drive-relative, rooted, relative and
 *     UNC folders alike); an extended (\\?\, \\.\) folder is absolute
 *     already and is kept as it is;
 *   - elsewhere: only '/' separates ('\' is an ordinary name byte); the
 *     folder is resolved with realpath() (the including file defines
 *     _POSIX_C_SOURCE before its first system header).
 * The result ends in a separator.  It is resolved once, when the members are
 * listed, so a later change of the current directory cannot move where a
 * companion is read from.
 */

#ifndef XX_ADVANCED_INSTALLER_BOOTSTRAPPER_FOLDER_H
#define XX_ADVANCED_INSTALLER_BOOTSTRAPPER_FOLDER_H

#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/strings/xx_string.h"

#include <stdbool.h>
#include <stddef.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <stdlib.h>
#endif

/* Longest absolute folder accepted, in UTF-16 units (Win32) or bytes. */
#define AIB_MAX_FOLDER 32767U

static char *aib_folder_copy(const char *text, size_t length)
{
    char *copy = xx_str_create_len(length);
    if (copy && length != 0U) xx_rt_memcpy(copy, text, length);
    return copy;
}

/* `folder` (consumed) with `separator` appended unless it ends in one. */
static char *aib_folder_terminated(char *folder, char separator)
{
    size_t length;
    char *result;
    if (!folder) return NULL;
    length = xx_str_len(folder);
    if (length == 0U || length > AIB_MAX_FOLDER) {
        xx_str_free(folder);
        return NULL;
    }
    if (folder[length - 1U] == separator) return folder;
    result = xx_str_create_len(length + 1U);
    if (result) {
        xx_rt_memcpy(result, folder, length);
        result[length] = separator;
    }
    xx_str_free(folder);
    return result;
}

/* The input's absolute folder, ending in a separator, and in *name_offset
 * where the input's own name starts in `source`.  NULL when the folder
 * cannot be resolved (or there is no memory for it); no companion is listed
 * then. */
static char *aib_input_folder(const char *source, size_t *name_offset)
{
    size_t length = xx_str_len(source);
    size_t prefix = 0U;
    size_t index;
    char *relative;
    char *folder;
#ifdef _WIN32
    bool extended = length >= 4U && source[0] == '\\' && source[1] == '\\' && (source[2] == '?' || source[2] == '.') && source[3] == '\\';
    wchar_t *wide;
    wchar_t *full;
    DWORD needed;
    DWORD got;
    for (index = 0U; index < length; ++index) {
        if (source[index] == '\\' || (!extended && source[index] == '/')) prefix = index + 1U;
    }
    if (prefix == 0U && length >= 2U && source[1] == ':' &&
        ((source[0] >= 'A' && source[0] <= 'Z') || (source[0] >= 'a' && source[0] <= 'z'))) {
        prefix = 2U; /* "C:name": the current folder of drive C */
    }
    *name_offset = prefix;
    if (extended) return aib_folder_terminated(aib_folder_copy(source, prefix), '\\');
    relative = prefix ? aib_folder_copy(source, prefix) : xx_str_dup(".");
    if (!relative) return NULL;
    wide = xx_str_utf8_to_unicode(relative);
    xx_str_free(relative);
    if (!wide) return NULL;
    needed = GetFullPathNameW(wide, 0U, NULL, NULL);
    if (needed < 2U || needed > AIB_MAX_FOLDER) {
        xx_str_wfree(wide);
        return NULL;
    }
    full = (wchar_t *)xx_mem_alloc((size_t)needed * sizeof(*full));
    got = full ? GetFullPathNameW(wide, needed, full, NULL) : 0U;
    xx_str_wfree(wide);
    if (got == 0U || got >= needed) {
        if (full) xx_mem_free(full);
        return NULL;
    }
    full[got] = L'\0';
    folder = xx_str_unicode_to_utf8(full);
    xx_mem_free(full);
    return aib_folder_terminated(folder, '\\');
#else
    char *resolved;
    for (index = 0U; index < length; ++index) {
        if (source[index] == '/') prefix = index + 1U;
    }
    *name_offset = prefix;
    relative = prefix ? aib_folder_copy(source, prefix) : xx_str_dup(".");
    if (!relative) return NULL;
    resolved = realpath(relative, NULL);
    xx_str_free(relative);
    if (!resolved) return NULL;
    folder = resolved[0] == '/' ? xx_str_dup(resolved) : NULL;
    free(resolved); /* realpath() allocates with malloc */
    return aib_folder_terminated(folder, '/');
#endif
}

#endif /* XX_ADVANCED_INSTALLER_BOOTSTRAPPER_FOLDER_H */
