/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * AlphaControls skin packages (.asz, "ASzf"): zlib-compressed named members. */
#ifndef XX_FORMAT_ALPHASKIN_ASZ_H
#define XX_FORMAT_ALPHASKIN_ASZ_H
#include "xxfclib/formats/xx_legacy_archive.h"
XX_LEGACY_ARCHIVE_DECLARE(alphaskin_asz);
/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#ifdef __cplusplus
extern "C" {
#endif
XXFC_API bool xx_alphaskin_asz_fast_detect(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API xx_file_type_t xx_alphaskin_asz_file_type(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API int64_t xx_alphaskin_asz_size(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API Abstractextractor *xx_alphaskin_asz_get_abstract_extractor(void);
XXFC_API Abstractdetector *xx_alphaskin_asz_get_abstract_detector(void);
#ifdef __cplusplus
}
#endif
/* END GENERATED ABSTRACT EXTRACTOR */
#endif
