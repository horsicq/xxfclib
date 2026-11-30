/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

/* xx_sw_extractor.c - search raw data for SW.
 *
 * Scans for:
 *   69 6D 30 30 31 56 at +0  ("im001V")
 * Offset 0 is always tried as well.
 * Each candidate must be accepted by the sw reader, which also measures it,
 * and named by the detector, both on a view that starts at the candidate.
 * See xx_format_extractor_engine.h.
 */

#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/installer/sw/xx_sw.h"

static const uint8_t k_anchor0[] = {0x69, 0x6D, 0x30, 0x30, 0x31, 0x56};

static const xx_format_search_anchor k_anchors[] = {
    {k_anchor0, sizeof(k_anchor0), 0U},
};

static const xx_file_type_t k_types[] = {XX_FILE_TYPE_SW};

static Abstractformat *xx_sw_search_open(xx_io_device *window)
XX_FORMAT_READER_OPEN_BODY(xx_sw, reader, xx_sw_create, window)

static void xx_sw_search_close(Abstractformat *format)
XX_FORMAT_READER_CLOSE_BODY(xx_sw, xx_sw_free, format)

static const xx_format_search_desc k_desc = {
    k_types, sizeof(k_types) / sizeof(k_types[0]), k_anchors, sizeof(k_anchors) / sizeof(k_anchors[0]), xx_sw_search_open, xx_sw_search_close, false};

static xx_format_search_state *xx_sw_create_format_search(xx_format_extractor *self, xx_io_device *device, const xx_list_s *options, xx_pd_struct *pd)
XX_FORMAT_SEARCH_CREATE_BODY(k_desc)

xx_format_extractor xx_sw_extractor = XX_FORMAT_SEARCH_CALLBACKS(xx_sw_create_format_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(sw, k_desc)
/* END GENERATED ABSTRACT EXTRACTOR */
