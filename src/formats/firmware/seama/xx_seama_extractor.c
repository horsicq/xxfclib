/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

/* xx_seama_extractor.c - search raw data for SEAMA.
 *
 * Scans for:
 *   5E A3 A4 17 at +0  ("^...")
 * Offset 0 is always tried as well.
 * Each candidate must be accepted by the seama reader, which also measures it,
 * and named by the detector, both on a view that starts at the candidate.
 * See xx_format_extractor_engine.h.
 */

#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/firmware/seama/xx_seama.h"

static const uint8_t k_anchor0[] = {0x5E, 0xA3, 0xA4, 0x17};

static const xx_format_search_anchor k_anchors[] = {
    {k_anchor0, sizeof(k_anchor0), 0U},
};

static const xx_file_type_t k_types[] = {XX_FILE_TYPE_SEAMA};

static Abstractformat *xx_seama_search_open(xx_io_device *window)
XX_FORMAT_READER_OPEN_BODY(xx_seama, reader, xx_seama_create, window)

static void xx_seama_search_close(Abstractformat *format)
XX_FORMAT_READER_CLOSE_BODY(xx_seama, xx_seama_free, format)

static const xx_format_search_desc k_desc = {
    k_types, sizeof(k_types) / sizeof(k_types[0]), k_anchors, sizeof(k_anchors) / sizeof(k_anchors[0]), xx_seama_search_open, xx_seama_search_close, false};

static xx_format_search_state *xx_seama_create_format_search(xx_format_extractor *self, xx_io_device *device, const xx_list_s *options, xx_pd_struct *pd)
XX_FORMAT_SEARCH_CREATE_BODY(k_desc)

xx_format_extractor xx_seama_extractor = XX_FORMAT_SEARCH_CALLBACKS(xx_seama_create_format_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(seama, k_desc)
/* END GENERATED ABSTRACT EXTRACTOR */
