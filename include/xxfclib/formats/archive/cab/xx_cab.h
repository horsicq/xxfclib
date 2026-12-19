/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */
#ifndef XXFCLIB_FORMAT_CAB_H
#define XXFCLIB_FORMAT_CAB_H
#include "xxfclib/formats/xx_format.h"

typedef struct xx_cab {
    Abstractformat format;
    uint64_t number_of_records;
    int64_t archive_end;
} xx_cab;

XXFC_API void xx_cab_init(xx_cab *, xx_io_device *, int64_t);
XXFC_API xx_cab *xx_cab_create(xx_io_device *, int64_t);
XXFC_API void xx_cab_destroy(xx_cab *);
XXFC_API void xx_cab_free(xx_cab *);
XXFC_API bool xx_cab_check_is_valid(Abstractformat *, xx_pd_struct *);
XXFC_API bool xx_cab_handle_base_info(Abstractformat *, xx_pd_struct *);
XXFC_API int64_t xx_cab_get_format_size(Abstractformat *, xx_pd_struct *);
XXFC_API uint64_t xx_cab_get_number_of_archive_records(Abstractformat *, xx_pd_struct *);
XXFC_API xx_archive_record_state *xx_cab_create_archive_records_reading(Abstractformat *, const xx_list_s *, xx_pd_struct *);
XXFC_API const xx_archive_record *xx_cab_get_current_archive_record(Abstractformat *, xx_archive_record_state *);
XXFC_API bool xx_cab_unpack_current_archive_record(Abstractformat *, xx_archive_record_state *, xx_pd_struct *);
XXFC_API bool xx_cab_archive_record_move_to_next(Abstractformat *, xx_archive_record_state *, xx_pd_struct *);
XXFC_API void xx_cab_free_archive_records_reading(Abstractformat *, xx_archive_record_state *);
/* Unpacks file number `index` (0 = the first) of the cabinet at
 * device:base_address into out (written from its current position). name
 * (may be NULL) receives the file's stored name, cut to name_size. False
 * when the cabinet is invalid, has no such file, or decoding / writing fails.
 * A compressed symbol store file (".pd_", ".dl_", ".ex_": makecab output)
 * is a one-file cabinet. */
XXFC_API bool xx_cab_unpack_file_to_device(xx_io_device *device, int64_t base_address, size_t index, xx_io_device *out,
                                           char *name, size_t name_size);
/* Writes record number `index` (0 = the first) of an open record iteration
 * to out, wherever the iteration stands; out may be NULL to decode and check
 * the record only. The iteration's decoded-folder cache is used and refilled,
 * so the records of one folder decode it once, and the iteration's options
 * give the member-size and memory limits. For readers that present cabinet
 * members under names of their own (Windows Installer packages). */
XXFC_API bool xx_cab_unpack_record_to_device(Abstractformat *, xx_archive_record_state *, size_t index, xx_io_device *out, xx_pd_struct *);
/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#ifdef __cplusplus
extern "C" {
#endif
XXFC_API bool xx_cab_fast_detect(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API xx_file_type_t xx_cab_file_type(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API int64_t xx_cab_size(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API Abstractextractor *xx_cab_get_abstract_extractor(void);
XXFC_API Abstractdetector *xx_cab_get_abstract_detector(void);
#ifdef __cplusplus
}
#endif
/* END GENERATED ABSTRACT EXTRACTOR */
#endif
