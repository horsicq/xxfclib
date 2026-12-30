/* Copyright (c) 2026 hors<horsicq@gmail.com>
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all
 * copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 * SOFTWARE.
 */

/**
 * @file xx_io_windows.c
 * @brief Windows platform file I/O implementation using pure Win32 API.
 */

#if defined(_WIN32)

#include "xx_io_platform.h"
#include "../xx_io_policy.h"
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <errno.h>

#ifndef SEEK_SET
#define SEEK_SET 0
#endif
#ifndef SEEK_CUR
#define SEEK_CUR 1
#endif
#ifndef SEEK_END
#define SEEK_END 2
#endif

/* Keep directory batches on the ordinary file-device path on Windows. The
 * POSIX descriptor optimization is private and does not change Win32 file
 * opening, path conversion, or CRT-free operation. */
intptr_t xx_io_platform_read_directory_open(const char *path)
{
    (void)path;
    return -1;
}

intptr_t xx_io_platform_read_regular_at(intptr_t directory, const char *name, int64_t *size)
{
    (void)directory;
    (void)name;
    if (size) *size = 0;
    return -1;
}

ssize_t xx_io_platform_read_descriptor(intptr_t handle, void *buf, size_t n)
{
    (void)handle;
    (void)buf;
    (void)n;
    return -1;
}

int xx_io_platform_close_descriptor(intptr_t handle)
{
    (void)handle;
    return -1;
}

static int xx_win_mode_has_char(const char *str, char c)
{
    if (!str) {
        return 0;
    }
    while (*str) {
        if (*str == c) {
            return 1;
        }
        str++;
    }
    return 0;
}

#define XX_WIN_PATH_LIMIT 32767U

static wchar_t *xx_win_codepage_path(const char *path, UINT codepage, DWORD flags, wchar_t *stack, size_t stack_count)
{
    int length;
    wchar_t *result = stack;
    HANDLE heap = GetProcessHeap();
    if (!path || !stack || stack_count == 0U) return NULL;
    length = MultiByteToWideChar(codepage, flags, path, -1, NULL, 0);
    if (length <= 0 || (size_t)length > XX_WIN_PATH_LIMIT) return NULL;
    if ((size_t)length > stack_count) {
        result = (wchar_t *)HeapAlloc(heap, 0, (SIZE_T)length * sizeof(wchar_t));
        if (!result) return NULL;
    }
    if (MultiByteToWideChar(codepage, flags, path, -1, result, length) <= 0) {
        if (result != stack) HeapFree(heap, 0, result);
        return NULL;
    }
    return result;
}

static wchar_t *xx_win_utf8_path(const char *path, wchar_t *stack, size_t stack_count)
{
    return xx_win_codepage_path(path, CP_UTF8, MB_ERR_INVALID_CHARS, stack, stack_count);
}

static void xx_win_free_path(wchar_t *path, wchar_t *stack)
{
    if (path && path != stack) HeapFree(GetProcessHeap(), 0, path);
}

/* A failed change's Win32 error as the errno value an extraction scope keeps
 * (see xx_io_extract_begin). */
static int xx_win_errno(DWORD error)
{
    switch (error) {
        case ERROR_ACCESS_DENIED:
        case ERROR_SHARING_VIOLATION:
        case ERROR_LOCK_VIOLATION: return EACCES;
        case ERROR_PRIVILEGE_NOT_HELD: return EPERM;
        case ERROR_DISK_FULL:
        case ERROR_HANDLE_DISK_FULL: return ENOSPC;
        case ERROR_FILENAME_EXCED_RANGE:
        case ERROR_BUFFER_OVERFLOW: return ENAMETOOLONG;
        case ERROR_FILE_EXISTS:
        case ERROR_ALREADY_EXISTS: return EEXIST;
        case ERROR_WRITE_PROTECT: return EROFS;
        case ERROR_FILE_NOT_FOUND:
        case ERROR_PATH_NOT_FOUND: return ENOENT;
        case ERROR_DIRECTORY: return ENOTDIR;
        case ERROR_INVALID_NAME: return EINVAL;
        default: return EIO;
    }
}

static wchar_t *xx_win_copy_path(const wchar_t *path, size_t length, wchar_t *stack, size_t stack_count)
{
    wchar_t *result = stack;
    size_t i;
    if (length + 1U > stack_count) {
        result = (wchar_t *)HeapAlloc(GetProcessHeap(), 0, (length + 1U) * sizeof(wchar_t));
        if (!result) return NULL;
    }
    for (i = 0U; i <= length; ++i) result[i] = path[i];
    return result;
}

/* A character that no name on Windows can hold. */
static bool xx_win_forbidden_char(wchar_t c)
{
    return c < 0x20 || c == L'<' || c == L'>' || c == L':' || c == L'"' || c == L'|' || c == L'?' || c == L'*';
}

static bool xx_win_is_separator(wchar_t c)
{
    return c == L'\\' || c == L'/';
}

/* A name that Windows takes for a device (CON, nul.txt, "com1 .log"): the
 * part before the first dot, without trailing spaces, as the Qt
 * XFileUnpacker (XBinary::fixFileName) judges it. */
static bool xx_win_segment_reserved(const wchar_t *segment, size_t length)
{
    size_t base = 0U;
    while (base < length && segment[base] != L'.') ++base;
    while (base && segment[base - 1U] == L' ') --base;
    return base && xx_io_platform_wsegment_is_reserved(segment, base);
}

/* Whether one name of a path is not stored as it reads: it holds a character
 * no name can hold, ends in a dot or a space, or names a device. "." and ".."
 * are left to the callers, which refuse an escape. */
static bool xx_win_segment_mapped(const wchar_t *segment, size_t length)
{
    size_t i;
    if (!length || (length == 1U && segment[0] == L'.') || (length == 2U && segment[0] == L'.' && segment[1] == L'.')) return false;
    for (i = 0U; i < length; ++i)
        if (xx_win_forbidden_char(segment[i])) return true;
    return segment[length - 1U] == L'.' || segment[length - 1U] == L' ' || xx_win_segment_reserved(segment, length);
}

/* Writes the name as Windows can store it, as the Qt XFileUnpacker does: '_'
 * for a forbidden character, trailing dots and spaces dropped ("_" if nothing
 * is left), and '_' before a device name. Returns the characters written: at
 * most length + 1. */
static size_t xx_win_map_segment(const wchar_t *segment, size_t length, wchar_t *out)
{
    size_t n = length, i;
    if (!xx_win_segment_mapped(segment, length)) {
        for (i = 0U; i < length; ++i) out[i] = segment[i];
        return length;
    }
    while (n && (segment[n - 1U] == L'.' || segment[n - 1U] == L' ')) --n;
    if (!n) {
        out[0] = L'_';
        return 1U;
    }
    i = 0U;
    if (xx_win_segment_reserved(segment, n)) out[i++] = L'_';
    for (length = 0U; length < n; ++length) out[i++] = xx_win_forbidden_char(segment[length]) ? L'_' : segment[length];
    return i;
}

/* Whether a name from at on needs mapping. */
static bool xx_win_path_mapped(const wchar_t *path, size_t at)
{
    size_t part = at;
    for (;; ++at) {
        if (!path[at] || xx_win_is_separator(path[at])) {
            if (xx_win_segment_mapped(path + part, at - part)) return true;
            if (!path[at]) return false;
            part = at + 1U;
        }
    }
}

