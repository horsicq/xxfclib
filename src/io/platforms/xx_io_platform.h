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
 * @file xx_io_platform.h
 * @brief Internal platform abstraction interface for file I/O operations.
 */

#ifndef XX_IO_PLATFORM_H
#define XX_IO_PLATFORM_H

#include "xxfclib/io/xx_io.h"

#include <stdbool.h>
#include <stdint.h>
#include <wchar.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Open file handle on host platform.
 */
void *xx_io_platform_file_open(const char *path, const char *mode);
void *xx_io_platform_file_open_w(const wchar_t *path, const char *mode);
/* Open an ordinary file for reading without following a final link. */
void *xx_io_platform_file_open_regular_ro(const char *path);
void *xx_io_platform_temp_open(void);
/** Free bytes for the caller on the temporary folder's volume. */
bool xx_io_platform_temp_free_space(uint64_t *bytes);

/**
 * @brief Read bytes from platform file handle.
 */
ssize_t xx_io_platform_file_read(void *handle, void *buf, size_t n);

/**
 * @brief Read at an absolute offset, for read-only handles of regular files.
 *
 * Bypasses the stream's own buffer; the handle's position is unspecified
 * afterwards. Returns 0 at EOF and -1 on failure.
 */
ssize_t xx_io_platform_file_read_at(void *handle, void *buf, size_t n, int64_t offset);
/** Whether read_at applies: a seekable regular file. */
bool xx_io_platform_file_is_regular(void *handle);

/**
 * @brief Write bytes to platform file handle.
 */
ssize_t xx_io_platform_file_write(void *handle, const void *buf, size_t n);

/**
 * @brief Reposition file pointer on platform file handle.
 */
int xx_io_platform_file_seek(void *handle, long off, int whence);
int xx_io_platform_file_seek64(void *handle, int64_t off, int whence);
int64_t xx_io_platform_file_tell(void *handle);

/**
 * @brief Close platform file handle.
 */
int xx_io_platform_file_close(void *handle);

/**
 * @brief Get total file size in bytes from platform file handle.
 */
int64_t xx_io_platform_file_size(void *handle);

/* A read-only stream cannot have buffered writes waiting to extend the file,
 * so its platform may obtain the size without seeking. Only use this for
 * handles opened with mode 'r' and no '+'. */
int64_t xx_io_platform_file_size_read_only(void *handle);

/* Optional directory-relative, read-only access for batches of small regular
 * files. Native descriptors avoid allocating a FILE and a device per entry.
 * Handles are opaque to callers; -1 means unavailable or failed. Platforms
 * without this path return -1 from read_directory_open so callers can retain
 * their ordinary file-device fallback. Both opens enforce the read policy.
 * read_regular_at follows symlinks but accepts only a regular file, returning
 * its nonnegative size. The caller owns text allocation and closes every
 * successful directory or file handle with close_descriptor. */
intptr_t xx_io_platform_read_directory_open(const char *path);
intptr_t xx_io_platform_read_regular_at(intptr_t directory, const char *name, int64_t *size);
ssize_t xx_io_platform_read_descriptor(intptr_t handle, void *buf, size_t n);
int xx_io_platform_close_descriptor(intptr_t handle);

/* Resize is available only for writable, whole regular files. The operation
 * keeps the file position, including a position beyond the resulting EOF. */
bool xx_io_platform_file_can_resize(void *handle, const char *mode);
int xx_io_platform_file_resize(void *handle, int64_t new_size);

bool xx_io_platform_file_exists_a(const char *path);
bool xx_io_platform_file_exists_w(const wchar_t *path);
bool xx_io_platform_file_remove_a(const char *path);
bool xx_io_platform_file_remove_w(const wchar_t *path);
bool xx_io_platform_file_replace_a(const char *source, const char *destination, bool overwrite);
bool xx_io_platform_file_replace_w(const wchar_t *source, const wchar_t *destination, bool overwrite);
bool xx_io_platform_symlink_create_a(const char *path, const char *target, int *error_out);

/**
 * @brief Recursively create parent directories on host platform (wide string).
 */
bool xx_io_platform_create_dirs_w(const wchar_t *path, bool is_dir);

