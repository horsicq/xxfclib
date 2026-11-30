/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

/* xx_dxbc_extractor.c - raw-data search for Microsoft DXBC.
 *
 * Candidates are nominated by a fixed signature; the reader validates the
 * structure and the detector must confirm the type before a find is returned.
 * See xx_format_extractor_engine.h for the shared bounded search engine.
 */

#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/executable/dxbc/xx_dxbc.h"

static const uint8_t k_anchor0[] = {0x44, 0x58, 0x42, 0x43};

static const xx_format_search_anchor k_anchors[] = {
    {k_anchor0, sizeof(k_anchor0), 0U},
};

static const xx_file_type_t k_types[] = {XX_FILE_TYPE_DXBC};

static Abstractformat *xx_dxbc_search_open(xx_io_device *window)
XX_FORMAT_READER_OPEN_BODY(xx_dxbc, reader, xx_dxbc_create, window)

static void xx_dxbc_search_close(Abstractformat *format)
XX_FORMAT_READER_CLOSE_BODY(xx_dxbc, xx_dxbc_free, format)

static const xx_format_search_desc k_desc = {
    k_types, sizeof(k_types) / sizeof(k_types[0]), k_anchors, sizeof(k_anchors) / sizeof(k_anchors[0]), xx_dxbc_search_open, xx_dxbc_search_close, false};

static xx_format_search_state *xx_dxbc_create_format_search(xx_format_extractor *self, xx_io_device *device, const xx_list_s *options, xx_pd_struct *pd)
XX_FORMAT_SEARCH_CREATE_BODY(k_desc)

xx_format_extractor xx_dxbc_extractor = XX_FORMAT_SEARCH_CALLBACKS(xx_dxbc_create_format_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(dxbc, k_desc)
/* END GENERATED ABSTRACT EXTRACTOR */
