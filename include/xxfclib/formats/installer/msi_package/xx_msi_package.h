/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * Windows Installer package (.msi): the files the database installs, read
 * from its File / Media / Component / Directory tables and taken out of the
 * cabinets the Media table names (streams of the compound file, or cabinet
 * files beside the package). The compound file's own streams stay the cfbf
 * reader's view of the same file.
 */
#ifndef XX_MSI_PACKAGE_H
#define XX_MSI_PACKAGE_H
#include "xxfclib/formats/xx_format.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef struct xx_msi_package {
    Abstractformat format;
    void *session; /* The bound package: file rows, cabinet readers and views. */
} xx_msi_package;
XXFC_API void xx_msi_package_init(xx_msi_package *, xx_io_device *, int64_t);
XXFC_API xx_msi_package *xx_msi_package_create(xx_io_device *, int64_t);
XXFC_API void xx_msi_package_destroy(xx_msi_package *);
XXFC_API void xx_msi_package_free(xx_msi_package *);
XXFC_API bool xx_msi_package_check_is_valid(Abstractformat *, xx_pd_struct *);
XXFC_API bool xx_msi_package_handle_base_info(Abstractformat *, xx_pd_struct *);
#ifdef __cplusplus
}
#endif
/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#ifdef __cplusplus
extern "C" {
#endif
XXFC_API bool xx_msi_package_fast_detect(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API xx_file_type_t xx_msi_package_file_type(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API int64_t xx_msi_package_size(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API Abstractextractor *xx_msi_package_get_abstract_extractor(void);
XXFC_API Abstractdetector *xx_msi_package_get_abstract_detector(void);
#ifdef __cplusplus
}
#endif
/* END GENERATED ABSTRACT EXTRACTOR */
#endif
