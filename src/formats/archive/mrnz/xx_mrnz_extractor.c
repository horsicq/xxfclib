/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

/* xx_mrnz_extractor.c - search raw data for MRNZ.
 *
 * Scans for:
 *   4D 52 4E 5A 88 F0 27 33 at +0  ("MRNZ..'3")
 * Offset 0 is always tried as well.
 * Each candidate must be accepted by the mrnz reader, which also measures it,
 * and named by the detector, both on a view that starts at the candidate.
 * See xx_format_extractor_engine.h.
 */

#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/archive/mrnz/xx_mrnz.h"

static const uint8_t k_anchor0[] = {0x4D, 0x52, 0x4E, 0x5A, 0x88, 0xF0, 0x27, 0x33};

static const xx_format_search_anchor k_anchors[] = {
    {k_anchor0, sizeof(k_anchor0), 0U},
};

static const xx_file_type_t k_types[] = {XX_FILE_TYPE_MRNZ};

static Abstractformat *xx_mrnz_search_open(xx_io_device *window)
XX_FORMAT_READER_OPEN_BODY(xx_mrnz, reader, xx_mrnz_create, window)

static void xx_mrnz_search_close(Abstractformat *format)
XX_FORMAT_READER_CLOSE_BODY(xx_mrnz, xx_mrnz_free, format)

static const xx_format_search_desc k_desc = {
    k_types, sizeof(k_types) / sizeof(k_types[0]), k_anchors, sizeof(k_anchors) / sizeof(k_anchors[0]), xx_mrnz_search_open, xx_mrnz_search_close, false};

static xx_format_search_state *xx_mrnz_create_format_search(xx_format_extractor *self, xx_io_device *device, const xx_list_s *options, xx_pd_struct *pd)
XX_FORMAT_SEARCH_CREATE_BODY(k_desc)

xx_format_extractor xx_mrnz_extractor = XX_FORMAT_SEARCH_CALLBACKS(xx_mrnz_create_format_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(mrnz, k_desc)
/* END GENERATED ABSTRACT EXTRACTOR */
