/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

/* xx_ecos_extractor.c - search raw data for eCos kernel.
 *
 * Scans for:
 *   40 1A 68 00 at +0  ("@.h.")
 *   00 68 1A 40 at +0  (".h.@")
 * Offset 0 is always tried as well.
 * Each candidate must be accepted by the ecos reader, which also measures it,
 * and named by the detector, both on a view that starts at the candidate.
 * See xx_format_extractor_engine.h.
 */

#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/firmware/ecos/xx_ecos.h"

static const uint8_t k_anchor0[] = {0x40, 0x1A, 0x68, 0x00};
static const uint8_t k_anchor1[] = {0x00, 0x68, 0x1A, 0x40};

static const xx_format_search_anchor k_anchors[] = {
    {k_anchor0, sizeof(k_anchor0), 0U},
    {k_anchor1, sizeof(k_anchor1), 0U},
};

static const xx_file_type_t k_types[] = {XX_FILE_TYPE_ECOS};

static Abstractformat *xx_ecos_search_open(xx_io_device *window)
XX_FORMAT_READER_OPEN_BODY(xx_ecos, reader, xx_ecos_create, window)

static void xx_ecos_search_close(Abstractformat *format)
XX_FORMAT_READER_CLOSE_BODY(xx_ecos, xx_ecos_free, format)

static const xx_format_search_desc k_desc = {
    k_types, sizeof(k_types) / sizeof(k_types[0]), k_anchors, sizeof(k_anchors) / sizeof(k_anchors[0]), xx_ecos_search_open, xx_ecos_search_close, false};

static xx_format_search_state *xx_ecos_create_format_search(xx_format_extractor *self, xx_io_device *device, const xx_list_s *options, xx_pd_struct *pd)
XX_FORMAT_SEARCH_CREATE_BODY(k_desc)

xx_format_extractor xx_ecos_extractor = XX_FORMAT_SEARCH_CALLBACKS(xx_ecos_create_format_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(ecos, k_desc)
/* END GENERATED ABSTRACT EXTRACTOR */
