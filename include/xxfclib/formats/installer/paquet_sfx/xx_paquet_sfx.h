/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * Paquet SFX (1.0 / 1.5).
 */
#ifndef XXFCLIB_FORMAT_PAQUET_SFX_H
#define XXFCLIB_FORMAT_PAQUET_SFX_H
#include "xxfclib/formats/xx_format.h"
#define XX_PAQUET_SFX_LABEL "Paquet SFX"
#ifdef __cplusplus
extern "C" {
#endif
XXFC_API Abstractformat *xx_paquet_sfx_create(xx_io_device *device, int64_t base_address);
XXFC_API void xx_paquet_sfx_free(Abstractformat *format);
XXFC_API xx_file_type_t xx_paquet_sfx_detect(xx_io_device *device, int64_t base_address);
XXFC_API bool xx_paquet_sfx_fast_detect(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API xx_file_type_t xx_paquet_sfx_file_type(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API int64_t xx_paquet_sfx_size(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API Abstractextractor *xx_paquet_sfx_get_abstract_extractor(void);
XXFC_API Abstractdetector *xx_paquet_sfx_get_abstract_detector(void);
#ifdef __cplusplus
}
#endif
#endif
