/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

/* xx_cfe_extractor.c - raw-data search for Broadcom CFE.
 *
 * Candidates are nominated by a fixed signature; the reader validates the
 * structure and the detector must confirm the type before a find is returned.
 * See xx_format_extractor_engine.h for the shared bounded search engine.
 */

#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/firmware/cfe/xx_cfe.h"

static const uint8_t k_anchor0[] = {0x43, 0x46, 0x45, 0x31, 0x43, 0x46, 0x45, 0x31};

static const uint8_t k_flash_anchor[] = {0x43, 0x46, 0x45, 0x31};

static const xx_format_search_anchor k_anchors[] = {
    {k_flash_anchor, sizeof(k_flash_anchor), 0U},
    {k_anchor0, sizeof(k_anchor0), 28U},
};

static const xx_file_type_t k_types[] = {XX_FILE_TYPE_CFE};

static Abstractformat *xx_cfe_search_open(xx_io_device *window)
XX_FORMAT_READER_OPEN_BODY(xx_cfe, reader, xx_cfe_create, window)

static void xx_cfe_search_close(Abstractformat *format)
XX_FORMAT_READER_CLOSE_BODY(xx_cfe, xx_cfe_free, format)

static const xx_format_search_desc k_desc = {
    k_types, sizeof(k_types) / sizeof(k_types[0]), k_anchors, sizeof(k_anchors) / sizeof(k_anchors[0]), xx_cfe_search_open, xx_cfe_search_close, false};

static xx_format_search_state *xx_cfe_create_format_search(xx_format_extractor *self, xx_io_device *device, const xx_list_s *options, xx_pd_struct *pd)
XX_FORMAT_SEARCH_CREATE_BODY(k_desc)

xx_format_extractor xx_cfe_extractor = XX_FORMAT_SEARCH_CALLBACKS(xx_cfe_create_format_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(cfe, k_desc)
/* END GENERATED ABSTRACT EXTRACTOR */
