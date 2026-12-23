/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * TGC Setup Specialist SFX: big-endian "TGCF" archive header, entries
 * (inline, or a directory behind the data in 0x0160) and a TGCF trailer.
 */
#ifndef XX_SETUP_SPECIALIST_H
#define XX_SETUP_SPECIALIST_H
#include "xxfclib/formats/xx_format.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef struct xx_setup_specialist {
    Abstractformat format;
} xx_setup_specialist;
XXFC_API void xx_setup_specialist_init(xx_setup_specialist *, xx_io_device *, int64_t);
XXFC_API xx_setup_specialist *xx_setup_specialist_create(xx_io_device *, int64_t);
XXFC_API void xx_setup_specialist_destroy(xx_setup_specialist *);
XXFC_API void xx_setup_specialist_free(xx_setup_specialist *);
XXFC_API bool xx_setup_specialist_check_is_valid(Abstractformat *, xx_pd_struct *);
XXFC_API bool xx_setup_specialist_handle_base_info(Abstractformat *, xx_pd_struct *);
#ifdef __cplusplus
}
#endif
/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#ifdef __cplusplus
extern "C" {
#endif
XXFC_API bool xx_setup_specialist_fast_detect(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API xx_file_type_t xx_setup_specialist_file_type(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API int64_t xx_setup_specialist_size(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API Abstractextractor *xx_setup_specialist_get_abstract_extractor(void);
XXFC_API Abstractdetector *xx_setup_specialist_get_abstract_detector(void);
#ifdef __cplusplus
}
#endif
/* END GENERATED ABSTRACT EXTRACTOR */
#endif
