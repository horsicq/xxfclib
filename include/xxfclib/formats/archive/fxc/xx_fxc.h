/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * FlexCompress (FXC) archives, the 'a\' 04 05 / 'a\' 02 03 / "AA" 05 06 layout. */
#ifndef XX_FORMAT_FXC_H
#define XX_FORMAT_FXC_H
#include "xxfclib/formats/xx_legacy_archive.h"
XX_LEGACY_ARCHIVE_DECLARE(fxc);
#ifdef __cplusplus
extern "C" {
#endif
XXFC_API bool xx_fxc_fast_detect(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API xx_file_type_t xx_fxc_file_type(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API int64_t xx_fxc_size(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API Abstractextractor *xx_fxc_get_abstract_extractor(void);
XXFC_API Abstractdetector *xx_fxc_get_abstract_detector(void);
#ifdef __cplusplus
}
#endif
#endif
