/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

#ifndef XXFCLIB_LINEAR_INTERNAL_H
#define XXFCLIB_LINEAR_INTERNAL_H

#include "xxfclib/formats/executable/le/xx_le.h"
#include "xxfclib/formats/xx_format_streams.h"

xx_import_state *xx_linear_create_imports(Abstractformat *format, xx_pd_struct *pd);
const xx_import_record *xx_linear_current_import(Abstractformat *format, xx_import_state *state);
bool xx_linear_import_next(Abstractformat *format, xx_import_state *state, xx_pd_struct *pd);
void xx_linear_free_imports(Abstractformat *format, xx_import_state *state);
xx_export_state *xx_linear_create_exports(Abstractformat *format, xx_pd_struct *pd);
const xx_export_record *xx_linear_current_export(Abstractformat *format, xx_export_state *state);
bool xx_linear_export_next(Abstractformat *format, xx_export_state *state, xx_pd_struct *pd);
void xx_linear_free_exports(Abstractformat *format, xx_export_state *state);
xx_resource_state *xx_linear_create_resources(Abstractformat *format, xx_pd_struct *pd);
const xx_resource_record *xx_linear_current_resource(Abstractformat *format, xx_resource_state *state);
bool xx_linear_resource_next(Abstractformat *format, xx_resource_state *state, xx_pd_struct *pd);
void xx_linear_free_resources(Abstractformat *format, xx_resource_state *state);

void xx_linear_init_impl(xx_linear_executable *linear, xx_io_device *device, int64_t base_address, uint16_t signature);
void xx_linear_destroy_impl(xx_linear_executable *linear);
bool xx_linear_check_impl(Abstractformat *format, xx_pd_struct *pd, uint16_t signature);
bool xx_linear_handle_impl(Abstractformat *format, xx_pd_struct *pd, uint16_t signature);
int64_t xx_linear_get_format_size_impl(Abstractformat *format, xx_pd_struct *pd, uint16_t signature);
uint64_t xx_linear_get_import_count_impl(Abstractformat *format, xx_pd_struct *pd, uint16_t signature);
uint64_t xx_linear_get_export_count_impl(Abstractformat *format, xx_pd_struct *pd, uint16_t signature);
uint64_t xx_linear_get_resource_count_impl(Abstractformat *format, xx_pd_struct *pd, uint16_t signature);
bool xx_linear_get_memory_map_impl(Abstractformat *format, xx_memory_map_mode_t mode, xx_memory_map *output, xx_pd_struct *pd, uint16_t signature);

#endif /* XXFCLIB_LINEAR_INTERNAL_H */
