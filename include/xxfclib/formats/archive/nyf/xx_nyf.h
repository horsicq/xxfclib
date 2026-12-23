/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * myBase / WinNyfLauncher database (.nyf, wjjsoft "SSG" storage): a block
 * table and a folder tree over zlib-compressed or stored streams. */
#ifndef XX_FORMAT_NYF_H
#define XX_FORMAT_NYF_H
#include "xxfclib/formats/xx_legacy_archive.h"
XX_LEGACY_ARCHIVE_DECLARE(nyf);
#ifdef __cplusplus
extern "C" {
#endif
XXFC_API bool xx_nyf_fast_detect(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API xx_file_type_t xx_nyf_file_type(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API int64_t xx_nyf_size(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API Abstractextractor *xx_nyf_get_abstract_extractor(void);
XXFC_API Abstractdetector *xx_nyf_get_abstract_detector(void);
#ifdef __cplusplus
}
#endif
#endif
