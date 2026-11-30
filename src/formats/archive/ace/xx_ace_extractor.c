/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

/* xx_ace_extractor.c - search raw data for ACE.
 *
 * Scans for:
 *   2A 2A 41 43 45 2A 2A at +7  ("..ACE..")
 * (hand-written: the detector establishes this signature outside its
 * 64-byte prefilter window)
 * Offset 0 is always tried as well.
 * Each candidate must be accepted by the ace reader, which also measures it,
 * and named by the detector, both on a view that starts at the candidate.
 * See xx_format_extractor_engine.h.
 */

#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/archive/ace/xx_ace.h"

static const uint8_t k_anchor0[] = {0x2A, 0x2A, 0x41, 0x43, 0x45, 0x2A, 0x2A};

static const xx_format_search_anchor k_anchors[] = {
    {k_anchor0, sizeof(k_anchor0), 7U},
};

static const xx_file_type_t k_types[] = {XX_FILE_TYPE_ACE};

static Abstractformat *xx_ace_search_open(xx_io_device *window)
XX_FORMAT_READER_OPEN_BODY(xx_ace, reader, xx_ace_create, window)

static void xx_ace_search_close(Abstractformat *format)
XX_FORMAT_READER_CLOSE_BODY(xx_ace, xx_ace_free, format)

static const xx_format_search_desc k_desc = {
    k_types, sizeof(k_types) / sizeof(k_types[0]), k_anchors, sizeof(k_anchors) / sizeof(k_anchors[0]), xx_ace_search_open, xx_ace_search_close, false};

static xx_format_search_state *xx_ace_create_format_search(xx_format_extractor *self, xx_io_device *device, const xx_list_s *options, xx_pd_struct *pd)
XX_FORMAT_SEARCH_CREATE_BODY(k_desc)

xx_format_extractor xx_ace_extractor = XX_FORMAT_SEARCH_CALLBACKS(xx_ace_create_format_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(ace, k_desc)
/* END GENERATED ABSTRACT EXTRACTOR */