/* The root is compared as the reader was given it: a reader appends the
 * member's name to it. A path that does not start with it is not a member's.
 * Below it, every name is mapped as xx_win_map_segment says. */
bool xx_io_extract_map_path(const wchar_t *path, wchar_t **mapped)
{
    const char *root;
    wchar_t stack[MAX_PATH];
    wchar_t *text;
    size_t start = 0U, at, length, out, part, segments = 0U;
    unsigned int attempt;
    bool below = false;
    *mapped = NULL;
    if (!path || !path[0] || !path[1] || !xx_io_extract_names_mapped() || (root = xx_io_extract_root()) == NULL) return true;
    /* The ':' of a drive is no reason to look further. */
    if (!xx_win_path_mapped(path, path[1] == L':' ? 2U : 0U)) return true;
    /* The callers read a path as UTF-8 and then as ANSI, so the root too. */
    for (attempt = 0U; attempt < 2U && !below; ++attempt) {
        text = attempt ? xx_win_codepage_path(root, CP_ACP, 0, stack, MAX_PATH) : xx_win_utf8_path(root, stack, MAX_PATH);
        if (!text) {
            if (attempt) return false;
            continue;
        }
        for (start = 0U; text[start] && (path[start] == text[start] || (xx_win_is_separator(path[start]) && xx_win_is_separator(text[start]))); ++start) {
        }
        below = start && !text[start] && (xx_win_is_separator(text[start - 1U]) || xx_win_is_separator(path[start]));
        xx_win_free_path(text, stack);
    }
    if (!below || !xx_win_path_mapped(path, start)) return true;
    for (length = start; path[length]; ++length)
        if (xx_win_is_separator(path[length])) ++segments;
    if (length >= XX_WIN_PATH_LIMIT) return true; /* too long for any call here */
    *mapped = (wchar_t *)HeapAlloc(GetProcessHeap(), 0, (length + segments + 2U) * sizeof(wchar_t));
    if (!*mapped) return false;
    for (out = 0U; out < start; ++out) (*mapped)[out] = path[out];
    for (part = at = start;; ++at) {
        if (!path[at] || xx_win_is_separator(path[at])) {
            out += xx_win_map_segment(path + part, at - part, *mapped + out);
            if (!path[at]) break;
            (*mapped)[out++] = path[at];
            part = at + 1U;
        }
    }
    (*mapped)[out] = 0;
    return true;
}

static wchar_t *xx_win_plain_api_path(const wchar_t *path, wchar_t *stack, size_t stack_count, bool absolute);

/* The path a Win32 call gets for path: a member's name as Windows can store
 * it (xx_io_extract_map_names), then xx_win_plain_api_path. */
static wchar_t *xx_win_api_path(const wchar_t *path, wchar_t *stack, size_t stack_count, bool absolute)
{
    wchar_t *mapped, *result;
    if (!xx_io_extract_map_path(path, &mapped)) return NULL;
    result = xx_win_plain_api_path(mapped ? mapped : path, stack, stack_count, absolute);
    if (mapped) HeapFree(GetProcessHeap(), 0, mapped);
    return result;
}

/* Extended paths must be absolute and use backslashes.  Resolve ordinary
 * relative paths before adding the prefix, without requiring a registry or
 * application-manifest change.  Short file API paths retain their previous
 * Win32 interpretation; directory walks request the absolute form so every
 * ancestor can be checked.  Existing extended/device namespaces are retained. */
static wchar_t *xx_win_plain_api_path(const wchar_t *path, wchar_t *stack, size_t stack_count, bool absolute)
{
    size_t length = 0U, prefix, skip, i;
    DWORD needed, full_length;
    wchar_t *full, *result;
    if (!path || !stack || !stack_count) return NULL;
    while (length < XX_WIN_PATH_LIMIT && path[length]) ++length;
    if (!length || length == XX_WIN_PATH_LIMIT) return NULL;
    if (length >= 4U && path[0] == L'\\' && path[1] == L'\\' && (path[2] == L'?' || path[2] == L'.') && path[3] == L'\\')
        return xx_win_copy_path(path, length, stack, stack_count);
    needed = GetFullPathNameW(path, 0, NULL, NULL);
    if (!needed || needed > XX_WIN_PATH_LIMIT) return NULL;
    full = (wchar_t *)HeapAlloc(GetProcessHeap(), 0, (size_t)needed * sizeof(wchar_t));
    if (!full) return NULL;
    full_length = GetFullPathNameW(path, needed, full, NULL);
    if (!full_length || full_length >= needed) {
        HeapFree(GetProcessHeap(), 0, full);
        return NULL;
    }
    if (full_length < MAX_PATH && length < MAX_PATH && !absolute) {
        HeapFree(GetProcessHeap(), 0, full);
        return xx_win_copy_path(path, length, stack, stack_count);
    }
    for (i = 0U; i < full_length; ++i)
        if (full[i] == L'/') full[i] = L'\\';
    /* CreateDirectory's legacy limit also reserves room for an 8.3 name. */
    if (full_length < MAX_PATH - 12U) {
        result = xx_win_copy_path(full, full_length, stack, stack_count);
        HeapFree(GetProcessHeap(), 0, full);
        return result;
    }
    skip = full[0] == L'\\' && full[1] == L'\\' ? 2U : 0U;
    prefix = skip ? 8U : 4U;
    length = prefix + (size_t)full_length - skip;
    if (length + 1U > XX_WIN_PATH_LIMIT) {
        HeapFree(GetProcessHeap(), 0, full);
        return NULL;
    }
    result = length + 1U <= stack_count ? stack : (wchar_t *)HeapAlloc(GetProcessHeap(), 0, (length + 1U) * sizeof(wchar_t));
    if (result) {
        static const wchar_t local_prefix[] = L"\\\\?\\";
        static const wchar_t unc_prefix[] = L"\\\\?\\UNC\\";
        const wchar_t *text = skip ? unc_prefix : local_prefix;
        for (i = 0U; i < prefix; ++i) result[i] = text[i];
        for (i = skip; i <= full_length; ++i) result[prefix + i - skip] = full[i];
    }
    HeapFree(GetProcessHeap(), 0, full);
    return result;
}

