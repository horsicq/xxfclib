/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT */
#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/firmware/img3/xx_img3.h"
static const xx_file_type_t types[] = {XX_IMG3_FILE_TYPE};
static Abstractformat *open_reader(xx_io_device *d)
XX_FORMAT_READER_OPEN_BODY(xx_img3, r, xx_img3_create, d)
static void close_reader(Abstractformat *f) XX_FORMAT_READER_CLOSE_BODY(xx_img3, xx_img3_free, f)
static const xx_format_search_desc desc = {types, 1U, NULL, 0U, open_reader, close_reader, true};
static xx_format_search_state *create_search(xx_format_extractor *self, xx_io_device *d, const xx_list_s *o, xx_pd_struct *pd)
XX_FORMAT_SEARCH_CREATE_BODY_PARAMS(desc, self, d, o, pd)
xx_format_extractor xx_img3_extractor = XX_FORMAT_SEARCH_CALLBACKS(create_search);
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(img3, desc)
