/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * Microsoft Paint image: xxfclib reader (detection and carving).  Pixels: the image codec
 * src/formats/image/ms_paint/xx_msp_codec.c.
 */
#ifndef XX_MS_PAINT_H
#define XX_MS_PAINT_H
#include "xxfclib/formats/xx_format.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef struct xx_ms_paint {
    Abstractformat format;
} xx_ms_paint;
XXFC_API void xx_ms_paint_init(xx_ms_paint *, xx_io_device *, int64_t);
XXFC_API xx_ms_paint *xx_ms_paint_create(xx_io_device *, int64_t);
XXFC_API void xx_ms_paint_destroy(xx_ms_paint *);
XXFC_API void xx_ms_paint_free(xx_ms_paint *);
XXFC_API bool xx_ms_paint_check_is_valid(Abstractformat *, xx_pd_struct *);
XXFC_API bool xx_ms_paint_handle_base_info(Abstractformat *, xx_pd_struct *);
#ifdef __cplusplus
}
#endif
/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#ifdef __cplusplus
extern "C" {
#endif
XXFC_API bool xx_ms_paint_fast_detect(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API xx_file_type_t xx_ms_paint_file_type(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API int64_t xx_ms_paint_size(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API Abstractextractor *xx_ms_paint_get_abstract_extractor(void);
XXFC_API Abstractdetector *xx_ms_paint_get_abstract_detector(void);
#ifdef __cplusplus
}
#endif
/* END GENERATED ABSTRACT EXTRACTOR */
#endif
