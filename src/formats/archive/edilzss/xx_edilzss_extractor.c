/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

/* xx_edilzss_extractor.c - search raw data for EDILZSS.
 *
 * Scans for:
 *   45 44 49 4C 5A 53 53 31 at +0  ("EDILZSS1")
 *   45 44 49 4C 5A 53 53 32 at +0  ("EDILZSS2")
 * Offset 0 is always tried as well.
 * Each candidate must be accepted by the edilzss reader, which also measures it,
 * and named by the detector, both on a view that starts at the candidate.
 * See xx_format_extractor_engine.h.
 */

#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/archive/edilzss/xx_edilzss.h"

static const uint8_t k_anchor0[] = {0x45, 0x44, 0x49, 0x4C, 0x5A, 0x53, 0x53, 0x31};
static const uint8_t k_anchor1[] = {0x45, 0x44, 0x49, 0x4C, 0x5A, 0x53, 0x53, 0x32};

static const xx_format_search_anchor k_anchors[] = {
    {k_anchor0, sizeof(k_anchor0), 0U},
    {k_anchor1, sizeof(k_anchor1), 0U},
};

static const xx_file_type_t k_types[] = {XX_FILE_TYPE_EDILZSS};

static Abstractformat *xx_edilzss_search_open(xx_io_device *window)
XX_FORMAT_READER_OPEN_BODY(xx_edilzss, reader, xx_edilzss_create, window)

static void xx_edilzss_search_close(Abstractformat *format)
XX_FORMAT_READER_CLOSE_BODY(xx_edilzss, xx_edilzss_free, format)

static const xx_format_search_desc k_desc = {
    k_types, sizeof(k_types) / sizeof(k_types[0]), k_anchors, sizeof(k_anchors) / sizeof(k_anchors[0]), xx_edilzss_search_open, xx_edilzss_search_close, false};

static xx_format_search_state *xx_edilzss_create_format_search(xx_format_extractor *self, xx_io_device *device, const xx_list_s *options, xx_pd_struct *pd)
XX_FORMAT_SEARCH_CREATE_BODY(k_desc)

xx_format_extractor xx_edilzss_extractor = XX_FORMAT_SEARCH_CALLBACKS(xx_edilzss_create_format_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(edilzss, k_desc)
/* END GENERATED ABSTRACT EXTRACTOR */