void *xx_io_platform_temp_open(void)
{
    if (!xx_io_policy_mutation_allowed()) return NULL;
    static const wchar_t hex[] = L"0123456789abcdef";
    wchar_t stack_path[MAX_PATH];
    wchar_t api_stack[MAX_PATH];
    wchar_t *path = stack_path;
    DWORD length = GetTempPathW(MAX_PATH, stack_path);
    size_t capacity;
    unsigned int attempt;
    HANDLE result = INVALID_HANDLE_VALUE;
    if (!length) return NULL;
    capacity = (size_t)length + 48U;
    if (capacity > MAX_PATH) {
        if (capacity > 32767U) return NULL;
        path = (wchar_t *)HeapAlloc(GetProcessHeap(), 0, capacity * sizeof(wchar_t));
        if (!path) return NULL;
        length = GetTempPathW((DWORD)capacity, path);
        if (!length || (size_t)length + 48U > capacity) goto cleanup;
    }
    for (attempt = 0U; attempt < 8U; ++attempt) {
        uint8_t random[16];
        size_t at = length, i;
        if (!xx_io_platform_secure_random(random, sizeof(random))) break;
        if (at && path[at - 1U] != L'\\' && path[at - 1U] != L'/') path[at++] = L'\\';
        path[at++] = L'x';
        path[at++] = L'x';
        path[at++] = L'f';
        path[at++] = L'c';
        for (i = 0U; i < sizeof(random); ++i) {
            path[at++] = hex[random[i] >> 4U];
            path[at++] = hex[random[i] & 15U];
        }
        path[at++] = L'.';
        path[at++] = L't';
        path[at++] = L'm';
        path[at++] = L'p';
        path[at] = L'\0';
        {
            wchar_t *api = xx_win_api_path(path, api_stack, MAX_PATH, false);
            if (!api) break;
            result = CreateFileW(api, GENERIC_READ | GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, NULL);
            xx_win_free_path(api, api_stack);
        }
        if (result != INVALID_HANDLE_VALUE) break;
        if (GetLastError() != ERROR_FILE_EXISTS && GetLastError() != ERROR_ALREADY_EXISTS) break;
    }
cleanup:
    if (path != stack_path) HeapFree(GetProcessHeap(), 0, path);
    return result == INVALID_HANDLE_VALUE ? NULL : (void *)result;
}

/* The folder xx_io_platform_temp_open creates its files in. */
bool xx_io_platform_temp_free_space(uint64_t *bytes)
{
    wchar_t stack_path[MAX_PATH];
    wchar_t api_stack[MAX_PATH];
    wchar_t *path = stack_path, *api;
    ULARGE_INTEGER available;
    DWORD length = GetTempPathW(MAX_PATH, stack_path), again;
    bool result = false;
    if (!bytes || !length) return false;
    if (length >= MAX_PATH) {
        /* The required size, terminator included. */
        if (length > 32767U) return false;
        path = (wchar_t *)HeapAlloc(GetProcessHeap(), 0, (size_t)length * sizeof(wchar_t));
        if (!path) return false;
        again = GetTempPathW(length, path);
        if (!again || again >= length) goto cleanup;
    }
    api = xx_win_api_path(path, api_stack, MAX_PATH, false);
    if (!api) goto cleanup;
    if (GetDiskFreeSpaceExW(api, &available, NULL, NULL)) {
        *bytes = (uint64_t)available.QuadPart;
        result = true;
    }
    xx_win_free_path(api, api_stack);
cleanup:
    if (path != stack_path) HeapFree(GetProcessHeap(), 0, path);
    return result;
}

/* A file opened for writing with truncation inside an extraction scope: a
 * link (a reparse point) or a file with other hard links already at api is
 * replaced by a new file, never written through. Returns the creation
 * disposition to use, 0 when that entry cannot be removed. */
static DWORD xx_win_replace_entry(const wchar_t *api, DWORD disposition)
{
    DWORD attributes = GetFileAttributesW(api);
    BY_HANDLE_FILE_INFORMATION info;
    HANDLE handle;
    bool replace = false;
    if (attributes == INVALID_FILE_ATTRIBUTES) return disposition;
    if (attributes & FILE_ATTRIBUTE_REPARSE_POINT) {
        replace = true;
    } else if (!(attributes & FILE_ATTRIBUTE_DIRECTORY)) {
        handle = CreateFileW(api, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, NULL);
        if (handle != INVALID_HANDLE_VALUE) {
            replace = GetFileInformationByHandle(handle, &info) && info.nNumberOfLinks > 1U;
            CloseHandle(handle);
        }
    }
    if (!replace) return disposition;
    if (!((attributes & FILE_ATTRIBUTE_DIRECTORY) ? RemoveDirectoryW(api) : DeleteFileW(api))) {
        xx_io_extract_fail(xx_win_errno(GetLastError()));
        return 0U;
    }
    return CREATE_NEW;
}

void *xx_io_platform_file_open(const char *path, const char *mode)
{
    if (!xx_io_policy_file_open_allowed(mode)) return NULL;
    if (!path || !mode) {
        return NULL;
    }

    DWORD dwDesiredAccess = 0;
    DWORD dwShareMode = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;
    DWORD dwCreationDisposition = 0;
    int append = 0;

    if (xx_win_mode_has_char(mode, 'r')) {
        if (xx_win_mode_has_char(mode, '+')) {
            dwDesiredAccess = GENERIC_READ | GENERIC_WRITE;
        } else {
            dwDesiredAccess = GENERIC_READ;
        }
        dwCreationDisposition = OPEN_EXISTING;
    } else if (xx_win_mode_has_char(mode, 'w')) {
        if (xx_win_mode_has_char(mode, '+')) {
            dwDesiredAccess = GENERIC_READ | GENERIC_WRITE;
        } else {
            dwDesiredAccess = GENERIC_WRITE;
        }
        dwCreationDisposition = xx_win_mode_has_char(mode, 'x') ? CREATE_NEW : CREATE_ALWAYS;
    } else if (xx_win_mode_has_char(mode, 'a')) {
        if (xx_win_mode_has_char(mode, '+')) {
            dwDesiredAccess = GENERIC_READ | GENERIC_WRITE;
        } else {
            dwDesiredAccess = FILE_APPEND_DATA | SYNCHRONIZE;
        }
        dwCreationDisposition = OPEN_ALWAYS;
        append = 1;
    } else {
        return NULL;
    }

    wchar_t text_stack[MAX_PATH], api_stack[MAX_PATH];
    wchar_t *text, *api;
    HANDLE hFile = INVALID_HANDLE_VALUE;
    DWORD error = ERROR_SUCCESS;
    unsigned int attempt;
    /* Retain the legacy ANSI retry used by file_open, including short paths. */
    for (attempt = 0U; attempt < 2U; ++attempt) {
        text = xx_win_codepage_path(path, attempt ? CP_ACP : CP_UTF8, 0, text_stack, MAX_PATH);
        if (!text) continue;
        api = xx_win_api_path(text, api_stack, MAX_PATH, false);
        if (api) {
            DWORD disposition = dwCreationDisposition;
            if (disposition == CREATE_ALWAYS && xx_io_extract_root()) disposition = xx_win_replace_entry(api, disposition);
            if (disposition) {
                DWORD flags_and_attrs = FILE_ATTRIBUTE_NORMAL;
                if (xx_win_mode_has_char(mode, 'S') || !xx_win_mode_has_char(mode, '+')) {
                    flags_and_attrs |= FILE_FLAG_SEQUENTIAL_SCAN;
                }
                hFile = CreateFileW(api, dwDesiredAccess, dwShareMode, NULL, disposition, flags_and_attrs, NULL);
                if (hFile == INVALID_HANDLE_VALUE) {
                    error = GetLastError();
                    if (disposition == CREATE_ALWAYS && error == ERROR_ACCESS_DENIED) {
                        DWORD existing_attrs = GetFileAttributesW(api);
                        if (existing_attrs != INVALID_FILE_ATTRIBUTES && (existing_attrs & (FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM))) {
                            if (SetFileAttributesW(api, FILE_ATTRIBUTE_NORMAL)) {
                                hFile = CreateFileW(api, dwDesiredAccess, dwShareMode, NULL, disposition, flags_and_attrs, NULL);
                                if (hFile == INVALID_HANDLE_VALUE) error = GetLastError();
                                else error = ERROR_SUCCESS;
                            }
                        }
                    }
                }
            }
            xx_win_free_path(api, api_stack);
        }
        xx_win_free_path(text, text_stack);
        if (hFile != INVALID_HANDLE_VALUE) break;
    }
    if (hFile == INVALID_HANDLE_VALUE) {
        if (dwDesiredAccess != GENERIC_READ && error != ERROR_SUCCESS) xx_io_extract_fail(xx_win_errno(error));
        return NULL;
    }
    if (dwDesiredAccess != GENERIC_READ) xx_io_extract_opened();

    if (append) {
        LARGE_INTEGER liZero;
        liZero.QuadPart = 0;
        SetFilePointerEx(hFile, liZero, NULL, FILE_END);
    }

    return (void *)hFile;
}

