/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

/* xx_trc_extractor.c - search raw data for TRC.
 *
 * Scans for:
 *   B0 B1 B2 54 52 43 5A 69 70 B2 B1 B0 at +0  ("...TRCZip...")
 * Offset 0 is always tried as well.
 * Each candidate must be accepted by the trc reader, which also measures it,
 * and named by the detector, both on a view that starts at the candidate.
 * See xx_format_extractor_engine.h.
 */

#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/archive/trc/xx_trc.h"

static const uint8_t k_anchor0[] = {0xB0, 0xB1, 0xB2, 0x54, 0x52, 0x43, 0x5A, 0x69, 0x70, 0xB2, 0xB1, 0xB0};

static const xx_format_search_anchor k_anchors[] = {
    {k_anchor0, sizeof(k_anchor0), 0U},
};

static const xx_file_type_t k_types[] = {XX_FILE_TYPE_TRC};

static Abstractformat *xx_trc_search_open(xx_io_device *window)
XX_FORMAT_READER_OPEN_BODY(xx_trc, reader, xx_trc_create, window)

static void xx_trc_search_close(Abstractformat *format)
XX_FORMAT_READER_CLOSE_BODY(xx_trc, xx_trc_free, format)

static const xx_format_search_desc k_desc = {
    k_types, sizeof(k_types) / sizeof(k_types[0]), k_anchors, sizeof(k_anchors) / sizeof(k_anchors[0]), xx_trc_search_open, xx_trc_search_close, false};

static xx_format_search_state *xx_trc_create_format_search(xx_format_extractor *self, xx_io_device *device, const xx_list_s *options, xx_pd_struct *pd)
XX_FORMAT_SEARCH_CREATE_BODY(k_desc)

xx_format_extractor xx_trc_extractor = XX_FORMAT_SEARCH_CALLBACKS(xx_trc_create_format_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(trc, k_desc)
/* END GENERATED ABSTRACT EXTRACTOR */
