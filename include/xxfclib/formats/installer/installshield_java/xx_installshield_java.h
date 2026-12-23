/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * InstallShield Java Edition Setup.exe: isjCommandLine / isjURL /
 * isjsetup.class records (name, u32 0, u32 size, bytes) in the PE overlay,
 * a 4-byte trailer naming the overlay offset.
 */
#ifndef XX_INSTALLSHIELD_JAVA_H
#define XX_INSTALLSHIELD_JAVA_H
#include "xxfclib/formats/xx_format.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef struct xx_installshield_java {
    Abstractformat format;
} xx_installshield_java;
XXFC_API void xx_installshield_java_init(xx_installshield_java *, xx_io_device *, int64_t);
XXFC_API xx_installshield_java *xx_installshield_java_create(xx_io_device *, int64_t);
XXFC_API void xx_installshield_java_destroy(xx_installshield_java *);
XXFC_API void xx_installshield_java_free(xx_installshield_java *);
XXFC_API bool xx_installshield_java_check_is_valid(Abstractformat *, xx_pd_struct *);
XXFC_API bool xx_installshield_java_handle_base_info(Abstractformat *, xx_pd_struct *);
#ifdef __cplusplus
}
#endif
/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#ifdef __cplusplus
extern "C" {
#endif
XXFC_API bool xx_installshield_java_fast_detect(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API xx_file_type_t xx_installshield_java_file_type(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API int64_t xx_installshield_java_size(xx_io_device *device, int64_t base_address, bool is_mapped);
XXFC_API Abstractextractor *xx_installshield_java_get_abstract_extractor(void);
XXFC_API Abstractdetector *xx_installshield_java_get_abstract_detector(void);
#ifdef __cplusplus
}
#endif
/* END GENERATED ABSTRACT EXTRACTOR */
#endif
