/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

/* xx_rtpatch_extractor.c - search raw data for RTPATCH.
 *
 * Scans for:
 *   4B 2A at +0  ("K.")
 * Offset 0 is always tried as well.
 * Each candidate must be accepted by the rtpatch reader, which also measures it,
 * and named by the detector, both on a view that starts at the candidate.
 * See xx_format_extractor_engine.h.
 */

#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/installer/rtpatch/xx_rtpatch.h"

static const uint8_t k_anchor0[] = {0x4B, 0x2A};

static const xx_format_search_anchor k_anchors[] = {
    {k_anchor0, sizeof(k_anchor0), 0U},
};

static const xx_file_type_t k_types[] = {XX_FILE_TYPE_RTPATCH};

static Abstractformat *xx_rtpatch_search_open(xx_io_device *window)
XX_FORMAT_READER_OPEN_BODY(xx_rtpatch, reader, xx_rtpatch_create, window)

static void xx_rtpatch_search_close(Abstractformat *format)
XX_FORMAT_READER_CLOSE_BODY(xx_rtpatch, xx_rtpatch_free, format)

static const xx_format_search_desc k_desc = {
    k_types, sizeof(k_types) / sizeof(k_types[0]), k_anchors, sizeof(k_anchors) / sizeof(k_anchors[0]), xx_rtpatch_search_open, xx_rtpatch_search_close, false};

static xx_format_search_state *xx_rtpatch_create_format_search(xx_format_extractor *self, xx_io_device *device, const xx_list_s *options, xx_pd_struct *pd)
XX_FORMAT_SEARCH_CREATE_BODY(k_desc)

xx_format_extractor xx_rtpatch_extractor = XX_FORMAT_SEARCH_CALLBACKS(xx_rtpatch_create_format_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(rtpatch, k_desc)
/* END GENERATED ABSTRACT EXTRACTOR */
