/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * Blizzard BLP texture: xxfclib reader (detection and carving).  Pixels: the image codec
 * src/formats/image/blizzard_blp/xx_blp_codec.c.
 */
#ifndef XX_BLIZZARD_BLP_H
#define XX_BLIZZARD_BLP_H
#include "xxfclib/formats/xx_format.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef struct xx_blizzard_blp {
    Abstractformat format;
} xx_blizzard_blp;
XXFC_API void xx_blizzard_blp_init(xx_blizzard_blp *, xx_io_device *, int64_t);
XXFC_API xx_blizzard_blp *xx_blizzard_blp_create(xx_io_device *, int64_t);
XXFC_API void xx_blizzard_blp_destroy(xx_blizzard_blp *);
XXFC_API void xx_blizzard_blp_free(xx_blizzard_blp *);
XXFC_API bool xx_blizzard_blp_check_is_valid(Abstractformat *, xx_pd_struct *);
XXFC_API bool xx_blizzard_blp_handle_base_info(Abstractformat *, xx_pd_struct *);
#ifdef __cplusplus
}
#endif
/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#ifdef __cplusplus
extern "C" {
#endif
XXFC_API bool xx_blizzard_blp_fast_detect(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API xx_file_type_t xx_blizzard_blp_file_type(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API int64_t xx_blizzard_blp_size(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API Abstractextractor *xx_blizzard_blp_get_abstract_extractor(void);
XXFC_API Abstractdetector *xx_blizzard_blp_get_abstract_detector(void);
#ifdef __cplusplus
}
#endif
/* END GENERATED ABSTRACT EXTRACTOR */
#endif
