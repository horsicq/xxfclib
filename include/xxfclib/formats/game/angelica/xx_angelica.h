/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * Angelica File Package (.pck), Perfect World engine resource archive. */
#ifndef XX_FORMAT_ANGELICA_H
#define XX_FORMAT_ANGELICA_H
#include "xxfclib/formats/xx_legacy_archive.h"
XX_LEGACY_ARCHIVE_DECLARE(angelica);
#ifdef __cplusplus
extern "C" {
#endif
XXFC_API bool xx_angelica_fast_detect(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API xx_file_type_t xx_angelica_file_type(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API int64_t xx_angelica_size(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API Abstractextractor *xx_angelica_get_abstract_extractor(void);
XXFC_API Abstractdetector *xx_angelica_get_abstract_detector(void);
#ifdef __cplusplus
}
#endif
#endif
