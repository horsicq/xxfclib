/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

/* xx_lif_extractor.c - search raw data for LIF.
 *
 * Scans for:
 *   44 43 02 00 at +0  ("DC..")
 *   44 4C 02 00 at +0  ("DL..")
 * Offset 0 is always tried as well.
 * Each candidate must be accepted by the lif reader, which also measures it,
 * and named by the detector, both on a view that starts at the candidate.
 * See xx_format_extractor_engine.h.
 */

#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/archive/lif/xx_lif.h"

static const uint8_t k_anchor0[] = {0x44, 0x43, 0x02, 0x00};
static const uint8_t k_anchor1[] = {0x44, 0x4C, 0x02, 0x00};

static const xx_format_search_anchor k_anchors[] = {
    {k_anchor0, sizeof(k_anchor0), 0U},
    {k_anchor1, sizeof(k_anchor1), 0U},
};

static const xx_file_type_t k_types[] = {XX_FILE_TYPE_LIF};

static Abstractformat *xx_lif_search_open(xx_io_device *window)
XX_FORMAT_READER_OPEN_BODY(xx_lif, reader, xx_lif_create, window)

static void xx_lif_search_close(Abstractformat *format)
XX_FORMAT_READER_CLOSE_BODY(xx_lif, xx_lif_free, format)

static const xx_format_search_desc k_desc = {
    k_types, sizeof(k_types) / sizeof(k_types[0]), k_anchors, sizeof(k_anchors) / sizeof(k_anchors[0]), xx_lif_search_open, xx_lif_search_close, false};

static xx_format_search_state *xx_lif_create_format_search(xx_format_extractor *self, xx_io_device *device, const xx_list_s *options, xx_pd_struct *pd)
XX_FORMAT_SEARCH_CREATE_BODY(k_desc)

xx_format_extractor xx_lif_extractor = XX_FORMAT_SEARCH_CALLBACKS(xx_lif_create_format_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(lif, k_desc)
/* END GENERATED ABSTRACT EXTRACTOR */
