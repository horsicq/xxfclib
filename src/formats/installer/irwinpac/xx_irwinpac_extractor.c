/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

/* xx_irwinpac_extractor.c - search raw data for IRWINPAC.
 *
 * Scans for:
 *   49 72 77 69 6E 50 61 63 14 00 at +0  ("IrwinPac..")
 * Offset 0 is always tried as well.
 * Each candidate must be accepted by the irwinpac reader, which also measures it,
 * and named by the detector, both on a view that starts at the candidate.
 * See xx_format_extractor_engine.h.
 */

#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/installer/irwinpac/xx_irwinpac.h"

static const uint8_t k_anchor0[] = {0x49, 0x72, 0x77, 0x69, 0x6E, 0x50, 0x61, 0x63, 0x14, 0x00};

static const xx_format_search_anchor k_anchors[] = {
    {k_anchor0, sizeof(k_anchor0), 0U},
};

static const xx_file_type_t k_types[] = {XX_FILE_TYPE_IRWINPAC};

static Abstractformat *xx_irwinpac_search_open(xx_io_device *window)
XX_FORMAT_READER_OPEN_BODY(xx_irwinpac, reader, xx_irwinpac_create, window)

static void xx_irwinpac_search_close(Abstractformat *format)
XX_FORMAT_READER_CLOSE_BODY(xx_irwinpac, xx_irwinpac_free, format)

static const xx_format_search_desc k_desc = {
    k_types, sizeof(k_types) / sizeof(k_types[0]), k_anchors, sizeof(k_anchors) / sizeof(k_anchors[0]), xx_irwinpac_search_open, xx_irwinpac_search_close, false};

static xx_format_search_state *xx_irwinpac_create_format_search(xx_format_extractor *self, xx_io_device *device, const xx_list_s *options, xx_pd_struct *pd)
XX_FORMAT_SEARCH_CREATE_BODY(k_desc)

xx_format_extractor xx_irwinpac_extractor = XX_FORMAT_SEARCH_CALLBACKS(xx_irwinpac_create_format_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(irwinpac, k_desc)
/* END GENERATED ABSTRACT EXTRACTOR */