void *xx_io_platform_file_open_regular_ro(const char *path)
{
    wchar_t text_stack[MAX_PATH], api_stack[MAX_PATH], *text, *api;
    HANDLE handle = INVALID_HANDLE_VALUE;
    BY_HANDLE_FILE_INFORMATION info;
    if (!path || !xx_io_policy_file_open_allowed("rb")) return NULL;
    text = xx_win_utf8_path(path, text_stack, MAX_PATH);
    if (!text) return NULL;
    api = xx_win_api_path(text, api_stack, MAX_PATH, false);
    if (api) {
        handle = CreateFileW(api, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING,
                             FILE_FLAG_OPEN_REPARSE_POINT, NULL);
        xx_win_free_path(api, api_stack);
    }
    xx_win_free_path(text, text_stack);
    if (handle == INVALID_HANDLE_VALUE) return NULL;
    if (GetFileType(handle) == FILE_TYPE_DISK && GetFileInformationByHandle(handle, &info) &&
        !(info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) && info.nNumberOfLinks == 1U)
        return handle;
    CloseHandle(handle);
    return NULL;
}

void *xx_io_platform_file_open_w(const wchar_t *path, const char *mode)
{
    if (!xx_io_policy_file_open_allowed(mode)) return NULL;
    if (!path || !mode) {
        return NULL;
    }

    DWORD dwDesiredAccess = 0;
    DWORD dwShareMode = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;
    DWORD dwCreationDisposition = 0;
    int append = 0;

    if (xx_win_mode_has_char(mode, 'r')) {
        if (xx_win_mode_has_char(mode, '+')) {
            dwDesiredAccess = GENERIC_READ | GENERIC_WRITE;
        } else {
            dwDesiredAccess = GENERIC_READ;
        }
        dwCreationDisposition = OPEN_EXISTING;
    } else if (xx_win_mode_has_char(mode, 'w')) {
        if (xx_win_mode_has_char(mode, '+')) {
            dwDesiredAccess = GENERIC_READ | GENERIC_WRITE;
        } else {
            dwDesiredAccess = GENERIC_WRITE;
        }
        dwCreationDisposition = xx_win_mode_has_char(mode, 'x') ? CREATE_NEW : CREATE_ALWAYS;
    } else if (xx_win_mode_has_char(mode, 'a')) {
        if (xx_win_mode_has_char(mode, '+')) {
            dwDesiredAccess = GENERIC_READ | GENERIC_WRITE;
        } else {
            dwDesiredAccess = FILE_APPEND_DATA | SYNCHRONIZE;
        }
        dwCreationDisposition = OPEN_ALWAYS;
        append = 1;
    } else {
        return NULL;
    }

    wchar_t api_stack[MAX_PATH];
    wchar_t *api = xx_win_api_path(path, api_stack, MAX_PATH, false);
    HANDLE hFile = INVALID_HANDLE_VALUE;
    DWORD error = ERROR_SUCCESS;

    if (api) {
        DWORD disposition = dwCreationDisposition;
        if (disposition == CREATE_ALWAYS && xx_io_extract_root()) disposition = xx_win_replace_entry(api, disposition);
        if (disposition) {
            DWORD flags_and_attrs = FILE_ATTRIBUTE_NORMAL;
            if (xx_win_mode_has_char(mode, 'S') || !xx_win_mode_has_char(mode, '+')) {
                flags_and_attrs |= FILE_FLAG_SEQUENTIAL_SCAN;
            }
            hFile = CreateFileW(api, dwDesiredAccess, dwShareMode, NULL, disposition, flags_and_attrs, NULL);
            if (hFile == INVALID_HANDLE_VALUE) {
                error = GetLastError();
                if (disposition == CREATE_ALWAYS && error == ERROR_ACCESS_DENIED) {
                    DWORD existing_attrs = GetFileAttributesW(api);
                    if (existing_attrs != INVALID_FILE_ATTRIBUTES && (existing_attrs & (FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM))) {
                        if (SetFileAttributesW(api, FILE_ATTRIBUTE_NORMAL)) {
                            hFile = CreateFileW(api, dwDesiredAccess, dwShareMode, NULL, disposition, flags_and_attrs, NULL);
                            if (hFile == INVALID_HANDLE_VALUE) error = GetLastError();
                            else error = ERROR_SUCCESS;
                        }
                    }
                }
            }
        }
        xx_win_free_path(api, api_stack);
    }

    if (hFile == INVALID_HANDLE_VALUE) {
        if (dwDesiredAccess != GENERIC_READ && error != ERROR_SUCCESS) xx_io_extract_fail(xx_win_errno(error));
        return NULL;
    }
    if (dwDesiredAccess != GENERIC_READ) xx_io_extract_opened();

    if (append) {
        LARGE_INTEGER liZero;
        liZero.QuadPart = 0;
        SetFilePointerEx(hFile, liZero, NULL, FILE_END);
    }

    return (void *)hFile;
}

ssize_t xx_io_platform_file_read(void *handle, void *buf, size_t n)
{
    if (!handle || handle == INVALID_HANDLE_VALUE || !buf) {
        return -1;
    }
    if (n == 0) {
        return 0;
    }

    DWORD bytes_to_read = (n > 0x7FFFFFFF) ? 0x7FFFFFFF : (DWORD)n;
    DWORD bytes_read = 0;

    if (!ReadFile((HANDLE)handle, buf, bytes_to_read, &bytes_read, NULL)) {
        DWORD err = GetLastError();
        if (err == ERROR_HANDLE_EOF) {
            return 0;
        }
        return -1;
    }

    return (ssize_t)bytes_read;
}

ssize_t xx_io_platform_file_read_at(void *handle, void *buf, size_t n, int64_t offset)
{
    OVERLAPPED at;
    DWORD count = 0;
    if (!handle || handle == INVALID_HANDLE_VALUE || !buf || offset < 0) return -1;
    if (n > 0x7FFFFFFFU) n = 0x7FFFFFFFU;
    at.Internal = 0;
    at.InternalHigh = 0;
    at.Offset = (DWORD)((uint64_t)offset & 0xFFFFFFFFU);
    at.OffsetHigh = (DWORD)((uint64_t)offset >> 32);
    at.hEvent = NULL;
    /* The handles are synchronous: the offset applies to this call alone. */
    if (!ReadFile((HANDLE)handle, buf, (DWORD)n, &count, &at)) return GetLastError() == ERROR_HANDLE_EOF ? 0 : -1;
    return (ssize_t)count;
}

