/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

/* Search Build GRP magic, validating the complete member table. */

#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/game/build_grp/xx_build_grp.h"

static const uint8_t k_anchor0[] = {0x4B, 0x65, 0x6E, 0x53, 0x69, 0x6C, 0x76, 0x65, 0x72, 0x6D, 0x61, 0x6E};

static const xx_format_search_anchor k_anchors[] = {
    {k_anchor0, sizeof(k_anchor0), 0U},
};

static const xx_file_type_t k_types[] = {XX_FILE_TYPE_BUILD_GRP};

static Abstractformat *xx_build_grp_search_open(xx_io_device *window)
XX_FORMAT_READER_OPEN_BODY(xx_build_grp, reader, xx_build_grp_create, window)

static void xx_build_grp_search_close(Abstractformat *format)
XX_FORMAT_READER_CLOSE_BODY(xx_build_grp, xx_build_grp_free, format)

static const xx_format_search_desc k_desc = {
    k_types, sizeof(k_types) / sizeof(k_types[0]), k_anchors, sizeof(k_anchors) / sizeof(k_anchors[0]), xx_build_grp_search_open, xx_build_grp_search_close, false};

static xx_format_search_state *xx_build_grp_create_format_search(xx_format_extractor *self, xx_io_device *device, const xx_list_s *options, xx_pd_struct *pd)
XX_FORMAT_SEARCH_CREATE_BODY(k_desc)

xx_format_extractor xx_build_grp_extractor = XX_FORMAT_SEARCH_CALLBACKS(xx_build_grp_create_format_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(build_grp, k_desc)
/* END GENERATED ABSTRACT EXTRACTOR */
