/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */
#ifndef XX_SONY_PS4_PKG_H
#define XX_SONY_PS4_PKG_H

#include "xxfclib/formats/xx_format.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct xx_sony_ps4_pkg {
    Abstractformat format;
} xx_sony_ps4_pkg;

XXFC_API void xx_sony_ps4_pkg_init(xx_sony_ps4_pkg *, xx_io_device *, int64_t);
XXFC_API xx_sony_ps4_pkg *xx_sony_ps4_pkg_create(xx_io_device *, int64_t);
XXFC_API void xx_sony_ps4_pkg_destroy(xx_sony_ps4_pkg *);
XXFC_API void xx_sony_ps4_pkg_free(xx_sony_ps4_pkg *);
XXFC_API bool xx_sony_ps4_pkg_check_is_valid(Abstractformat *, xx_pd_struct *);
XXFC_API bool xx_sony_ps4_pkg_handle_base_info(Abstractformat *, xx_pd_struct *);

#ifdef __cplusplus
}
#endif

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#ifdef __cplusplus
extern "C" {
#endif
XXFC_API bool xx_sony_ps4_pkg_fast_detect(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API xx_file_type_t xx_sony_ps4_pkg_file_type(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API int64_t xx_sony_ps4_pkg_size(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API Abstractextractor *xx_sony_ps4_pkg_get_abstract_extractor(void);
XXFC_API Abstractdetector *xx_sony_ps4_pkg_get_abstract_detector(void);
#ifdef __cplusplus
}
#endif
/* END GENERATED ABSTRACT EXTRACTOR */

#endif
