/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * libgd GD2 image: xxfclib reader (detection and carving).  Pixels: the image codec
 * src/formats/image/libgd_gd2/xx_gd2_codec.c.
 */
#ifndef XX_LIBGD_GD2_H
#define XX_LIBGD_GD2_H
#include "xxfclib/formats/xx_format.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef struct xx_libgd_gd2 {
    Abstractformat format;
} xx_libgd_gd2;
XXFC_API void xx_libgd_gd2_init(xx_libgd_gd2 *, xx_io_device *, int64_t);
XXFC_API xx_libgd_gd2 *xx_libgd_gd2_create(xx_io_device *, int64_t);
XXFC_API void xx_libgd_gd2_destroy(xx_libgd_gd2 *);
XXFC_API void xx_libgd_gd2_free(xx_libgd_gd2 *);
XXFC_API bool xx_libgd_gd2_check_is_valid(Abstractformat *, xx_pd_struct *);
XXFC_API bool xx_libgd_gd2_handle_base_info(Abstractformat *, xx_pd_struct *);
#ifdef __cplusplus
}
#endif
/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#ifdef __cplusplus
extern "C" {
#endif
XXFC_API bool xx_libgd_gd2_fast_detect(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API xx_file_type_t xx_libgd_gd2_file_type(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API int64_t xx_libgd_gd2_size(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API Abstractextractor *xx_libgd_gd2_get_abstract_extractor(void);
XXFC_API Abstractdetector *xx_libgd_gd2_get_abstract_detector(void);
#ifdef __cplusplus
}
#endif
/* END GENERATED ABSTRACT EXTRACTOR */
#endif
