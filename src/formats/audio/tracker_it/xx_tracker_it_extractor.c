/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * Independently implemented from: https://raw.githubusercontent.com/libxmp/libxmp/master/src/loaders/it_load.c,
 * https://raw.githubusercontent.com/libxmp/libxmp/master/src/loaders/it.h Stored encoded components only; no rendering or external-resource access.
 */
#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/audio/tracker_it/xx_tracker_it.h"
static const xx_file_type_t types[] = {XX_FILE_TYPE_TRACKER_IT};
static Abstractformat *open_reader(xx_io_device *d)
XX_FORMAT_READER_OPEN_BODY(xx_tracker_it, r, xx_tracker_it_create, d)
static void close_reader(Abstractformat *f)
XX_FORMAT_READER_CLOSE_BODY(xx_tracker_it, xx_tracker_it_free, f)
static const uint8_t bytes_0[] = {0x49, 0x4D, 0x50, 0x4D};
static const xx_format_search_anchor anchors[] = {{bytes_0, sizeof(bytes_0), 0}};
static const xx_format_search_desc desc = {types, 1U, anchors, sizeof(anchors) / sizeof(anchors[0]), open_reader, close_reader, false};
static xx_format_search_state *create_search(xx_format_extractor *x, xx_io_device *d, const xx_list_s *o, xx_pd_struct *pd)
XX_FORMAT_SEARCH_CREATE_BODY_PARAMS(desc, x, d, o, pd)
xx_format_extractor xx_tracker_it_extractor = XX_FORMAT_SEARCH_CALLBACKS(create_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(tracker_it, desc)
/* END GENERATED ABSTRACT EXTRACTOR */