/**
 * @brief Recursively create parent directories on host platform (UTF-8 string).
 */
bool xx_io_platform_create_dirs_a(const char *path, bool is_dir);

/**
 * @brief Apply DOS date, time, and external attributes on host platform (wide string).
 */
bool xx_io_platform_apply_dos_time_and_attrs_w(const wchar_t *path, uint16_t dos_date, uint16_t dos_time, uint32_t attrs);

/**
 * @brief Apply DOS date, time, and external attributes on host platform (UTF-8 string).
 */
bool xx_io_platform_apply_dos_time_and_attrs_a(const char *path, uint16_t dos_date, uint16_t dos_time, uint32_t attrs);

/**
 * @brief Fill @p output with @p size cryptographically secure random bytes.
 *
 * Windows goes through BCryptGenRandom, resolved at run time so the CRT-free
 * target keeps its single kernel32 import; POSIX reads /dev/urandom.
 *
 * @return false if no entropy source was available or the read fell short.
 */
bool xx_io_platform_secure_random(uint8_t *output, size_t size);

/**
 * @brief Open another process's address space for reading and writing.
 *
 * @p pid is the target process id, or 0 for the current process (which lets
 * the device be exercised without a child). Linux opens /proc/<pid>/mem,
 * macOS obtains a Mach task port, and Windows opens a process with VM rights.
 * Reads and writes address memory directly (the offset is an absolute
 * address), so there is no meaningful total size.
 *
 * @return An opaque handle, or NULL on failure.
 */
void *xx_io_platform_process_open(uint64_t pid);

/** Open with explicit read (1), write (2), or combined (3) access. */
void *xx_io_platform_process_open_ex(uint64_t pid, unsigned access);

/* Process-only allocation/error hooks keep xx_io_process.c usable without
 * the filesystem, format engines or CRT-dependent Windows allocation. */
void *xx_io_platform_process_alloc(size_t size); /* Zero-filled. */
void xx_io_platform_process_free(void *pointer);
void xx_io_platform_process_set_error(int error); /* errno / Win32 LastError. */

/** Read @p n bytes at absolute address @p addr. Returns bytes read, or -1. */
ssize_t xx_io_platform_process_read(void *handle, uint64_t addr, void *buf, size_t n);

/** Write @p n bytes at absolute address @p addr. Returns bytes written, or -1. */
ssize_t xx_io_platform_process_write(void *handle, uint64_t addr, const void *buf, size_t n);

/** Release the handle from xx_io_platform_process_open. */
int xx_io_platform_process_close(void *handle);

/**
 * @brief Adopt a caller-supplied native process handle for the process device.
 *
 * @p native is a Windows process HANDLE, a macOS task port cast through
 * uintptr_t, or a Linux descriptor for the target's memory (such as an open
 * /proc/<pid>/mem), passed as (void*)(intptr_t)fd. Returns the internal handle the process read/write/close
 * hooks expect, or NULL if @p native is not usable. The returned handle refers
 * to the same OS object; the caller keeps ownership.
 */
void *xx_io_platform_process_adopt(void *native);

/**
 * @brief The directory separator this platform writes, as a wide character.
 *
 * L'\' on Windows and L'/' elsewhere. The archive readers build extraction
 * paths in UTF-16 and each carried its own #if to pick the separator and to
 * rewrite the foreign one; they call this instead.
 */
wchar_t xx_io_platform_wseparator(void);

/**
 * @brief True when a path segment names a reserved Windows device.
 *
 * CON, PRN, AUX, NUL, COM1-9, LPT1-9 and the CONIN$/CONOUT$/CLOCK$ family,
 * with or without an extension. Creating such a name opens the device rather
 * than a file, so archive readers must refuse it before extracting.
 *
 * Always false on platforms where the names carry no special meaning, which
 * lets callers ask unconditionally.
 *
 * @param segment One path component, not NUL-terminated.
 * @param length  Its length in wide characters.
 */
bool xx_io_platform_wsegment_is_reserved(const wchar_t *segment, size_t length);

#ifdef __cplusplus
}
#endif

#endif /* XX_IO_PLATFORM_H */
