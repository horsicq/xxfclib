/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

/* xx_pvr_extractor.c - search raw data for pvr.
 *
 * Candidates use a fixed signature and the full bounded reader validation.
 * Each candidate must be accepted by the pvr reader, which also measures it,
 * and named by the detector, both on a view that starts at the candidate.
 * See xx_format_extractor_engine.h.
 */

#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/image/pvr/xx_pvr.h"

static const xx_file_type_t k_types[] = {XX_FILE_TYPE_PVR};

static Abstractformat *xx_pvr_search_open(xx_io_device *window)
XX_FORMAT_READER_OPEN_BODY(xx_pvr, reader, xx_pvr_create, window)

static void xx_pvr_search_close(Abstractformat *format)
XX_FORMAT_READER_CLOSE_BODY(xx_pvr, xx_pvr_free, format)

static const uint8_t anchor_bytes[] = {0x50, 0x56, 0x52, 0x03};
static const uint8_t reverse_bytes[] = {0x03, 0x52, 0x56, 0x50};
static const xx_format_search_anchor anchors[] = {{anchor_bytes, sizeof(anchor_bytes), 0}, {reverse_bytes, sizeof(reverse_bytes), 0}};

static const xx_format_search_desc k_desc = {k_types, sizeof(k_types) / sizeof(k_types[0]), anchors, 2U, xx_pvr_search_open, xx_pvr_search_close, false};

static xx_format_search_state *xx_pvr_create_format_search(xx_format_extractor *self, xx_io_device *device, const xx_list_s *options, xx_pd_struct *pd)
XX_FORMAT_SEARCH_CREATE_BODY(k_desc)

xx_format_extractor xx_pvr_extractor = XX_FORMAT_SEARCH_CALLBACKS(xx_pvr_create_format_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(pvr, k_desc)
/* END GENERATED ABSTRACT EXTRACTOR */
