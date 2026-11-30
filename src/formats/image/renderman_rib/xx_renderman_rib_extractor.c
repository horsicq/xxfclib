/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

/* xx_renderman_rib_extractor.c - search raw data for renderman_rib.
 *
 * Candidates use a fixed signature and the full bounded reader validation.
 * Each candidate must be accepted by the renderman_rib reader, which also measures it,
 * and named by the detector, both on a view that starts at the candidate.
 * See xx_format_extractor_engine.h.
 */

#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/image/renderman_rib/xx_renderman_rib.h"

static const xx_file_type_t k_types[] = {XX_FILE_TYPE_RENDERMAN_RIB};

static Abstractformat *xx_renderman_rib_search_open(xx_io_device *window)
XX_FORMAT_READER_OPEN_BODY(xx_renderman_rib, reader, xx_renderman_rib_create, window)

static void xx_renderman_rib_search_close(Abstractformat *format)
XX_FORMAT_READER_CLOSE_BODY(xx_renderman_rib, xx_renderman_rib_free, format)

static const xx_format_search_desc k_desc = {k_types, sizeof(k_types) / sizeof(k_types[0]), NULL, 0U, xx_renderman_rib_search_open, xx_renderman_rib_search_close, false};

static xx_format_search_state *xx_renderman_rib_create_format_search(xx_format_extractor *self, xx_io_device *device, const xx_list_s *options, xx_pd_struct *pd)
XX_FORMAT_SEARCH_CREATE_BODY(k_desc)

xx_format_extractor xx_renderman_rib_extractor = XX_FORMAT_SEARCH_CALLBACKS(xx_renderman_rib_create_format_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(renderman_rib, k_desc)
/* END GENERATED ABSTRACT EXTRACTOR */
