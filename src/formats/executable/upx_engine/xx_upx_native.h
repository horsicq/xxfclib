/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * Native UPX unpacker (private to the upx_engine reader).
 */
#ifndef XX_UPX_NATIVE_H
#define XX_UPX_NATIVE_H
#include "xxfclib/io/xx_io.h"
#include "xxfclib/data/xx_pd.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Largest original file the reader reconstructs (it is built in memory). */
#define XX_UPX_NATIVE_MAX_OUTPUT (UINT64_C(1) << 30)

typedef enum xx_upx_native_kind {
    XX_UPX_NATIVE_NONE = 0,
    XX_UPX_NATIVE_PE,
    XX_UPX_NATIVE_ELF,
    XX_UPX_NATIVE_MACHO,
    XX_UPX_NATIVE_DOS
} xx_upx_native_kind;

/* The UPX pack header of a packed program, as located by its carrier. */
typedef struct xx_upx_native_info {
    xx_upx_native_kind kind;
    uint8_t version, format, method, level, filter, filter_cto;
    uint32_t u_len, c_len, u_adler, c_adler, u_file_size;
    uint32_t pack_header_size;
    int64_t header_offset, data_offset;
} xx_upx_native_info;

/* Locate and check the pack header of the program that starts at `base`.
 * Reads a few bounded windows only. False when the range is not a UPX-packed
 * PE, ELF, Mach-O or DOS program, or (not for a PE, whose appended data is
 * its overlay) when bytes were appended to it after packing. */
bool xx_upx_native_probe(xx_io_device *device, int64_t base, xx_upx_native_info *info, xx_pd_struct *pd);

/* Rebuild the original program in memory. On success *image is an xx_mem
 * allocation of *image_size bytes that the caller frees. The original is
 * that image followed by *tail_size bytes of the source, unchanged, from
 * program offset *tail_offset (the overlay of a PE; zero otherwise). Fails
 * cleanly on damaged input; the source cursor is not preserved. */
bool xx_upx_native_unpack(xx_io_device *device, int64_t base, xx_upx_native_info *info, uint8_t **image, size_t *image_size, int64_t *tail_offset, int64_t *tail_size,
                          xx_pd_struct *pd);

#endif
