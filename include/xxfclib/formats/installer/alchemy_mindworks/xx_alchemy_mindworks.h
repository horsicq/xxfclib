/* Copyright (c) 2026 hors <horsicq@gmail.com>
 * SPDX-License-Identifier: MIT */
#ifndef XX_ALCHEMY_MINDWORKS_H
#define XX_ALCHEMY_MINDWORKS_H
#include "xxfclib/formats/xx_legacy_archive.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef xx_legacy_archive_info xx_alchemy_mindworks;
/* The integration build supplies its centrally allocated file-type enum. */
#define XX_ALCHEMY_MINDWORKS_FILE_TYPE XX_FILE_TYPE_ALCHEMY_MINDWORKS
XXFC_API void xx_alchemy_mindworks_init(xx_alchemy_mindworks *, xx_io_device *, int64_t);
XXFC_API xx_alchemy_mindworks *xx_alchemy_mindworks_create(xx_io_device *, int64_t);
XXFC_API void xx_alchemy_mindworks_destroy(xx_alchemy_mindworks *);
XXFC_API void xx_alchemy_mindworks_free(xx_alchemy_mindworks *);
XXFC_API bool xx_alchemy_mindworks_has_candidate_device(xx_io_device *, int64_t);
XXFC_API xx_file_type_t xx_alchemy_mindworks_detect(xx_io_device *, int64_t);
XXFC_API bool xx_alchemy_mindworks_fast_detect(xx_io_device *, int64_t, bool);
XXFC_API xx_file_type_t xx_alchemy_mindworks_file_type(xx_io_device *, int64_t, bool);
XXFC_API int64_t xx_alchemy_mindworks_size(xx_io_device *, int64_t, bool);
XXFC_API Abstractextractor *xx_alchemy_mindworks_get_abstract_extractor(void);
XXFC_API Abstractdetector *xx_alchemy_mindworks_get_abstract_detector(void);
#ifdef __cplusplus
}
#endif
#endif
