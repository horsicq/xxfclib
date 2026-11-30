/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

/* xx_qnxbase_extractor.c - search raw data for QNXBASE.
 *
 * Scans for:
 *   EB 4C 44 44 44 44 at +0  (".LDDDD")
 * Offset 0 is always tried as well.
 * Each candidate must be accepted by the qnxbase reader, which also measures it,
 * and named by the detector, both on a view that starts at the candidate.
 * See xx_format_extractor_engine.h.
 */

#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/firmware/qnxbase/xx_qnxbase.h"

static const uint8_t k_anchor0[] = {0xEB, 0x4C, 0x44, 0x44, 0x44, 0x44};

static const xx_format_search_anchor k_anchors[] = {
    {k_anchor0, sizeof(k_anchor0), 0U},
};

static const xx_file_type_t k_types[] = {XX_FILE_TYPE_QNXBASE};

static Abstractformat *xx_qnxbase_search_open(xx_io_device *window)
XX_FORMAT_READER_OPEN_BODY(xx_qnxbase, reader, xx_qnxbase_create, window)

static void xx_qnxbase_search_close(Abstractformat *format)
XX_FORMAT_READER_CLOSE_BODY(xx_qnxbase, xx_qnxbase_free, format)

static const xx_format_search_desc k_desc = {
    k_types, sizeof(k_types) / sizeof(k_types[0]), k_anchors, sizeof(k_anchors) / sizeof(k_anchors[0]), xx_qnxbase_search_open, xx_qnxbase_search_close, false};

static xx_format_search_state *xx_qnxbase_create_format_search(xx_format_extractor *self, xx_io_device *device, const xx_list_s *options, xx_pd_struct *pd)
XX_FORMAT_SEARCH_CREATE_BODY(k_desc)

xx_format_extractor xx_qnxbase_extractor = XX_FORMAT_SEARCH_CALLBACKS(xx_qnxbase_create_format_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(qnxbase, k_desc)
/* END GENERATED ABSTRACT EXTRACTOR */
