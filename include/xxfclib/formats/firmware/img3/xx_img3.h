/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT */
#ifndef XX_IMG3_H
#define XX_IMG3_H
#include "xxfclib/formats/xx_format.h"
/* The integrator assigns the final enum; this value is currently unused. */
#define XX_IMG3_FILE_TYPE XX_FILE_TYPE_IMG3
typedef struct xx_img3 { Abstractformat format; } xx_img3;
XXFC_API void xx_img3_init(xx_img3 *, xx_io_device *, int64_t);
XXFC_API xx_img3 *xx_img3_create(xx_io_device *, int64_t);
XXFC_API void xx_img3_free(xx_img3 *);
XXFC_API bool xx_img3_check_is_valid(Abstractformat *, xx_pd_struct *);
XXFC_API bool xx_img3_handle_base_info(Abstractformat *, xx_pd_struct *);
XXFC_API xx_file_type_t xx_img3_detect(xx_io_device *, int64_t);
XXFC_API bool xx_img3_fast_detect(xx_io_device *, int64_t, bool);
XXFC_API xx_file_type_t xx_img3_file_type(xx_io_device *, int64_t, bool);
XXFC_API int64_t xx_img3_size(xx_io_device *, int64_t, bool);
XXFC_API Abstractextractor *xx_img3_get_abstract_extractor(void);
XXFC_API Abstractdetector *xx_img3_get_abstract_detector(void);
#endif
