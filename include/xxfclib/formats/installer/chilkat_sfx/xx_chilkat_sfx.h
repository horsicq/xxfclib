/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * Chilkat ZIP Self-Extractor (chunked raw Deflate records behind the Chilkat SFX stub). */
#ifndef XX_FORMAT_CHILKAT_SFX_H
#define XX_FORMAT_CHILKAT_SFX_H
#include "xxfclib/formats/xx_legacy_archive.h"
XX_LEGACY_ARCHIVE_DECLARE(chilkat_sfx);
#ifdef __cplusplus
extern "C" {
#endif
XXFC_API bool xx_chilkat_sfx_fast_detect(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API xx_file_type_t xx_chilkat_sfx_file_type(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API int64_t xx_chilkat_sfx_size(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API Abstractextractor *xx_chilkat_sfx_get_abstract_extractor(void);
XXFC_API Abstractdetector *xx_chilkat_sfx_get_abstract_detector(void);
#ifdef __cplusplus
}
#endif
#endif
