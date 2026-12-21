/* Copyright (c) 2026 hors<horsicq@gmail.com> */

/* SPDX-License-Identifier: MIT. Internal filesystem policy boundaries. */
#ifndef XX_IO_POLICY_H
#define XX_IO_POLICY_H
#include "xxfclib/io/xx_io.h"
bool xx_io_policy_mutation_allowed(void);
bool xx_io_policy_file_open_allowed(const char *mode);
/* Read an ordinary companion file without following its final path component
 * through a link. The caller derives the path from an existing input file. */
xx_io_device *xx_io_file_open_regular_ro(const char *path);
xx_io_device *xx_io_memory_temp_open(void);
bool xx_io_memory_temp_is_device(const xx_io_device *device);
/* The calling thread's innermost extraction scope (xx_io_extract_begin): its
 * root, or NULL outside one; and a failed filesystem change, kept as an errno
 * value when it is the first since the scope's last clear. */
const char *xx_io_extract_root(void);
void xx_io_extract_fail(int error);
#if defined(_WIN32)
/* path as xx_io_extract_map_names has it written: *mapped is a copy to be
 * released with HeapFree(GetProcessHeap()), or NULL when path stays as it is.
 * False when there is no memory for the copy; path must not be used then. */
bool xx_io_extract_map_path(const wchar_t *path, wchar_t **mapped);
#endif
/* A file opened for writing (counted by the innermost extraction scope). */
void xx_io_extract_opened(void);
/* Puts back the failure kept before (xx_io_extract_errno): one that a later
 * call recorded was no failure of the member. */
void xx_io_extract_restore(int error);
/* A new stage file for `destination` at `candidate`, a name in the same
 * folder, made by exclusive creation. A candidate that names the
 * destination itself (also as a file system that folds case or drops
 * trailing dots and spaces reads it) or that is taken is skipped without a
 * recorded failure: NULL with *retry true, and the caller tries its next
 * name. NULL with *retry false is a failure of the folder, recorded. */
xx_io_device *xx_io_stage_open(const char *destination, const char *candidate, bool *retry);
#endif
