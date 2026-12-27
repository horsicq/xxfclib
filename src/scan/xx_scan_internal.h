/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

#ifndef XX_SCAN_INTERNAL_H
#define XX_SCAN_INTERNAL_H

#include "xxfclib/scan/xx_scan.h"

/* Use the same ID space for embedded detector results and recursive scans. */
uint64_t xx_scan_new_id(void);

/* A pending PE inspection can supply managed metadata itself. Public file
 * type detection always requests the full list, including .NET. */
xx_list_t *xx_scan_detect_types_internal(xx_io_device *device, const xx_scan_options *options, xx_pd_struct *pd, bool *zip_not_aligned, bool check_managed);

#endif
