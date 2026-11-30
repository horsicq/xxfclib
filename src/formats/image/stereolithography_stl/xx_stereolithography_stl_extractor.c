/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

/* xx_stereolithography_stl_extractor.c - search raw data for stereolithography_stl.
 *
 * Candidates use a fixed signature and the full bounded reader validation.
 * Each candidate must be accepted by the stereolithography_stl reader, which also measures it,
 * and named by the detector, both on a view that starts at the candidate.
 * See xx_format_extractor_engine.h.
 */

#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/image/stereolithography_stl/xx_stereolithography_stl.h"

static const xx_file_type_t k_types[] = {XX_FILE_TYPE_STEREOLITHOGRAPHY_STL};

static Abstractformat *xx_stereolithography_stl_search_open(xx_io_device *window)
XX_FORMAT_READER_OPEN_BODY(xx_stereolithography_stl, reader, xx_stereolithography_stl_create, window)

static void xx_stereolithography_stl_search_close(Abstractformat *format)
XX_FORMAT_READER_CLOSE_BODY(xx_stereolithography_stl, xx_stereolithography_stl_free, format)

static const xx_format_search_desc k_desc = {
    k_types, sizeof(k_types) / sizeof(k_types[0]), NULL, 0U, xx_stereolithography_stl_search_open, xx_stereolithography_stl_search_close, false};

static xx_format_search_state *xx_stereolithography_stl_create_format_search(xx_format_extractor *self, xx_io_device *device, const xx_list_s *options, xx_pd_struct *pd)
XX_FORMAT_SEARCH_CREATE_BODY(k_desc)

xx_format_extractor xx_stereolithography_stl_extractor = XX_FORMAT_SEARCH_CALLBACKS(xx_stereolithography_stl_create_format_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(stereolithography_stl, k_desc)
/* END GENERATED ABSTRACT EXTRACTOR */