bool xx_io_platform_file_is_regular(void *handle)
{
    return handle && handle != INVALID_HANDLE_VALUE && GetFileType((HANDLE)handle) == FILE_TYPE_DISK;
}

ssize_t xx_io_platform_file_write(void *handle, const void *buf, size_t n)
{
    if (!xx_io_policy_mutation_allowed()) return -1;
    if (!handle || handle == INVALID_HANDLE_VALUE || !buf) {
        return -1;
    }
    if (n == 0) {
        return 0;
    }

    DWORD bytes_to_write = (n > 0x7FFFFFFF) ? 0x7FFFFFFF : (DWORD)n;
    DWORD bytes_written = 0;

    if (!WriteFile((HANDLE)handle, buf, bytes_to_write, &bytes_written, NULL)) {
        xx_io_extract_fail(xx_win_errno(GetLastError()));
        return -1;
    }

    return (ssize_t)bytes_written;
}

int xx_io_platform_file_seek(void *handle, long off, int whence)
{
    return xx_io_platform_file_seek64(handle, (int64_t)off, whence);
}

int xx_io_platform_file_seek64(void *handle, int64_t off, int whence)
{
    if (!handle || handle == INVALID_HANDLE_VALUE) {
        return -1;
    }

    int64_t base;
    switch (whence) {
        case SEEK_SET: base = 0; break;
        case SEEK_CUR: base = xx_io_platform_file_tell(handle); break;
        case SEEK_END: base = xx_io_platform_file_size(handle); break;
        default: return -1;
    }

    if (base < 0 || off < -base || off > INT64_MAX - base) {
        return -1;
    }

    LARGE_INTEGER liOffset;
    liOffset.QuadPart = base + off;
    LARGE_INTEGER liNewPos;

    if (!SetFilePointerEx((HANDLE)handle, liOffset, &liNewPos, FILE_BEGIN)) {
        return -1;
    }

    return 0;
}

int64_t xx_io_platform_file_tell(void *handle)
{
    LARGE_INTEGER zero;
    LARGE_INTEGER pos;
    if (!handle || handle == INVALID_HANDLE_VALUE) {
        return -1;
    }
    zero.QuadPart = 0;
    if (!SetFilePointerEx((HANDLE)handle, zero, &pos, FILE_CURRENT)) {
        return -1;
    }
    return (int64_t)pos.QuadPart;
}

int xx_io_platform_file_close(void *handle)
{
    DWORD close_error = ERROR_SUCCESS;
    BOOL closed;
    if (!handle || handle == INVALID_HANDLE_VALUE) {
        return -1;
    }

    closed = CloseHandle((HANDLE)handle);
    if (!closed) close_error = GetLastError();
    if (closed) return 0;
    xx_io_extract_fail(xx_win_errno(close_error));
    return -1;
}

int64_t xx_io_platform_file_size(void *handle)
{
    if (!handle || handle == INVALID_HANDLE_VALUE) {
        return -1;
    }

    LARGE_INTEGER liSize;
    if (!GetFileSizeEx((HANDLE)handle, &liSize)) {
        return -1;
    }

    return (int64_t)liSize.QuadPart;
}

int64_t xx_io_platform_file_size_read_only(void *handle)
{
    return xx_io_platform_file_size(handle);
}

bool xx_io_platform_file_can_resize(void *handle, const char *mode)
{
    BY_HANDLE_FILE_INFORMATION info;
    bool writable;
    if (!handle || handle == INVALID_HANDLE_VALUE || !mode) return false;
    /* Pure append handles have FILE_APPEND_DATA, not the FILE_WRITE_DATA
     * access needed to set EOF. The existing a+ mode uses GENERIC_WRITE. */
    writable = xx_win_mode_has_char(mode, '+') || mode[0] == 'w';
    return writable && GetFileType((HANDLE)handle) == FILE_TYPE_DISK && GetFileInformationByHandle((HANDLE)handle, &info) &&
           !(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY);
}

int xx_io_platform_file_resize(void *handle, int64_t new_size)
{
    LARGE_INTEGER liOffset, liSavedPos, liDummy;
    if (!handle || handle == INVALID_HANDLE_VALUE || new_size < 0) {
        SetLastError(!handle || handle == INVALID_HANDLE_VALUE ? ERROR_INVALID_HANDLE : ERROR_INVALID_PARAMETER);
        xx_io_extract_fail(!handle || handle == INVALID_HANDLE_VALUE ? EBADF : EINVAL);
        return -1;
    }
    if (!xx_io_policy_mutation_allowed()) return -1;
    {
        /* Resolve the Vista API at run time to retain Windows XP support.
         * These local ABI declarations also work with pre-Vista SDK targets. */
        typedef struct xx_win_end_of_file_info {
            LARGE_INTEGER EndOfFile;
        } xx_win_end_of_file_info;
        typedef BOOL(WINAPI * xx_win_set_file_info_fn)(HANDLE, int, LPVOID, DWORD);
        HMODULE module = GetModuleHandleW(L"kernel32.dll");
        xx_win_set_file_info_fn set_info = module ? (xx_win_set_file_info_fn)(void (*)(void))GetProcAddress(module, "SetFileInformationByHandle") : NULL;
        if (set_info) {
            xx_win_end_of_file_info info;
            info.EndOfFile.QuadPart = new_size;
            /* FileEndOfFileInfo = 6. This never moves the handle's cursor,
             * including a cursor beyond the resulting EOF. */
            if (!set_info((HANDLE)handle, 6, &info, sizeof(info))) {
                xx_io_extract_fail(xx_win_errno(GetLastError()));
                return -1;
            }
            return 0;
        }
    }

    /* Legacy fallback when SetFileInformationByHandle is unavailable. */
    liOffset.QuadPart = 0;
    if (!SetFilePointerEx((HANDLE)handle, liOffset, &liSavedPos, FILE_CURRENT)) {
        xx_io_extract_fail(xx_win_errno(GetLastError()));
        return -1;
    }

    liOffset.QuadPart = new_size;
    if (!SetFilePointerEx((HANDLE)handle, liOffset, &liDummy, FILE_BEGIN) || !SetEndOfFile((HANDLE)handle)) {
        xx_io_extract_fail(xx_win_errno(GetLastError()));
        (void)SetFilePointerEx((HANDLE)handle, liSavedPos, &liDummy, FILE_BEGIN);
        return -1;
    }

    if (!SetFilePointerEx((HANDLE)handle, liSavedPos, &liDummy, FILE_BEGIN)) {
        xx_io_extract_fail(xx_win_errno(GetLastError()));
        return -1;
    }
    return 0;
}

bool xx_io_platform_file_exists_w(const wchar_t *path)
{
    wchar_t stack[MAX_PATH];
    wchar_t *api = xx_win_api_path(path, stack, MAX_PATH, false);
    bool result = api && GetFileAttributesW(api) != INVALID_FILE_ATTRIBUTES;
    xx_win_free_path(api, stack);
    return result;
}

