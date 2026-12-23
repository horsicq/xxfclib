/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * Sax Setup (Sax Software installer: LZSS streams behind a "SaxSetup" trailer). */
#ifndef XX_FORMAT_SAX_SETUP_H
#define XX_FORMAT_SAX_SETUP_H
#include "xxfclib/formats/xx_legacy_archive.h"
XX_LEGACY_ARCHIVE_DECLARE(sax_setup);
#ifdef __cplusplus
extern "C" {
#endif
XXFC_API bool xx_sax_setup_fast_detect(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API xx_file_type_t xx_sax_setup_file_type(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API int64_t xx_sax_setup_size(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API Abstractextractor *xx_sax_setup_get_abstract_extractor(void);
XXFC_API Abstractdetector *xx_sax_setup_get_abstract_detector(void);
#ifdef __cplusplus
}
#endif
#endif
