/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * PIL / LabEye IM image: xxfclib reader (detection and carving).  Pixels: the image codec
 * src/formats/image/pil_im/xx_pil_im_codec.c.
 */
#ifndef XX_PIL_IM_H
#define XX_PIL_IM_H
#include "xxfclib/formats/xx_format.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef struct xx_pil_im {
    Abstractformat format;
} xx_pil_im;
XXFC_API void xx_pil_im_init(xx_pil_im *, xx_io_device *, int64_t);
XXFC_API xx_pil_im *xx_pil_im_create(xx_io_device *, int64_t);
XXFC_API void xx_pil_im_destroy(xx_pil_im *);
XXFC_API void xx_pil_im_free(xx_pil_im *);
XXFC_API bool xx_pil_im_check_is_valid(Abstractformat *, xx_pd_struct *);
XXFC_API bool xx_pil_im_handle_base_info(Abstractformat *, xx_pd_struct *);
#ifdef __cplusplus
}
#endif
/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#ifdef __cplusplus
extern "C" {
#endif
XXFC_API bool xx_pil_im_fast_detect(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API xx_file_type_t xx_pil_im_file_type(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API int64_t xx_pil_im_size(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API Abstractextractor *xx_pil_im_get_abstract_extractor(void);
XXFC_API Abstractdetector *xx_pil_im_get_abstract_detector(void);
#ifdef __cplusplus
}
#endif
/* END GENERATED ABSTRACT EXTRACTOR */
#endif
