/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

/* xx_zz_extractor.c - search raw data for ZZ.
 *
 * Scans for:
 *   5A 5A 02 00 at +0  ("ZZ..")
 * Offset 0 is always tried as well.
 * Each candidate must be accepted by the zz reader, which also measures it,
 * and named by the detector, both on a view that starts at the candidate.
 * See xx_format_extractor_engine.h.
 */

#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/archive/zz/xx_zz.h"

static const uint8_t k_anchor0[] = {0x5A, 0x5A, 0x02, 0x00};

static const xx_format_search_anchor k_anchors[] = {
    {k_anchor0, sizeof(k_anchor0), 0U},
};

static const xx_file_type_t k_types[] = {XX_FILE_TYPE_ZZ};

static Abstractformat *xx_zz_search_open(xx_io_device *window)
XX_FORMAT_READER_OPEN_BODY(xx_zz, reader, xx_zz_create, window)

static void xx_zz_search_close(Abstractformat *format)
XX_FORMAT_READER_CLOSE_BODY(xx_zz, xx_zz_free, format)

static const xx_format_search_desc k_desc = {
    k_types, sizeof(k_types) / sizeof(k_types[0]), k_anchors, sizeof(k_anchors) / sizeof(k_anchors[0]), xx_zz_search_open, xx_zz_search_close, false};

static xx_format_search_state *xx_zz_create_format_search(xx_format_extractor *self, xx_io_device *device, const xx_list_s *options, xx_pd_struct *pd)
XX_FORMAT_SEARCH_CREATE_BODY(k_desc)

xx_format_extractor xx_zz_extractor = XX_FORMAT_SEARCH_CALLBACKS(xx_zz_create_format_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(zz, k_desc)
/* END GENERATED ABSTRACT EXTRACTOR */
