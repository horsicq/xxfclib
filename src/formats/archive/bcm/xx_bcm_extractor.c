/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

/* xx_bcm_extractor.c - search raw data for BCM.
 *
 * Scans for:
 *   42 43 4D 21 at +0  ("BCM!", v1.10 and later)
 *   42 43 4D 31 at +0  ("BCM1", v1.00 .. v1.04)
 * Offset 0 is always tried as well.
 * Each candidate must be accepted by the bcm reader, which also measures it,
 * and named by the detector, both on a view that starts at the candidate.
 * See xx_format_extractor_engine.h.
 */

#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/archive/bcm/xx_bcm.h"

static const uint8_t k_anchor0[] = {0x42, 0x43, 0x4D, 0x21};
static const uint8_t k_anchor1[] = {0x42, 0x43, 0x4D, 0x31};

static const xx_format_search_anchor k_anchors[] = {
    {k_anchor0, sizeof(k_anchor0), 0U},
    {k_anchor1, sizeof(k_anchor1), 0U},
};

static const xx_file_type_t k_types[] = {XX_FILE_TYPE_BCM};

static Abstractformat *xx_bcm_search_open(xx_io_device *window)
XX_FORMAT_READER_OPEN_BODY(xx_bcm, reader, xx_bcm_create, window)

static void xx_bcm_search_close(Abstractformat *format)
XX_FORMAT_READER_CLOSE_BODY(xx_bcm, xx_bcm_free, format)

static const xx_format_search_desc k_desc = {
    k_types, sizeof(k_types) / sizeof(k_types[0]), k_anchors, sizeof(k_anchors) / sizeof(k_anchors[0]), xx_bcm_search_open, xx_bcm_search_close, false};

static xx_format_search_state *xx_bcm_create_format_search(xx_format_extractor *self, xx_io_device *device, const xx_list_s *options, xx_pd_struct *pd)
XX_FORMAT_SEARCH_CREATE_BODY(k_desc)

xx_format_extractor xx_bcm_extractor = XX_FORMAT_SEARCH_CALLBACKS(xx_bcm_create_format_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(bcm, k_desc)
/* END GENERATED ABSTRACT EXTRACTOR */
