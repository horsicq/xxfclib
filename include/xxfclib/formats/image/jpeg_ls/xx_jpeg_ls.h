/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * JPEG-LS image (ITU-T T.87): xxfclib reader (detection and carving).  Pixels: the image codec
 * src/formats/image/jpeg_ls/xx_jpegls_codec.c.
 */
#ifndef XX_JPEG_LS_H
#define XX_JPEG_LS_H
#include "xxfclib/formats/xx_format.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef struct xx_jpeg_ls {
    Abstractformat format;
} xx_jpeg_ls;
XXFC_API void xx_jpeg_ls_init(xx_jpeg_ls *, xx_io_device *, int64_t);
XXFC_API xx_jpeg_ls *xx_jpeg_ls_create(xx_io_device *, int64_t);
XXFC_API void xx_jpeg_ls_destroy(xx_jpeg_ls *);
XXFC_API void xx_jpeg_ls_free(xx_jpeg_ls *);
XXFC_API bool xx_jpeg_ls_check_is_valid(Abstractformat *, xx_pd_struct *);
XXFC_API bool xx_jpeg_ls_handle_base_info(Abstractformat *, xx_pd_struct *);
#ifdef __cplusplus
}
#endif
/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#ifdef __cplusplus
extern "C" {
#endif
XXFC_API bool xx_jpeg_ls_fast_detect(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API xx_file_type_t xx_jpeg_ls_file_type(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API int64_t xx_jpeg_ls_size(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API Abstractextractor *xx_jpeg_ls_get_abstract_extractor(void);
XXFC_API Abstractdetector *xx_jpeg_ls_get_abstract_detector(void);
#ifdef __cplusplus
}
#endif
/* END GENERATED ABSTRACT EXTRACTOR */
#endif
