/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

/* xx_cpx_extractor.c - search raw data for CPX.
 *
 * Scans for:
 *   28 16 27 93 at +0  ("(.'.")
 *   2A 16 27 93 at +0  ("..'.")
 *   2C 16 27 93 at +0  (",.'.")
 * Offset 0 is always tried as well.
 * Each candidate must be accepted by the cpx reader, which also measures it,
 * and named by the detector, both on a view that starts at the candidate.
 * See xx_format_extractor_engine.h.
 */

#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/archive/cpx/xx_cpx.h"

static const uint8_t k_anchor0[] = {0x28, 0x16, 0x27, 0x93};
static const uint8_t k_anchor1[] = {0x2A, 0x16, 0x27, 0x93};
static const uint8_t k_anchor2[] = {0x2C, 0x16, 0x27, 0x93};

static const xx_format_search_anchor k_anchors[] = {
    {k_anchor0, sizeof(k_anchor0), 0U},
    {k_anchor1, sizeof(k_anchor1), 0U},
    {k_anchor2, sizeof(k_anchor2), 0U},
};

static const xx_file_type_t k_types[] = {XX_FILE_TYPE_CPX};

static Abstractformat *xx_cpx_search_open(xx_io_device *window)
XX_FORMAT_READER_OPEN_BODY(xx_cpx, reader, xx_cpx_create, window)

static void xx_cpx_search_close(Abstractformat *format)
XX_FORMAT_READER_CLOSE_BODY(xx_cpx, xx_cpx_free, format)

static const xx_format_search_desc k_desc = {
    k_types, sizeof(k_types) / sizeof(k_types[0]), k_anchors, sizeof(k_anchors) / sizeof(k_anchors[0]), xx_cpx_search_open, xx_cpx_search_close, false};

static xx_format_search_state *xx_cpx_create_format_search(xx_format_extractor *self, xx_io_device *device, const xx_list_s *options, xx_pd_struct *pd)
XX_FORMAT_SEARCH_CREATE_BODY(k_desc)

xx_format_extractor xx_cpx_extractor = XX_FORMAT_SEARCH_CALLBACKS(xx_cpx_create_format_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(cpx, k_desc)
/* END GENERATED ABSTRACT EXTRACTOR */
