/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

/* Search candidates are validated by both the reader and the detector.
 * Formats without a fixed signature are considered at offset zero only.
 * See ../xx_format_extractor_engine.h.
 */
#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/other/pem/xx_pem.h"

static const uint8_t k_anchor0[] = {0x2D, 0x2D, 0x2D, 0x2D, 0x2D, 0x42, 0x45, 0x47, 0x49, 0x4E, 0x20};

static const xx_format_search_anchor k_anchors[] = {
    {k_anchor0, sizeof(k_anchor0), 0U},
};

static const xx_file_type_t k_types[] = {XX_FILE_TYPE_PEM};

static Abstractformat *xx_pem_search_open(xx_io_device *window)
XX_FORMAT_READER_OPEN_BODY(xx_pem, reader, xx_pem_create, window)
static void xx_pem_search_close(Abstractformat *format)
XX_FORMAT_READER_CLOSE_BODY(xx_pem, xx_pem_free, format)
static const xx_format_search_desc k_desc = {
    k_types, sizeof(k_types) / sizeof(k_types[0]), k_anchors, sizeof(k_anchors) / sizeof(k_anchors[0]), xx_pem_search_open, xx_pem_search_close, false};
static xx_format_search_state *xx_pem_search_create(xx_format_extractor *self, xx_io_device *device, const xx_list_s *options, xx_pd_struct *pd)
XX_FORMAT_SEARCH_CREATE_BODY(k_desc)
xx_format_extractor xx_pem_extractor = XX_FORMAT_SEARCH_CALLBACKS(xx_pem_search_create);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(pem, k_desc)
/* END GENERATED ABSTRACT EXTRACTOR */
