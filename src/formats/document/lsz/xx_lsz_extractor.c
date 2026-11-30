/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

/* xx_lsz_extractor.c - search raw data for LSZ.
 *
 * Scans for:
 *   37 F0 FF FF 00 03 at +0  ("7.....")
 * Offset 0 is always tried as well.
 * Each candidate must be accepted by the lsz reader, which also measures it,
 * and named by the detector, both on a view that starts at the candidate.
 * See xx_format_extractor_engine.h.
 */

#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/document/lsz/xx_lsz.h"

static const uint8_t k_anchor0[] = {0x37, 0xF0, 0xFF, 0xFF, 0x00, 0x03};

static const xx_format_search_anchor k_anchors[] = {
    {k_anchor0, sizeof(k_anchor0), 0U},
};

static const xx_file_type_t k_types[] = {XX_FILE_TYPE_LSZ};

static Abstractformat *xx_lsz_search_open(xx_io_device *window)
XX_FORMAT_READER_OPEN_BODY(xx_lsz, reader, xx_lsz_create, window)

static void xx_lsz_search_close(Abstractformat *format)
XX_FORMAT_READER_CLOSE_BODY(xx_lsz, xx_lsz_free, format)

static const xx_format_search_desc k_desc = {
    k_types, sizeof(k_types) / sizeof(k_types[0]), k_anchors, sizeof(k_anchors) / sizeof(k_anchors[0]), xx_lsz_search_open, xx_lsz_search_close, false};

static xx_format_search_state *xx_lsz_create_format_search(xx_format_extractor *self, xx_io_device *device, const xx_list_s *options, xx_pd_struct *pd)
XX_FORMAT_SEARCH_CREATE_BODY(k_desc)

xx_format_extractor xx_lsz_extractor = XX_FORMAT_SEARCH_CALLBACKS(xx_lsz_create_format_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(lsz, k_desc)
/* END GENERATED ABSTRACT EXTRACTOR */
