/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * IFF RGBN image: xxfclib reader (detection and carving).  Pixels: the image codec
 * src/formats/image/iff_rgbn/xx_iff_rgbn_codec.c.
 */
#ifndef XX_IFF_RGBN_H
#define XX_IFF_RGBN_H
#include "xxfclib/formats/xx_format.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef struct xx_iff_rgbn {
    Abstractformat format;
} xx_iff_rgbn;
XXFC_API void xx_iff_rgbn_init(xx_iff_rgbn *, xx_io_device *, int64_t);
XXFC_API xx_iff_rgbn *xx_iff_rgbn_create(xx_io_device *, int64_t);
XXFC_API void xx_iff_rgbn_destroy(xx_iff_rgbn *);
XXFC_API void xx_iff_rgbn_free(xx_iff_rgbn *);
XXFC_API bool xx_iff_rgbn_check_is_valid(Abstractformat *, xx_pd_struct *);
XXFC_API bool xx_iff_rgbn_handle_base_info(Abstractformat *, xx_pd_struct *);
#ifdef __cplusplus
}
#endif
/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#ifdef __cplusplus
extern "C" {
#endif
XXFC_API bool xx_iff_rgbn_fast_detect(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API xx_file_type_t xx_iff_rgbn_file_type(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API int64_t xx_iff_rgbn_size(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API Abstractextractor *xx_iff_rgbn_get_abstract_extractor(void);
XXFC_API Abstractdetector *xx_iff_rgbn_get_abstract_detector(void);
#ifdef __cplusplus
}
#endif
/* END GENERATED ABSTRACT EXTRACTOR */
#endif
