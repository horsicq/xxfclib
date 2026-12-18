/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * IFF DEEP image: xxfclib reader (detection and carving).  Pixels: the image codec
 * src/formats/image/iff_deep/xx_iff_deep_codec.c.
 */
#ifndef XX_IFF_DEEP_H
#define XX_IFF_DEEP_H
#include "xxfclib/formats/xx_format.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef struct xx_iff_deep {
    Abstractformat format;
} xx_iff_deep;
XXFC_API void xx_iff_deep_init(xx_iff_deep *, xx_io_device *, int64_t);
XXFC_API xx_iff_deep *xx_iff_deep_create(xx_io_device *, int64_t);
XXFC_API void xx_iff_deep_destroy(xx_iff_deep *);
XXFC_API void xx_iff_deep_free(xx_iff_deep *);
XXFC_API bool xx_iff_deep_check_is_valid(Abstractformat *, xx_pd_struct *);
XXFC_API bool xx_iff_deep_handle_base_info(Abstractformat *, xx_pd_struct *);
#ifdef __cplusplus
}
#endif
/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#ifdef __cplusplus
extern "C" {
#endif
XXFC_API bool xx_iff_deep_fast_detect(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API xx_file_type_t xx_iff_deep_file_type(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API int64_t xx_iff_deep_size(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API Abstractextractor *xx_iff_deep_get_abstract_extractor(void);
XXFC_API Abstractdetector *xx_iff_deep_get_abstract_detector(void);
#ifdef __cplusplus
}
#endif
/* END GENERATED ABSTRACT EXTRACTOR */
#endif
