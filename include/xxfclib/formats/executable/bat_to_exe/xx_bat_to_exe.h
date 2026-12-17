/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */
#ifndef XX_BAT_TO_EXE_H
#define XX_BAT_TO_EXE_H

#include "xxfclib/formats/xx_format.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct xx_bat_to_exe {
    Abstractformat format;
} xx_bat_to_exe;

XXFC_API void xx_bat_to_exe_init(xx_bat_to_exe *, xx_io_device *, int64_t);
XXFC_API xx_bat_to_exe *xx_bat_to_exe_create(xx_io_device *, int64_t);
XXFC_API void xx_bat_to_exe_destroy(xx_bat_to_exe *);
XXFC_API void xx_bat_to_exe_free(xx_bat_to_exe *);
XXFC_API bool xx_bat_to_exe_check_is_valid(Abstractformat *, xx_pd_struct *);
XXFC_API bool xx_bat_to_exe_handle_base_info(Abstractformat *, xx_pd_struct *);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
XXFC_API bool xx_bat_to_exe_fast_detect(xx_io_device *, int64_t, bool);
XXFC_API xx_file_type_t xx_bat_to_exe_file_type(xx_io_device *, int64_t, bool);
XXFC_API int64_t xx_bat_to_exe_size(xx_io_device *, int64_t, bool);
XXFC_API Abstractextractor *xx_bat_to_exe_get_abstract_extractor(void);
XXFC_API Abstractdetector *xx_bat_to_exe_get_abstract_detector(void);
/* END GENERATED ABSTRACT EXTRACTOR */

#ifdef __cplusplus
}
#endif
#endif
