/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * Kodak Photo CD image pack: xxfclib reader (detection and carving).  Pixels: the image codec
 * src/formats/image/kodak_photocd/xx_photocd_codec.c.
 */
#ifndef XX_KODAK_PHOTOCD_H
#define XX_KODAK_PHOTOCD_H
#include "xxfclib/formats/xx_format.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef struct xx_kodak_photocd {
    Abstractformat format;
} xx_kodak_photocd;
XXFC_API void xx_kodak_photocd_init(xx_kodak_photocd *, xx_io_device *, int64_t);
XXFC_API xx_kodak_photocd *xx_kodak_photocd_create(xx_io_device *, int64_t);
XXFC_API void xx_kodak_photocd_destroy(xx_kodak_photocd *);
XXFC_API void xx_kodak_photocd_free(xx_kodak_photocd *);
XXFC_API bool xx_kodak_photocd_check_is_valid(Abstractformat *, xx_pd_struct *);
XXFC_API bool xx_kodak_photocd_handle_base_info(Abstractformat *, xx_pd_struct *);
#ifdef __cplusplus
}
#endif
/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#ifdef __cplusplus
extern "C" {
#endif
XXFC_API bool xx_kodak_photocd_fast_detect(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API xx_file_type_t xx_kodak_photocd_file_type(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API int64_t xx_kodak_photocd_size(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API Abstractextractor *xx_kodak_photocd_get_abstract_extractor(void);
XXFC_API Abstractdetector *xx_kodak_photocd_get_abstract_detector(void);
#ifdef __cplusplus
}
#endif
/* END GENERATED ABSTRACT EXTRACTOR */
#endif
