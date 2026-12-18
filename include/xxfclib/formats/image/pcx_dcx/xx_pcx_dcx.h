/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * DCX multi-page PCX: xxfclib reader (detection and carving).  Pixels: the image codec
 * src/formats/image/pcx_dcx/xx_dcx_codec.c.
 */
#ifndef XX_PCX_DCX_H
#define XX_PCX_DCX_H
#include "xxfclib/formats/xx_format.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef struct xx_pcx_dcx {
    Abstractformat format;
} xx_pcx_dcx;
XXFC_API void xx_pcx_dcx_init(xx_pcx_dcx *, xx_io_device *, int64_t);
XXFC_API xx_pcx_dcx *xx_pcx_dcx_create(xx_io_device *, int64_t);
XXFC_API void xx_pcx_dcx_destroy(xx_pcx_dcx *);
XXFC_API void xx_pcx_dcx_free(xx_pcx_dcx *);
XXFC_API bool xx_pcx_dcx_check_is_valid(Abstractformat *, xx_pd_struct *);
XXFC_API bool xx_pcx_dcx_handle_base_info(Abstractformat *, xx_pd_struct *);
#ifdef __cplusplus
}
#endif
/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#ifdef __cplusplus
extern "C" {
#endif
XXFC_API bool xx_pcx_dcx_fast_detect(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API xx_file_type_t xx_pcx_dcx_file_type(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API int64_t xx_pcx_dcx_size(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API Abstractextractor *xx_pcx_dcx_get_abstract_extractor(void);
XXFC_API Abstractdetector *xx_pcx_dcx_get_abstract_detector(void);
#ifdef __cplusplus
}
#endif
/* END GENERATED ABSTRACT EXTRACTOR */
#endif
