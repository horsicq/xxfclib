/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * FASoft Auto Extractor (one zlib stream holding InstallShield 5 cabinets).
 */
#ifndef XXFCLIB_FORMAT_FASOFT_AUTO_EXTRACTOR_H
#define XXFCLIB_FORMAT_FASOFT_AUTO_EXTRACTOR_H
#include "xxfclib/formats/xx_format.h"
#define XX_FASOFT_AUTO_EXTRACTOR_LABEL "FASoft Auto Extractor"
#ifdef __cplusplus
extern "C" {
#endif
XXFC_API Abstractformat *xx_fasoft_auto_extractor_create(xx_io_device *device, int64_t base_address);
XXFC_API void xx_fasoft_auto_extractor_free(Abstractformat *format);
XXFC_API xx_file_type_t xx_fasoft_auto_extractor_detect(xx_io_device *device, int64_t base_address);
XXFC_API bool xx_fasoft_auto_extractor_fast_detect(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API xx_file_type_t xx_fasoft_auto_extractor_file_type(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API int64_t xx_fasoft_auto_extractor_size(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API Abstractextractor *xx_fasoft_auto_extractor_get_abstract_extractor(void);
XXFC_API Abstractdetector *xx_fasoft_auto_extractor_get_abstract_detector(void);
#ifdef __cplusplus
}
#endif
#endif
