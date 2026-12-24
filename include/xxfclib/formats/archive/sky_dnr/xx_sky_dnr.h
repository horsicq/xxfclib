/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * Beneath a Steel Sky (Revolution, 1994) data pair: sky.dnr (directory) and
 * sky.dsk (data). Opens from either file; the other one is read from the
 * same folder. */
#ifndef XX_FORMAT_SKY_DNR_H
#define XX_FORMAT_SKY_DNR_H
#include "xxfclib/formats/xx_legacy_archive.h"
XX_LEGACY_ARCHIVE_DECLARE(sky_dnr);
#ifdef __cplusplus
extern "C" {
#endif
/* Cheap gate for the detection chain: a file-backed device named *.dnr whose
 * size is 4 + 8 * count, or a file-backed device named *.dsk. Nothing else
 * is read; xx_sky_dnr_fast_detect does the full pair check. */
XXFC_API bool xx_sky_dnr_candidate(xx_io_device *device, const uint8_t *prefix, size_t prefix_size, int64_t size);
XXFC_API bool xx_sky_dnr_fast_detect(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API xx_file_type_t xx_sky_dnr_file_type(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API int64_t xx_sky_dnr_size(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API Abstractextractor *xx_sky_dnr_get_abstract_extractor(void);
XXFC_API Abstractdetector *xx_sky_dnr_get_abstract_detector(void);
#ifdef __cplusplus
}
#endif
#endif
