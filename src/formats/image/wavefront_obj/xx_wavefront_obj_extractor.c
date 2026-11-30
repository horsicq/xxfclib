/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

/* xx_wavefront_obj_extractor.c - search raw data for wavefront_obj.
 *
 * Candidates use a fixed signature and the full bounded reader validation.
 * Each candidate must be accepted by the wavefront_obj reader, which also measures it,
 * and named by the detector, both on a view that starts at the candidate.
 * See xx_format_extractor_engine.h.
 */

#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/image/wavefront_obj/xx_wavefront_obj.h"

static const xx_file_type_t k_types[] = {XX_FILE_TYPE_WAVEFRONT_OBJ};

static Abstractformat *xx_wavefront_obj_search_open(xx_io_device *window)
XX_FORMAT_READER_OPEN_BODY(xx_wavefront_obj, reader, xx_wavefront_obj_create, window)

static void xx_wavefront_obj_search_close(Abstractformat *format)
XX_FORMAT_READER_CLOSE_BODY(xx_wavefront_obj, xx_wavefront_obj_free, format)

static const xx_format_search_desc k_desc = {k_types, sizeof(k_types) / sizeof(k_types[0]), NULL, 0U, xx_wavefront_obj_search_open, xx_wavefront_obj_search_close, false};

static xx_format_search_state *xx_wavefront_obj_create_format_search(xx_format_extractor *self, xx_io_device *device, const xx_list_s *options, xx_pd_struct *pd)
XX_FORMAT_SEARCH_CREATE_BODY(k_desc)

xx_format_extractor xx_wavefront_obj_extractor = XX_FORMAT_SEARCH_CALLBACKS(xx_wavefront_obj_create_format_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(wavefront_obj, k_desc)
/* END GENERATED ABSTRACT EXTRACTOR */
