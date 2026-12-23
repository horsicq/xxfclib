/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * MikroTik RouterOS package (.npk). */
#ifndef XX_FORMAT_MIKROTIK_NPK_H
#define XX_FORMAT_MIKROTIK_NPK_H
#include "xxfclib/formats/xx_legacy_archive.h"
XX_LEGACY_ARCHIVE_DECLARE(mikrotik_npk);
#ifdef __cplusplus
extern "C" {
#endif
XXFC_API bool xx_mikrotik_npk_fast_detect(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API xx_file_type_t xx_mikrotik_npk_file_type(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API int64_t xx_mikrotik_npk_size(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API Abstractextractor *xx_mikrotik_npk_get_abstract_extractor(void);
XXFC_API Abstractdetector *xx_mikrotik_npk_get_abstract_detector(void);
#ifdef __cplusplus
}
#endif
#endif
