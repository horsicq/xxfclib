/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * Stream access to a compound file for readers layered on one (the Windows
 * Installer package reader): the streams the cfbf reader lists, their
 * directory names as stored, small streams as bytes and large ones as a
 * seekable view of their sector chain. The checked parser is the cfbf /
 * Binder one (xx_binder.c); nothing is parsed a second way here.
 */
#ifndef XXFCLIB_FORMAT_CFBF_STREAMS_H
#define XXFCLIB_FORMAT_CFBF_STREAMS_H
#include "xxfclib/formats/xx_format.h"
#ifdef __cplusplus
extern "C" {
#endif

typedef struct xx_cfbf_streams xx_cfbf_streams;

/* Parses the compound file at device:base_address with every check of the
 * cfbf reader (header, DIFAT/FAT/mini FAT, directory tree, every stream's
 * chain against its size). NULL when the file is not a well-formed general
 * compound file. The device is borrowed: it must stay open, and its cursor
 * is moved by later reads through the result. */
XXFC_API xx_cfbf_streams *xx_cfbf_streams_open(xx_io_device *device, int64_t base_address, xx_pd_struct *pd);
XXFC_API void xx_cfbf_streams_close(xx_cfbf_streams *streams);
/* Bytes of the compound file (header and every whole or partial sector). */
XXFC_API int64_t xx_cfbf_streams_archive_size(const xx_cfbf_streams *streams);
/* Class id of the root storage: 16 bytes in on-disk order. */
XXFC_API const uint8_t *xx_cfbf_streams_root_clsid(const xx_cfbf_streams *streams);
XXFC_API size_t xx_cfbf_streams_count(const xx_cfbf_streams *streams);
/* Storage path of stream `index` exactly as the cfbf reader names it. */
XXFC_API const char *xx_cfbf_streams_path(const xx_cfbf_streams *streams, size_t index);
XXFC_API uint64_t xx_cfbf_streams_size(const xx_cfbf_streams *streams, size_t index);
/* The stream's own directory name as stored: UTF-16 code units without the
 * terminator (at most 31). Returns their number, 0 for a bad index.
 * *root_level (may be NULL) tells whether the stream sits directly in the
 * root storage. */
XXFC_API size_t xx_cfbf_streams_raw_name(const xx_cfbf_streams *streams, size_t index, uint16_t name[32], bool *root_level);
/* The whole stream in a new buffer (xx_mem_free; NULL for an empty stream).
 * Fails when the stream is larger than `limit` bytes. */
XXFC_API bool xx_cfbf_streams_read(xx_cfbf_streams *streams, size_t index, uint64_t limit, uint8_t **data, size_t *size, xx_pd_struct *pd);
/* A seekable view of the stream's bytes with its own cursor. A stream in
 * the FAT is presented as the runs of its sector chain inside the parsed
 * device, so nothing is loaded however large it is; a mini stream is read
 * from the mini stream the parser already holds. Close the view before
 * `streams` and before the device. NULL on failure. `run_budget`, when
 * given, is the number of run descriptors the caller still allows over all
 * the views it holds (streams may share sectors, so one file can describe
 * many long views): the runs of this view are charged to it, and the view
 * fails when they do not fit. */
XXFC_API xx_io_device *xx_cfbf_streams_open_view(xx_cfbf_streams *streams, size_t index, size_t *run_budget, xx_pd_struct *pd);

#ifdef __cplusplus
}
#endif
#endif
