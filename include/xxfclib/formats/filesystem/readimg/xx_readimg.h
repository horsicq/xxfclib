/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * ReadImg floppy image: a 1 KiB header ("RR" at 0x1fe) and a FAT image at 0x400.
 */
#ifndef XXFCLIB_FORMAT_READIMG_H
#define XXFCLIB_FORMAT_READIMG_H
#include "xxfclib/formats/xx_format.h"
#ifdef __cplusplus
extern "C" {
#endif
XXFC_API Abstractformat *xx_readimg_create(xx_io_device *device, int64_t base_address);
XXFC_API void xx_readimg_free(Abstractformat *format);
XXFC_API xx_file_type_t xx_readimg_detect(xx_io_device *device, int64_t base_address);
XXFC_API bool xx_readimg_fast_detect(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API xx_file_type_t xx_readimg_file_type(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API int64_t xx_readimg_size(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API Abstractextractor *xx_readimg_get_abstract_extractor(void);
XXFC_API Abstractdetector *xx_readimg_get_abstract_detector(void);
#ifdef __cplusplus
}
#endif
#endif
