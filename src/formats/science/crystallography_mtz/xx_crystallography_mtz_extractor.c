/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

/* xx_crystallography_mtz_extractor.c - search raw data for crystallography_mtz.
 *
 * Candidates use a fixed signature and the full bounded reader validation.
 * Each candidate must be accepted by the crystallography_mtz reader, which also measures it,
 * and named by the detector, both on a view that starts at the candidate.
 * See xx_format_extractor_engine.h.
 */

#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/science/crystallography_mtz/xx_crystallography_mtz.h"

static const xx_file_type_t k_types[] = {XX_FILE_TYPE_CRYSTALLOGRAPHY_MTZ};

static Abstractformat *xx_crystallography_mtz_search_open(xx_io_device *window)
XX_FORMAT_READER_OPEN_BODY(xx_crystallography_mtz, reader, xx_crystallography_mtz_create, window)

static void xx_crystallography_mtz_search_close(Abstractformat *format)
XX_FORMAT_READER_CLOSE_BODY(xx_crystallography_mtz, xx_crystallography_mtz_free, format)

static const uint8_t anchor_bytes[] = {0x4d, 0x54, 0x5a, 0x20};
static const xx_format_search_anchor anchors[] = {{anchor_bytes, sizeof(anchor_bytes), 0}};

static const xx_format_search_desc k_desc = {
    k_types, sizeof(k_types) / sizeof(k_types[0]), anchors, 1U, xx_crystallography_mtz_search_open, xx_crystallography_mtz_search_close, false};

static xx_format_search_state *xx_crystallography_mtz_create_format_search(xx_format_extractor *self, xx_io_device *device, const xx_list_s *options, xx_pd_struct *pd)
XX_FORMAT_SEARCH_CREATE_BODY(k_desc)

xx_format_extractor xx_crystallography_mtz_extractor = XX_FORMAT_SEARCH_CALLBACKS(xx_crystallography_mtz_create_format_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(crystallography_mtz, k_desc)
/* END GENERATED ABSTRACT EXTRACTOR */
