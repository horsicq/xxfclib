/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * Microsoft OneNote revision store (.one/.onetoc2): embedded file data objects. */
#ifndef XX_FORMAT_ONESTORE_H
#define XX_FORMAT_ONESTORE_H
#include "xxfclib/formats/xx_legacy_archive.h"
XX_LEGACY_ARCHIVE_DECLARE(onestore);
/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#ifdef __cplusplus
extern "C" {
#endif
XXFC_API bool xx_onestore_fast_detect(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API xx_file_type_t xx_onestore_file_type(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API int64_t xx_onestore_size(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API Abstractextractor *xx_onestore_get_abstract_extractor(void);
XXFC_API Abstractdetector *xx_onestore_get_abstract_detector(void);
#ifdef __cplusplus
}
#endif
/* END GENERATED ABSTRACT EXTRACTOR */
#endif
