/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */
#ifndef XXFCLIB_FORMAT_MACHOFAT_H
#define XXFCLIB_FORMAT_MACHOFAT_H
#include "xxfclib/formats/xx_format.h"
#include "xxfclib/formats/executable/macho/xx_macho.h"
#ifdef __cplusplus
extern "C" {
#endif
/** Universal Mach-O container. Each original architecture slice is a stored
 * archive member. Both table widths and byte orders are supported. */
typedef struct xx_machofat {
    Abstractformat format;
} xx_machofat;
/* BEGIN MACHOFAT CORE API */
/** Decoded universal-file header; magic is normalized to CAFEBABE/CAFEBABF.
 * The architecture table and payloads may be truncated. */
typedef struct xx_machofat_header_s {
    uint32_t magic, nfat_arch;
    bool is_64, big_endian;
} xx_machofat_header;

/** One complete architecture table row. Offset is relative to the universal
 * reader base; reserved is zero for fat_arch and retained for fat_arch_64. */
typedef struct xx_machofat_arch_s {
    uint32_t index, cpu_type, cpu_subtype;
    uint64_t offset, size;
    uint32_t align, reserved;
    bool is_64;
} xx_machofat_arch;

/** Read a bounded universal header without validating its slice payloads. */
XXFC_API bool xx_machofat_get_header(Abstractformat *self, xx_machofat_header *header, xx_pd_struct *pd);
/** Read one complete row; raw metadata remains available for damaged slices. */
XXFC_API bool xx_machofat_get_arch(Abstractformat *self, uint32_t index, xx_machofat_arch *arch, xx_pd_struct *pd);
/** Open and validate a thin reader on a bounded read-only slice device.
 * The parent device is borrowed. On success the caller owns both results:
 * call xx_macho_free on the reader, then xx_io_close on *slice_device. The
 * parent must outlive both. On failure *slice_device is NULL. */
XXFC_API xx_macho *xx_machofat_open_slice(Abstractformat *self, uint32_t index, xx_io_device **slice_device, xx_pd_struct *pd);


/* END MACHOFAT CORE API */
XXFC_API void xx_machofat_init(xx_machofat *, xx_io_device *, int64_t);
XXFC_API xx_machofat *xx_machofat_create(xx_io_device *, int64_t);
XXFC_API void xx_machofat_destroy(xx_machofat *);
XXFC_API void xx_machofat_free(xx_machofat *);
XXFC_API bool xx_machofat_check_is_valid(Abstractformat *, xx_pd_struct *);
XXFC_API bool xx_machofat_handle_base_info(Abstractformat *, xx_pd_struct *);
XXFC_API xx_file_type_t xx_machofat_detect(xx_io_device *, int64_t);
#ifdef __cplusplus
}
#endif
#endif
