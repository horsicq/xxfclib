/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * PC Paint / Pictor image: xxfclib reader (detection and carving).  Pixels: the image codec
 * src/formats/image/pcpaint_pictor/xx_pictor_codec.c.
 */
#ifndef XX_PCPAINT_PICTOR_H
#define XX_PCPAINT_PICTOR_H
#include "xxfclib/formats/xx_format.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef struct xx_pcpaint_pictor {
    Abstractformat format;
} xx_pcpaint_pictor;
XXFC_API void xx_pcpaint_pictor_init(xx_pcpaint_pictor *, xx_io_device *, int64_t);
XXFC_API xx_pcpaint_pictor *xx_pcpaint_pictor_create(xx_io_device *, int64_t);
XXFC_API void xx_pcpaint_pictor_destroy(xx_pcpaint_pictor *);
XXFC_API void xx_pcpaint_pictor_free(xx_pcpaint_pictor *);
XXFC_API bool xx_pcpaint_pictor_check_is_valid(Abstractformat *, xx_pd_struct *);
XXFC_API bool xx_pcpaint_pictor_handle_base_info(Abstractformat *, xx_pd_struct *);
#ifdef __cplusplus
}
#endif
/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#ifdef __cplusplus
extern "C" {
#endif
XXFC_API bool xx_pcpaint_pictor_fast_detect(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API xx_file_type_t xx_pcpaint_pictor_file_type(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API int64_t xx_pcpaint_pictor_size(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API Abstractextractor *xx_pcpaint_pictor_get_abstract_extractor(void);
XXFC_API Abstractdetector *xx_pcpaint_pictor_get_abstract_detector(void);
#ifdef __cplusplus
}
#endif
/* END GENERATED ABSTRACT EXTRACTOR */
#endif
