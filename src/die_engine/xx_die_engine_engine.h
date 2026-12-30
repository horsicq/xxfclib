/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */
#ifndef XX_DIE_ENGINE_ENGINE_H
#define XX_DIE_ENGINE_ENGINE_H

#include "xxfclib/die_engine/die_engine.h"
struct die_engine_debug_config;
int die_engine_pass_with_config(xx_io_device *device, DBase *database, xx_scan_options *options, XFileType type, bool report_zip_layout,
                                xx_scan_result *result, xx_pd_struct *pd, const struct die_engine_debug_config *config);

xx_file_type_t die_engine_native_from_xft(XFileType type);
XFileType die_engine_xft_from_native(xx_file_type_t type);
bool die_engine_scan_type_set(xx_io_device *device, const char *file_name, xx_scan_file_type_set *set, bool *zip_not_aligned);
int die_engine_scan_pass_device(xx_io_device *device, DBase *database, xx_scan_options *options, XFileType type, bool report_zip_layout,
                                xx_scan_result *result, xx_pd_struct *pd);

#endif