bool xx_io_platform_file_exists_a(const char *path)
{
    wchar_t stack[MAX_PATH];
    wchar_t *wide = xx_win_utf8_path(path, stack, sizeof(stack) / sizeof(stack[0]));
    bool result = wide && xx_io_platform_file_exists_w(wide);
    xx_win_free_path(wide, stack);
    return result;
}

bool xx_io_platform_file_remove_w(const wchar_t *path)
{
    if (!xx_io_policy_mutation_allowed()) return false;
    wchar_t stack[MAX_PATH];
    wchar_t *api = xx_win_api_path(path, stack, MAX_PATH, false);
    bool result = api && DeleteFileW(api) != 0;
    if (!result && api) {
        DWORD attrs = GetFileAttributesW(api);
        if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0U && (attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0U) {
            result = RemoveDirectoryW(api) != 0;
        }
    }
    xx_win_free_path(api, stack);
    return result;
}

bool xx_io_platform_file_remove_a(const char *path)
{
    wchar_t stack[MAX_PATH];
    wchar_t *wide = xx_win_utf8_path(path, stack, sizeof(stack) / sizeof(stack[0]));
    bool result = wide && xx_io_platform_file_remove_w(wide);
    xx_win_free_path(wide, stack);
    return result;
}

bool xx_io_platform_file_replace_w(const wchar_t *source, const wchar_t *destination, bool overwrite)
{
    if (!xx_io_policy_mutation_allowed()) return false;
    DWORD flags = 0;
    wchar_t source_stack[MAX_PATH], destination_stack[MAX_PATH];
    wchar_t *source_api = xx_win_api_path(source, source_stack, MAX_PATH, false);
    wchar_t *destination_api = xx_win_api_path(destination, destination_stack, MAX_PATH, false);
    bool result;
    if (overwrite) flags |= MOVEFILE_REPLACE_EXISTING;
    result = source_api && destination_api && MoveFileExW(source_api, destination_api, flags) != 0;
    if (!result && source_api && destination_api) xx_io_extract_fail(xx_win_errno(GetLastError()));
    xx_win_free_path(source_api, source_stack);
    xx_win_free_path(destination_api, destination_stack);
    return result;
}

bool xx_io_platform_file_replace_a(const char *source, const char *destination, bool overwrite)
{
    wchar_t source_stack[MAX_PATH], destination_stack[MAX_PATH];
    wchar_t *source_wide = xx_win_utf8_path(source, source_stack, sizeof(source_stack) / sizeof(source_stack[0]));
    wchar_t *destination_wide = xx_win_utf8_path(destination, destination_stack, sizeof(destination_stack) / sizeof(destination_stack[0]));
    bool result = source_wide && destination_wide && xx_io_platform_file_replace_w(source_wide, destination_wide, overwrite);
    xx_win_free_path(source_wide, source_stack);
    xx_win_free_path(destination_wide, destination_stack);
    return result;
}

static bool xx_win_symlink_target_is_dir(const wchar_t *link_wide, const wchar_t *target_w)
{
    size_t tlen = 0U, plen = 0U, sep = 0U, i;
    wchar_t *joined = NULL;
    wchar_t api_stack[MAX_PATH];
    wchar_t *api = NULL;
    DWORD attrs;
    while (target_w[tlen]) ++tlen;
    if (tlen == 0U) return false;
    if (target_w[tlen - 1U] == L'\\') return true;
    if ((tlen == 1U && target_w[0] == L'.') || (tlen == 2U && target_w[0] == L'.' && target_w[1] == L'.')) return true;
    if (tlen >= 2U && target_w[tlen - 2U] == L'\\' && target_w[tlen - 1U] == L'.') return true;
    if (tlen >= 3U && target_w[tlen - 3U] == L'\\' && target_w[tlen - 2U] == L'.' && target_w[tlen - 1U] == L'.') return true;
    while (link_wide[plen]) {
        if (link_wide[plen] == L'\\' || link_wide[plen] == L'/') sep = plen + 1U;
        ++plen;
    }
    joined = (wchar_t *)HeapAlloc(GetProcessHeap(), 0, (sep + tlen + 1U) * sizeof(wchar_t));
    if (!joined) return false;
    for (i = 0U; i < sep; ++i) joined[i] = link_wide[i];
    for (i = 0U; i <= tlen; ++i) joined[sep + i] = target_w[i];
    api = xx_win_api_path(joined, api_stack, MAX_PATH, false);
    attrs = api ? GetFileAttributesW(api) : INVALID_FILE_ATTRIBUTES;
    xx_win_free_path(api, api_stack);
    HeapFree(GetProcessHeap(), 0, joined);
    return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0U;
}

bool xx_io_platform_symlink_create_a(const char *path, const char *target, int *error_out)
{
    wchar_t path_stack[MAX_PATH], target_stack[MAX_PATH], api_stack[MAX_PATH];
    wchar_t *path_wide, *target_wide, *api = NULL;
    DWORD flags = 0x2U; /* SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE */
    BOOLEAN ok;
    size_t i;
    if (error_out) *error_out = 0;
    if (!xx_io_policy_mutation_allowed()) {
        if (error_out) *error_out = EACCES;
        return false;
    }
    if (!path || !path[0] || !target || !target[0]) {
        if (error_out) *error_out = EINVAL;
        return false;
    }
    path_wide = xx_win_utf8_path(path, path_stack, MAX_PATH);
    target_wide = xx_win_utf8_path(target, target_stack, MAX_PATH);
    if (path_wide) api = xx_win_api_path(path_wide, api_stack, MAX_PATH, false);
    if (!path_wide || !target_wide || !api) {
        if (error_out) *error_out = ENOMEM;
        xx_win_free_path(api, api_stack);
        xx_win_free_path(target_wide, target_stack);
        xx_win_free_path(path_wide, path_stack);
        return false;
    }
    for (i = 0U; target_wide[i]; ++i) {
        if (target_wide[i] == L'/') target_wide[i] = L'\\';
    }
    if (xx_win_symlink_target_is_dir(path_wide, target_wide)) flags |= SYMBOLIC_LINK_FLAG_DIRECTORY;
    ok = CreateSymbolicLinkW(api, target_wide, flags);
    if (!ok && GetLastError() == ERROR_INVALID_PARAMETER && (flags & 0x2U) != 0U) {
        ok = CreateSymbolicLinkW(api, target_wide, flags & ~0x2U);
    }
    if (!ok) {
        if (error_out) *error_out = xx_win_errno(GetLastError());
    } else {
        xx_io_extract_opened();
    }
    xx_win_free_path(api, api_stack);
    xx_win_free_path(target_wide, target_stack);
    xx_win_free_path(path_wide, path_stack);
    return ok != 0;
}

/* Returns the filesystem root's end, including its trailing separator when
 * present. Never split a UNC server/share or an extended prefix as directories. */
