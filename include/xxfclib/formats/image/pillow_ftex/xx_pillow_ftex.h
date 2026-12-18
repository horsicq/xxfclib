/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * FTEX texture (Independence War 2): xxfclib reader (detection and carving).  Pixels: the image codec
 * src/formats/image/pillow_ftex/xx_ftex_codec.c.
 */
#ifndef XX_PILLOW_FTEX_H
#define XX_PILLOW_FTEX_H
#include "xxfclib/formats/xx_format.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef struct xx_pillow_ftex {
    Abstractformat format;
} xx_pillow_ftex;
XXFC_API void xx_pillow_ftex_init(xx_pillow_ftex *, xx_io_device *, int64_t);
XXFC_API xx_pillow_ftex *xx_pillow_ftex_create(xx_io_device *, int64_t);
XXFC_API void xx_pillow_ftex_destroy(xx_pillow_ftex *);
XXFC_API void xx_pillow_ftex_free(xx_pillow_ftex *);
XXFC_API bool xx_pillow_ftex_check_is_valid(Abstractformat *, xx_pd_struct *);
XXFC_API bool xx_pillow_ftex_handle_base_info(Abstractformat *, xx_pd_struct *);
#ifdef __cplusplus
}
#endif
/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#ifdef __cplusplus
extern "C" {
#endif
XXFC_API bool xx_pillow_ftex_fast_detect(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API xx_file_type_t xx_pillow_ftex_file_type(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API int64_t xx_pillow_ftex_size(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API Abstractextractor *xx_pillow_ftex_get_abstract_extractor(void);
XXFC_API Abstractdetector *xx_pillow_ftex_get_abstract_detector(void);
#ifdef __cplusplus
}
#endif
/* END GENERATED ABSTRACT EXTRACTOR */
#endif
