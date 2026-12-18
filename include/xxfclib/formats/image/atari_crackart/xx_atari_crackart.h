/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * Crack Art (Atari ST) image: xxfclib reader (detection and carving).  Pixels: the image codec
 * src/formats/image/atari_crackart/xx_crackart_codec.c.
 */
#ifndef XX_ATARI_CRACKART_H
#define XX_ATARI_CRACKART_H
#include "xxfclib/formats/xx_format.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef struct xx_atari_crackart {
    Abstractformat format;
} xx_atari_crackart;
XXFC_API void xx_atari_crackart_init(xx_atari_crackart *, xx_io_device *, int64_t);
XXFC_API xx_atari_crackart *xx_atari_crackart_create(xx_io_device *, int64_t);
XXFC_API void xx_atari_crackart_destroy(xx_atari_crackart *);
XXFC_API void xx_atari_crackart_free(xx_atari_crackart *);
XXFC_API bool xx_atari_crackart_check_is_valid(Abstractformat *, xx_pd_struct *);
XXFC_API bool xx_atari_crackart_handle_base_info(Abstractformat *, xx_pd_struct *);
#ifdef __cplusplus
}
#endif
/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#ifdef __cplusplus
extern "C" {
#endif
XXFC_API bool xx_atari_crackart_fast_detect(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API xx_file_type_t xx_atari_crackart_file_type(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API int64_t xx_atari_crackart_size(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API Abstractextractor *xx_atari_crackart_get_abstract_extractor(void);
XXFC_API Abstractdetector *xx_atari_crackart_get_abstract_detector(void);
#ifdef __cplusplus
}
#endif
/* END GENERATED ABSTRACT EXTRACTOR */
#endif
