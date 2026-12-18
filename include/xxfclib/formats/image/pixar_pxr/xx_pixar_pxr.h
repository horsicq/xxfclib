/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * Pixar Image Computer picture: xxfclib reader (detection and carving).  Pixels: the image codec
 * src/formats/image/pixar_pxr/xx_pxr_codec.c.
 */
#ifndef XX_PIXAR_PXR_H
#define XX_PIXAR_PXR_H
#include "xxfclib/formats/xx_format.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef struct xx_pixar_pxr {
    Abstractformat format;
} xx_pixar_pxr;
XXFC_API void xx_pixar_pxr_init(xx_pixar_pxr *, xx_io_device *, int64_t);
XXFC_API xx_pixar_pxr *xx_pixar_pxr_create(xx_io_device *, int64_t);
XXFC_API void xx_pixar_pxr_destroy(xx_pixar_pxr *);
XXFC_API void xx_pixar_pxr_free(xx_pixar_pxr *);
XXFC_API bool xx_pixar_pxr_check_is_valid(Abstractformat *, xx_pd_struct *);
XXFC_API bool xx_pixar_pxr_handle_base_info(Abstractformat *, xx_pd_struct *);
#ifdef __cplusplus
}
#endif
/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#ifdef __cplusplus
extern "C" {
#endif
XXFC_API bool xx_pixar_pxr_fast_detect(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API xx_file_type_t xx_pixar_pxr_file_type(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API int64_t xx_pixar_pxr_size(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API Abstractextractor *xx_pixar_pxr_get_abstract_extractor(void);
XXFC_API Abstractdetector *xx_pixar_pxr_get_abstract_detector(void);
#ifdef __cplusplus
}
#endif
/* END GENERATED ABSTRACT EXTRACTOR */
#endif