static size_t xx_win_root_length(const wchar_t *path)
{
    size_t at = 0U, component;
    bool unc = false;
    if (path[0] == L'\\' && path[1] == L'\\') {
        if (path[2] == L'.' && path[3] == L'\\') return 0U;
        if (path[2] == L'?' && path[3] == L'\\') {
            at = 4U;
            if ((path[at] == L'U' || path[at] == L'u') && (path[at + 1U] == L'N' || path[at + 1U] == L'n') && (path[at + 2U] == L'C' || path[at + 2U] == L'c') &&
                path[at + 3U] == L'\\') {
                at += 4U;
                unc = true;
            } else if (path[at] == L'V' && path[at + 1U] == L'o' && path[at + 2U] == L'l' && path[at + 3U] == L'u' && path[at + 4U] == L'm' && path[at + 5U] == L'e' &&
                       path[at + 6U] == L'{') {
                while (path[at] && path[at] != L'\\') ++at;
                return path[at] == L'\\' ? at + 1U : 0U;
            }
        } else {
            at = 2U;
            unc = true;
        }
    }
    if (!unc) {
        if (!((path[at] >= L'A' && path[at] <= L'Z') || (path[at] >= L'a' && path[at] <= L'z')) || path[at + 1U] != L':' || path[at + 2U] != L'\\') return 0U;
        return at + 3U;
    }
    for (component = 0U; component < 2U; ++component) {
        size_t begin = at;
        while (path[at] && path[at] != L'\\') ++at;
        if (at == begin) return 0U;
        if (component == 0U && !path[at]) return 0U;
        if (path[at] == L'\\') ++at;
    }
    return at;
}

static bool xx_win_directory_attributes_ok(DWORD attributes)
{
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0U && (attributes & FILE_ATTRIBUTE_REPARSE_POINT) == 0U;
}

static bool xx_win_check_root(const wchar_t *path)
{
    DWORD attributes = GetFileAttributesW(path);
    HANDLE handle;
    BY_HANDLE_FILE_INFORMATION info;
    bool result;
    if (attributes != INVALID_FILE_ATTRIBUTES) return xx_win_directory_attributes_ok(attributes);
    /* GetFileAttributes cannot always inspect a UNC share root. Query its
     * directory handle without following a reparse point instead. */
    handle = CreateFileW(path, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
                         FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    if (handle == INVALID_HANDLE_VALUE) return false;
    result = GetFileInformationByHandle(handle, &info) != 0 && xx_win_directory_attributes_ok(info.dwFileAttributes);
    CloseHandle(handle);
    return result;
}

/* One folder of a path: made, or there already. follow: the folder may be a
 * reparse point that leads to one (a part of the extraction root). */
static bool xx_win_ensure_directory(const wchar_t *path, bool follow, bool *made)
{
    DWORD attributes = GetFileAttributesW(path), error = ERROR_SUCCESS;
    *made = false;
    if (attributes == INVALID_FILE_ATTRIBUTES) {
        if (CreateDirectoryW(path, NULL)) {
            *made = true;
        } else if ((error = GetLastError()) != ERROR_ALREADY_EXISTS) {
            xx_io_extract_fail(xx_win_errno(error));
            return false;
        }
        attributes = GetFileAttributesW(path);
        if (attributes == INVALID_FILE_ATTRIBUTES) error = GetLastError();
    }
    if (follow ? attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0U : xx_win_directory_attributes_ok(attributes)) return true;
    xx_io_extract_fail(attributes == INVALID_FILE_ATTRIBUTES ? xx_win_errno(error) : (attributes & FILE_ATTRIBUTE_REPARSE_POINT) ? ELOOP : ENOTDIR);
    return false;
}

/* Where an API path's own text starts without its extended prefix:
 * \\?\C:\x is C:\x, and \\?\UNC\srv\x is \\srv\x, both from "C" or "srv". */
static size_t xx_win_plain_start(const wchar_t *path)
{
    if (path[0] == L'\\' && path[1] == L'\\' && path[2] == L'?' && path[3] == L'\\') {
        if ((path[4] == L'U' || path[4] == L'u') && (path[5] == L'N' || path[5] == L'n') && (path[6] == L'C' || path[6] == L'c') && path[7] == L'\\') return 8U;
        return 4U;
    }
    return path[0] == L'\\' && path[1] == L'\\' ? 2U : 0U;
}

/* How much of temp, an absolute API path, is the extraction root (see
 * xx_io_extract_begin), ending at a separator or at its end; 0 outside a
 * scope or below another folder. */
static size_t xx_win_root_part(const wchar_t *temp)
{
    const char *root = xx_io_extract_root();
    wchar_t text_stack[MAX_PATH], api_stack[MAX_PATH];
    wchar_t *text, *api = NULL;
    size_t result = 0U, length = 0U, a, b, i = 0U;
    if (!root) return 0U;
    text = xx_win_utf8_path(root, text_stack, MAX_PATH);
    if (text) api = xx_win_api_path(text, api_stack, MAX_PATH, true);
    if (api) {
        while (api[length]) ++length;
        while (length > 1U && (api[length - 1U] == L'\\' || api[length - 1U] == L'/')) --length;
        a = xx_win_plain_start(temp);
        b = xx_win_plain_start(api);
        while (b + i < length && temp[a + i] &&
               (temp[a + i] == api[b + i] || ((temp[a + i] == L'\\' || temp[a + i] == L'/') && (api[b + i] == L'\\' || api[b + i] == L'/'))))
            ++i;
        if (b < length && b + i == length && (!temp[a + i] || temp[a + i] == L'\\' || temp[a + i] == L'/')) result = a + i;
    }
    xx_win_free_path(api, api_stack);
    xx_win_free_path(text, text_stack);
    return result;
}

bool xx_io_platform_create_dirs_w(const wchar_t *path, bool is_dir)
{
    if (!xx_io_policy_mutation_allowed()) return false;
    wchar_t stack[MAX_PATH];
    wchar_t *temp = xx_win_api_path(path, stack, MAX_PATH, true);
    size_t root, length = 0U, i, start, link_part, end;
    /* Reparse points are refused only below an extraction root; outside a
     * scope the path is the caller's own and they are followed (as on POSIX). */
    bool scoped = xx_io_extract_root() != NULL;
    bool result = false, made;
    /* made_at[i]: this call made the folder that ends at i. */
    unsigned char *made_at = NULL;
    wchar_t saved;
    if (!temp) return false;
    while (temp[length]) ++length;
    root = xx_win_root_length(temp);
    if (!root || root > length) goto cleanup;
    /* A component longer than the 255 units NTFS and FAT take fails here,
     * before a folder is made that would be left behind empty. */
    for (start = i = root; i <= length; ++i) {
        if (i == length || temp[i] == L'/' || temp[i] == L'\\') {
            if (i - start > 255U) {
                xx_io_extract_fail(ENAMETOOLONG);
                goto cleanup;
            }
            start = i + 1U;
        }
    }
    if (!is_dir) {
        size_t last_sep = 0U;
        for (i = root; i < length; ++i) {
            if (temp[i] == L'/' || temp[i] == L'\\') last_sep = i;
        }
        if (last_sep <= root) {
            saved = temp[root];
            temp[root] = L'\0';
            result = xx_win_check_root(temp);
            temp[root] = saved;
            goto cleanup;
        }
        saved = temp[last_sep];
        temp[last_sep] = L'\0';
        DWORD attrs = GetFileAttributesW(temp);
        temp[last_sep] = saved;
        if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) && !(attrs & FILE_ATTRIBUTE_REPARSE_POINT)) {
            result = true;
            goto cleanup;
        }
    }
    made_at = (unsigned char *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, length + 1U);
    if (!made_at) goto cleanup;
    link_part = xx_win_root_part(temp);
    saved = temp[root];
    temp[root] = L'\0';
    result = xx_win_check_root(temp);
    temp[root] = saved;
    if (!result) goto cleanup;
    end = length;
    for (i = root; i < length; ++i) {
        if (temp[i] == L'/' || temp[i] == L'\\') {
            saved = temp[i];
            temp[i] = L'\0';
            result = xx_win_ensure_directory(temp, !scoped || i <= link_part, &made);
            made_at[i] = made;
            temp[i] = saved;
            if (!result) {
                end = i;
                break;
            }
        }
    }
    if (result && is_dir && length > root && temp[length - 1U] != L'\\') {
        result = xx_win_ensure_directory(temp, !scoped || length <= link_part, &made);
        made_at[length] = made;
    }
    if (!result) {
        /* The folders made for a path that then failed, deepest first. */
        for (i = end + 1U; i-- > root;) {
            if (!made_at[i]) continue;
            saved = temp[i];
            temp[i] = L'\0';
            (void)RemoveDirectoryW(temp);
            temp[i] = saved;
        }
    }
