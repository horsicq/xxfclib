/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * Layout reference: https://github.com/unicode-org/icu/blob/main/icu4c/source/common/udata.cpp
 * Bounded independent carrier/container parser. No payload execution.
 */
#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/other/icu_data_package/xx_icu_data_package.h"
static const xx_file_type_t types[] = {XX_FILE_TYPE_ICU_DATA_PACKAGE};
static const uint8_t a0[] = {0xda, 0x27};
static const xx_format_search_anchor anchors[] = {{a0, sizeof(a0), 2}};
static Abstractformat *open_reader(xx_io_device *d)
XX_FORMAT_READER_OPEN_BODY(xx_icu_data_package, r, xx_icu_data_package_create, d)
static void close_reader(Abstractformat *f)
XX_FORMAT_READER_CLOSE_BODY(xx_icu_data_package, xx_icu_data_package_free, f)
static const xx_format_search_desc desc = {types, 1U, anchors, sizeof(anchors) / sizeof(anchors[0]), open_reader, close_reader, false};
static xx_format_search_state *create_search(xx_format_extractor *self, xx_io_device *d, const xx_list_s *o, xx_pd_struct *pd)
XX_FORMAT_SEARCH_CREATE_BODY_PARAMS(desc, self, d, o, pd)
xx_format_extractor xx_icu_data_package_extractor = XX_FORMAT_SEARCH_CALLBACKS(create_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(icu_data_package, desc)
/* END GENERATED ABSTRACT EXTRACTOR */
