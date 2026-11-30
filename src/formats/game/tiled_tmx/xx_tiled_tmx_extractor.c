/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

/* xx_tiled_tmx_extractor.c - search raw data for tiled_tmx.
 *
 * Candidates use a fixed signature and the full bounded reader validation.
 * Each candidate must be accepted by the tiled_tmx reader, which also measures it,
 * and named by the detector, both on a view that starts at the candidate.
 * See xx_format_extractor_engine.h.
 */

#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/game/tiled_tmx/xx_tiled_tmx.h"

static const xx_file_type_t k_types[] = {XX_FILE_TYPE_TILED_TMX};

static Abstractformat *xx_tiled_tmx_search_open(xx_io_device *window)
XX_FORMAT_READER_OPEN_BODY(xx_tiled_tmx, reader, xx_tiled_tmx_create, window)

static void xx_tiled_tmx_search_close(Abstractformat *format)
XX_FORMAT_READER_CLOSE_BODY(xx_tiled_tmx, xx_tiled_tmx_free, format)

static const xx_format_search_desc k_desc = {k_types, sizeof(k_types) / sizeof(k_types[0]), NULL, 0U, xx_tiled_tmx_search_open, xx_tiled_tmx_search_close, false};

static xx_format_search_state *xx_tiled_tmx_create_format_search(xx_format_extractor *self, xx_io_device *device, const xx_list_s *options, xx_pd_struct *pd)
XX_FORMAT_SEARCH_CREATE_BODY(k_desc)

xx_format_extractor xx_tiled_tmx_extractor = XX_FORMAT_SEARCH_CALLBACKS(xx_tiled_tmx_create_format_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(tiled_tmx, k_desc)
/* END GENERATED ABSTRACT EXTRACTOR */
