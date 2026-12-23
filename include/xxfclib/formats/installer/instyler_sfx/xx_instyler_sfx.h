/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * Instyler SFX 1.x: IS 01 1A overlay header, 287-byte file records, zlib
 * members behind zlb 1A tags.
 */
#ifndef XX_INSTYLER_SFX_H
#define XX_INSTYLER_SFX_H
#include "xxfclib/formats/xx_format.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef struct xx_instyler_sfx {
    Abstractformat format;
} xx_instyler_sfx;
XXFC_API void xx_instyler_sfx_init(xx_instyler_sfx *, xx_io_device *, int64_t);
XXFC_API xx_instyler_sfx *xx_instyler_sfx_create(xx_io_device *, int64_t);
XXFC_API void xx_instyler_sfx_destroy(xx_instyler_sfx *);
XXFC_API void xx_instyler_sfx_free(xx_instyler_sfx *);
XXFC_API bool xx_instyler_sfx_check_is_valid(Abstractformat *, xx_pd_struct *);
XXFC_API bool xx_instyler_sfx_handle_base_info(Abstractformat *, xx_pd_struct *);
#ifdef __cplusplus
}
#endif
/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#ifdef __cplusplus
extern "C" {
#endif
XXFC_API bool xx_instyler_sfx_fast_detect(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API xx_file_type_t xx_instyler_sfx_file_type(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API int64_t xx_instyler_sfx_size(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API Abstractextractor *xx_instyler_sfx_get_abstract_extractor(void);
XXFC_API Abstractdetector *xx_instyler_sfx_get_abstract_detector(void);
#ifdef __cplusplus
}
#endif
/* END GENERATED ABSTRACT EXTRACTOR */
#endif
