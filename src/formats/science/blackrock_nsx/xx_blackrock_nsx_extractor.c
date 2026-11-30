/* Copyright (c) 2026 hors<horsicq@gmail.com> */

/* SPDX-License-Identifier: MIT
 * Wire specification: https://github.com/BlackrockNeurotech/NPMK/blob/master/NPMK/openNSx.m */
#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/science/blackrock_nsx/xx_blackrock_nsx.h"
static const xx_file_type_t types[] = {XX_FILE_TYPE_BLACKROCK_NSX};
static Abstractformat *open_reader(xx_io_device *d)
XX_FORMAT_READER_OPEN_BODY(xx_blackrock_nsx, r, xx_blackrock_nsx_create, d)
static void close_reader(Abstractformat *f)
XX_FORMAT_READER_CLOSE_BODY(xx_blackrock_nsx, xx_blackrock_nsx_free, f)
static const uint8_t bytes_0[] = {78, 69, 85, 82, 65, 76, 67, 68};
static const xx_format_search_anchor anchors[] = {{bytes_0, sizeof(bytes_0), 0}};
static const xx_format_search_desc desc = {types, 1U, anchors, sizeof(anchors) / sizeof(anchors[0]), open_reader, close_reader, false};
static xx_format_search_state *create_search(xx_format_extractor *x, xx_io_device *d, const xx_list_s *o, xx_pd_struct *pd)
XX_FORMAT_SEARCH_CREATE_BODY_PARAMS(desc, x, d, o, pd)
xx_format_extractor xx_blackrock_nsx_extractor = XX_FORMAT_SEARCH_CALLBACKS(create_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(blackrock_nsx, desc)
/* END GENERATED ABSTRACT EXTRACTOR */
