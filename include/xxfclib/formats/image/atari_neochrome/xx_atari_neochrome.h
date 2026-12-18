/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * NEOchrome (Atari ST) image: xxfclib reader (detection and carving).  Pixels: the image codec
 * src/formats/image/atari_neochrome/xx_neochrome_codec.c.
 */
#ifndef XX_ATARI_NEOCHROME_H
#define XX_ATARI_NEOCHROME_H
#include "xxfclib/formats/xx_format.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef struct xx_atari_neochrome {
    Abstractformat format;
} xx_atari_neochrome;
XXFC_API void xx_atari_neochrome_init(xx_atari_neochrome *, xx_io_device *, int64_t);
XXFC_API xx_atari_neochrome *xx_atari_neochrome_create(xx_io_device *, int64_t);
XXFC_API void xx_atari_neochrome_destroy(xx_atari_neochrome *);
XXFC_API void xx_atari_neochrome_free(xx_atari_neochrome *);
XXFC_API bool xx_atari_neochrome_check_is_valid(Abstractformat *, xx_pd_struct *);
XXFC_API bool xx_atari_neochrome_handle_base_info(Abstractformat *, xx_pd_struct *);
#ifdef __cplusplus
}
#endif
/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#ifdef __cplusplus
extern "C" {
#endif
XXFC_API bool xx_atari_neochrome_fast_detect(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API xx_file_type_t xx_atari_neochrome_file_type(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API int64_t xx_atari_neochrome_size(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API Abstractextractor *xx_atari_neochrome_get_abstract_extractor(void);
XXFC_API Abstractdetector *xx_atari_neochrome_get_abstract_detector(void);
#ifdef __cplusplus
}
#endif
/* END GENERATED ABSTRACT EXTRACTOR */
#endif
