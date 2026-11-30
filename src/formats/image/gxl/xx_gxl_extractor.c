/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

/* xx_gxl_extractor.c - search raw data for GXL.
 *
 * Scans for:
 *   01 CA 43 6F 70 79 72 69 at +0  ("..Copyri")
 * Offset 0 is always tried as well.
 * Each candidate must be accepted by the gxl reader, which also measures it,
 * and named by the detector, both on a view that starts at the candidate.
 * See xx_format_extractor_engine.h.
 */

#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/image/gxl/xx_gxl.h"

static const uint8_t k_anchor0[] = {0x01, 0xCA, 0x43, 0x6F, 0x70, 0x79, 0x72, 0x69};

static const xx_format_search_anchor k_anchors[] = {
    {k_anchor0, sizeof(k_anchor0), 0U},
};

static const xx_file_type_t k_types[] = {XX_FILE_TYPE_GXL};

static Abstractformat *xx_gxl_search_open(xx_io_device *window)
XX_FORMAT_READER_OPEN_BODY(xx_gxl, reader, xx_gxl_create, window)

static void xx_gxl_search_close(Abstractformat *format)
XX_FORMAT_READER_CLOSE_BODY(xx_gxl, xx_gxl_free, format)

static const xx_format_search_desc k_desc = {
    k_types, sizeof(k_types) / sizeof(k_types[0]), k_anchors, sizeof(k_anchors) / sizeof(k_anchors[0]), xx_gxl_search_open, xx_gxl_search_close, false};

static xx_format_search_state *xx_gxl_create_format_search(xx_format_extractor *self, xx_io_device *device, const xx_list_s *options, xx_pd_struct *pd)
XX_FORMAT_SEARCH_CREATE_BODY(k_desc)

xx_format_extractor xx_gxl_extractor = XX_FORMAT_SEARCH_CALLBACKS(xx_gxl_create_format_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(gxl, k_desc)
/* END GENERATED ABSTRACT EXTRACTOR */
