/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

/* xx_photoshop_pat_extractor.c - search raw data for photoshop_pat.
 *
 * Candidates use a fixed signature and the full bounded reader validation.
 * Each candidate must be accepted by the photoshop_pat reader, which also measures it,
 * and named by the detector, both on a view that starts at the candidate.
 * See xx_format_extractor_engine.h.
 */

#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/image/photoshop_pat/xx_photoshop_pat.h"

static const xx_file_type_t k_types[] = {XX_FILE_TYPE_PHOTOSHOP_PAT};

static Abstractformat *xx_photoshop_pat_search_open(xx_io_device *window)
XX_FORMAT_READER_OPEN_BODY(xx_photoshop_pat, reader, xx_photoshop_pat_create, window)

static void xx_photoshop_pat_search_close(Abstractformat *format)
XX_FORMAT_READER_CLOSE_BODY(xx_photoshop_pat, xx_photoshop_pat_free, format)

static const uint8_t anchor_bytes[] = {0x38, 0x42, 0x50, 0x54};
static const xx_format_search_anchor anchors[] = {{anchor_bytes, sizeof(anchor_bytes), 0}};

static const xx_format_search_desc k_desc = {k_types, sizeof(k_types) / sizeof(k_types[0]), anchors, 1U, xx_photoshop_pat_search_open, xx_photoshop_pat_search_close,
                                             false};

static xx_format_search_state *xx_photoshop_pat_create_format_search(xx_format_extractor *self, xx_io_device *device, const xx_list_s *options, xx_pd_struct *pd)
XX_FORMAT_SEARCH_CREATE_BODY(k_desc)

xx_format_extractor xx_photoshop_pat_extractor = XX_FORMAT_SEARCH_CALLBACKS(xx_photoshop_pat_create_format_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(photoshop_pat, k_desc)
/* END GENERATED ABSTRACT EXTRACTOR */
