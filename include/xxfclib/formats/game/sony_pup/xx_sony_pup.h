/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */
#ifndef XX_SONY_PUP_H
#define XX_SONY_PUP_H

#include "xxfclib/formats/xx_format.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct xx_sony_pup {
    Abstractformat format;
} xx_sony_pup;

XXFC_API void xx_sony_pup_init(xx_sony_pup *, xx_io_device *, int64_t);
XXFC_API xx_sony_pup *xx_sony_pup_create(xx_io_device *, int64_t);
XXFC_API void xx_sony_pup_destroy(xx_sony_pup *);
XXFC_API void xx_sony_pup_free(xx_sony_pup *);
XXFC_API bool xx_sony_pup_check_is_valid(Abstractformat *, xx_pd_struct *);
XXFC_API bool xx_sony_pup_handle_base_info(Abstractformat *, xx_pd_struct *);
XXFC_API xx_file_type_t xx_sony_pup_probe_type(xx_io_device *, int64_t);

#ifdef __cplusplus
}
#endif

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#ifdef __cplusplus
extern "C" {
#endif
XXFC_API bool xx_sony_pup_fast_detect(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API xx_file_type_t xx_sony_pup_file_type(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API int64_t xx_sony_pup_size(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API Abstractextractor *xx_sony_pup_get_abstract_extractor(void);
XXFC_API Abstractdetector *xx_sony_pup_get_abstract_detector(void);
#ifdef __cplusplus
}
#endif
/* END GENERATED ABSTRACT EXTRACTOR */

#endif
