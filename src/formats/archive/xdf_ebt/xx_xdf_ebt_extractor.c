/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */
#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/archive/xdf_ebt/xx_xdf_ebt.h"
static const uint8_t k_anchor[] = {'x','d','f','5','e','b','t',0};
static const xx_format_search_anchor k_anchors[] = {{k_anchor, sizeof(k_anchor), 0U}};
static const xx_file_type_t k_types[] = {XX_FILE_TYPE_XDF_EBT};
static Abstractformat *xx_xdf_ebt_search_open(xx_io_device *window)
XX_FORMAT_READER_OPEN_BODY(xx_xdf_ebt, reader, xx_xdf_ebt_create, window)
static void xx_xdf_ebt_search_close(Abstractformat *format)
XX_FORMAT_READER_CLOSE_BODY(xx_xdf_ebt, xx_xdf_ebt_free, format)
static const xx_format_search_desc k_desc = {k_types, 1U, k_anchors, 1U, xx_xdf_ebt_search_open, xx_xdf_ebt_search_close, false};
static xx_format_search_state *xx_xdf_ebt_create_format_search(xx_format_extractor *self, xx_io_device *device, const xx_list_s *options, xx_pd_struct *pd)
XX_FORMAT_SEARCH_CREATE_BODY(k_desc)
xx_format_extractor xx_xdf_ebt_extractor = XX_FORMAT_SEARCH_CALLBACKS(xx_xdf_ebt_create_format_search);
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(xdf_ebt, k_desc)
