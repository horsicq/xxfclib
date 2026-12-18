/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * CIPA Multi-Picture Object: xxfclib reader (detection and carving).  Pixels: the image codec
 * src/formats/image/cipa_mpo/xx_mpo_codec.c.
 */
#ifndef XX_CIPA_MPO_H
#define XX_CIPA_MPO_H
#include "xxfclib/formats/xx_format.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef struct xx_cipa_mpo {
    Abstractformat format;
} xx_cipa_mpo;
XXFC_API void xx_cipa_mpo_init(xx_cipa_mpo *, xx_io_device *, int64_t);
XXFC_API xx_cipa_mpo *xx_cipa_mpo_create(xx_io_device *, int64_t);
XXFC_API void xx_cipa_mpo_destroy(xx_cipa_mpo *);
XXFC_API void xx_cipa_mpo_free(xx_cipa_mpo *);
XXFC_API bool xx_cipa_mpo_check_is_valid(Abstractformat *, xx_pd_struct *);
XXFC_API bool xx_cipa_mpo_handle_base_info(Abstractformat *, xx_pd_struct *);
#ifdef __cplusplus
}
#endif
/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#ifdef __cplusplus
extern "C" {
#endif
XXFC_API bool xx_cipa_mpo_fast_detect(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API xx_file_type_t xx_cipa_mpo_file_type(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API int64_t xx_cipa_mpo_size(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API Abstractextractor *xx_cipa_mpo_get_abstract_extractor(void);
XXFC_API Abstractdetector *xx_cipa_mpo_get_abstract_detector(void);
#ifdef __cplusplus
}
#endif
/* END GENERATED ABSTRACT EXTRACTOR */
#endif