cleanup:
    if (made_at) HeapFree(GetProcessHeap(), 0, made_at);
    xx_win_free_path(temp, stack);
    return result;
}

bool xx_io_platform_create_dirs_a(const char *path, bool is_dir)
{
    wchar_t stack[MAX_PATH];
    wchar_t *wide = xx_win_utf8_path(path, stack, MAX_PATH);
    bool result = wide && xx_io_platform_create_dirs_w(wide, is_dir);
    xx_win_free_path(wide, stack);
    return result;
}

bool xx_io_platform_apply_dos_time_and_attrs_w(const wchar_t *path, uint16_t dos_date, uint16_t dos_time, uint32_t attrs)
{
    if (!xx_io_policy_mutation_allowed()) return false;
    wchar_t stack[MAX_PATH];
    wchar_t *api = xx_win_api_path(path, stack, MAX_PATH, false);
    if (!api) return false;

    if (dos_date != 0 || dos_time != 0) {
        FILETIME ftLocal, ftUtc;
        if (DosDateTimeToFileTime((WORD)dos_date, (WORD)dos_time, &ftLocal)) {
            if (LocalFileTimeToFileTime(&ftLocal, &ftUtc)) {
                DWORD flags = FILE_ATTRIBUTE_NORMAL;
                DWORD attr_existing = GetFileAttributesW(api);
                if (attr_existing != INVALID_FILE_ATTRIBUTES && (attr_existing & FILE_ATTRIBUTE_DIRECTORY)) {
                    flags = FILE_FLAG_BACKUP_SEMANTICS;
                }
                HANDLE h = CreateFileW(api, FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, flags, NULL);
                if (h != INVALID_HANDLE_VALUE) {
                    SetFileTime(h, NULL, NULL, &ftUtc);
                    CloseHandle(h);
                }
            }
        }
    }

    if (attrs != 0) {
        DWORD win_attrs = attrs & 0x3F; /* Archive, Read-Only, Hidden, System */
        if (win_attrs) {
            SetFileAttributesW(api, win_attrs);
        }
    }

    xx_win_free_path(api, stack);
    return true;
}

bool xx_io_platform_apply_dos_time_and_attrs_a(const char *path, uint16_t dos_date, uint16_t dos_time, uint32_t attrs)
{
    wchar_t stack[MAX_PATH];
    wchar_t *wide = xx_win_utf8_path(path, stack, MAX_PATH);
    bool result = wide && xx_io_platform_apply_dos_time_and_attrs_w(wide, dos_date, dos_time, attrs);
    xx_win_free_path(wide, stack);
    return result;
}

/* --- Path safety and entropy, shared by the archive readers --------------- */

/* The reserved device names. Creating one of these opens the device rather
 * than a file, so a reader must refuse the name before extracting. Lifted out
 * of xx_zip.c and xx_rar.c, which carried byte-identical copies. */
static wchar_t xx_io_ascii_upper(wchar_t value)
{
    return value >= L'a' && value <= L'z' ? value - (L'a' - L'A') : value;
}

bool xx_io_platform_wsegment_is_reserved(const wchar_t *segment, size_t length)
{
    size_t base = 0;
    wchar_t a, b, c;
    while (base < length && segment[base] != L'.') ++base;
    if (base < 3U) return false;
    a = xx_io_ascii_upper(segment[0]);
    b = xx_io_ascii_upper(segment[1]);
    c = xx_io_ascii_upper(segment[2]);
    if (base == 3U && ((a == L'C' && b == L'O' && c == L'N') || (a == L'P' && b == L'R' && c == L'N') || (a == L'A' && b == L'U' && c == L'X') ||
                       (a == L'N' && b == L'U' && c == L'L')))
        return true;
    if (base == 4U && ((a == L'C' && b == L'O' && c == L'M') || (a == L'L' && b == L'P' && c == L'T')) &&
        ((segment[3] >= L'1' && segment[3] <= L'9') || segment[3] == 0x00b9 || segment[3] == 0x00b2 || segment[3] == 0x00b3))
        return true;
    if (base == 6U && ((a == L'C' && b == L'O' && c == L'N' && xx_io_ascii_upper(segment[3]) == L'I' && xx_io_ascii_upper(segment[4]) == L'N' && segment[5] == L'$') ||
                       (a == L'C' && b == L'L' && c == L'O' && xx_io_ascii_upper(segment[3]) == L'C' && xx_io_ascii_upper(segment[4]) == L'K' && segment[5] == L'$')))
        return true;
    if (base == 7U && a == L'C' && b == L'O' && c == L'N' && xx_io_ascii_upper(segment[3]) == L'O' && xx_io_ascii_upper(segment[4]) == L'U' &&
        xx_io_ascii_upper(segment[5]) == L'T' && segment[6] == L'$')
        return true;
    return false;
}

bool xx_io_platform_secure_random(uint8_t *output, size_t size)
{
    if (!output) {
        return false;
    }
    if (size == 0U) {
        return true;
    }
    {
        typedef LONG(WINAPI * xx_bcrypt_gen_random_fn)(void *, unsigned char *, ULONG, ULONG);
        HMODULE module = LoadLibraryW(L"bcrypt.dll");
        xx_bcrypt_gen_random_fn generate;
        size_t offset = 0U;
        bool success = true;
        if (!module) {
            return false;
        }
        generate = (xx_bcrypt_gen_random_fn)(void (*)(void))GetProcAddress(module, "BCryptGenRandom");
        if (!generate) {
            FreeLibrary(module);
            return false;
        }
        while (offset < size) {
            size_t remaining = size - offset;
            ULONG amount = remaining > (size_t)ULONG_MAX ? ULONG_MAX : (ULONG)remaining;
            /* BCRYPT_USE_SYSTEM_PREFERRED_RNG */
            if (generate(NULL, output + offset, amount, 0x00000002UL) < 0) {
                success = false;
                break;
            }
            offset += (size_t)amount;
        }
        FreeLibrary(module);
        return success;
    }
}

wchar_t xx_io_platform_wseparator(void)
{
    return L'\\';
}

/* Process-memory operations live in xx_io_process.c, which includes the native
 * xx_io_process_windows.inc implementation. Keep one definition per hook. */

#endif /* _WIN32 */
