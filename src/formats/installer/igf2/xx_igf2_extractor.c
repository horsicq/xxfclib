/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

/* xx_igf2_extractor.c - search raw data for IGF2.
 *
 * Scans for:
 *   24 13 at +0  ("$.")
 * Offset 0 is always tried as well.
 * Each candidate must be accepted by the igf2 reader, which also measures it,
 * and named by the detector, both on a view that starts at the candidate.
 * See xx_format_extractor_engine.h.
 */

#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/installer/igf2/xx_igf2.h"

static const uint8_t k_anchor0[] = {0x24, 0x13};

static const xx_format_search_anchor k_anchors[] = {
    {k_anchor0, sizeof(k_anchor0), 0U},
};

static const xx_file_type_t k_types[] = {XX_FILE_TYPE_IGF2};

static Abstractformat *xx_igf2_search_open(xx_io_device *window)
XX_FORMAT_READER_OPEN_BODY(xx_igf2, reader, xx_igf2_create, window)

static void xx_igf2_search_close(Abstractformat *format)
XX_FORMAT_READER_CLOSE_BODY(xx_igf2, xx_igf2_free, format)

static const xx_format_search_desc k_desc = {
    k_types, sizeof(k_types) / sizeof(k_types[0]), k_anchors, sizeof(k_anchors) / sizeof(k_anchors[0]), xx_igf2_search_open, xx_igf2_search_close, false};

static xx_format_search_state *xx_igf2_create_format_search(xx_format_extractor *self, xx_io_device *device, const xx_list_s *options, xx_pd_struct *pd)
XX_FORMAT_SEARCH_CREATE_BODY(k_desc)

xx_format_extractor xx_igf2_extractor = XX_FORMAT_SEARCH_CALLBACKS(xx_igf2_create_format_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(igf2, k_desc)
/* END GENERATED ABSTRACT EXTRACTOR */
