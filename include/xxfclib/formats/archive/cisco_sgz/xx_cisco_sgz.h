/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * Cisco ASDM / AnyConnect .sgz plug-in packages: a gzip member of
 * {name, data} records after a 22-byte header. */
#ifndef XX_FORMAT_CISCO_SGZ_H
#define XX_FORMAT_CISCO_SGZ_H
#include "xxfclib/formats/xx_legacy_archive.h"
XX_LEGACY_ARCHIVE_DECLARE(cisco_sgz);
/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#ifdef __cplusplus
extern "C" {
#endif
XXFC_API bool xx_cisco_sgz_fast_detect(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API xx_file_type_t xx_cisco_sgz_file_type(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API int64_t xx_cisco_sgz_size(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API Abstractextractor *xx_cisco_sgz_get_abstract_extractor(void);
XXFC_API Abstractdetector *xx_cisco_sgz_get_abstract_detector(void);
#ifdef __cplusplus
}
#endif
/* END GENERATED ABSTRACT EXTRACTOR */
#endif
