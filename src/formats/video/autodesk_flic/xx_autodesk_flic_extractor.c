/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

/* xx_autodesk_flic_extractor.c - search raw data for autodesk_flic.
 *
 * Candidates use a fixed signature and the full bounded reader validation.
 * Each candidate must be accepted by the autodesk_flic reader, which also measures it,
 * and named by the detector, both on a view that starts at the candidate.
 * See xx_format_extractor_engine.h.
 */

#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/video/autodesk_flic/xx_autodesk_flic.h"

static const xx_file_type_t k_types[] = {XX_FILE_TYPE_AUTODESK_FLIC};

static Abstractformat *xx_autodesk_flic_search_open(xx_io_device *window)
XX_FORMAT_READER_OPEN_BODY(xx_autodesk_flic, reader, xx_autodesk_flic_create, window)

static void xx_autodesk_flic_search_close(Abstractformat *format)
XX_FORMAT_READER_CLOSE_BODY(xx_autodesk_flic, xx_autodesk_flic_free, format)

static const uint8_t anchor_0[] = {0x11, 0xaf};
static const uint8_t anchor_1[] = {0x12, 0xaf};
static const xx_format_search_anchor anchors[] = {{anchor_0, sizeof(anchor_0), 4}, {anchor_1, sizeof(anchor_1), 4}};

static const xx_format_search_desc k_desc = {k_types, sizeof(k_types) / sizeof(k_types[0]), anchors, 2U, xx_autodesk_flic_search_open, xx_autodesk_flic_search_close,
                                             false};

static xx_format_search_state *xx_autodesk_flic_create_format_search(xx_format_extractor *self, xx_io_device *device, const xx_list_s *options, xx_pd_struct *pd)
XX_FORMAT_SEARCH_CREATE_BODY(k_desc)

xx_format_extractor xx_autodesk_flic_extractor = XX_FORMAT_SEARCH_CALLBACKS(xx_autodesk_flic_create_format_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(autodesk_flic, k_desc)
/* END GENERATED ABSTRACT EXTRACTOR */
