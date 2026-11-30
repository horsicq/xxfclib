/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

/* xx_cue_extractor.c - raw-data search for CDRWIN CUE sheet.
 *
 * This format has no fixed start signature. Search probes offset zero only;
 * the reader validates its structure and the detector must confirm the type.
 * See xx_format_extractor_engine.h for the shared bounded search engine.
 */

#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/filesystem/cue/xx_cue.h"

static const xx_file_type_t k_types[] = {XX_FILE_TYPE_CUE};

static Abstractformat *xx_cue_search_open(xx_io_device *window)
XX_FORMAT_READER_OPEN_BODY(xx_cue, reader, xx_cue_create, window)

static void xx_cue_search_close(Abstractformat *format)
XX_FORMAT_READER_CLOSE_BODY(xx_cue, xx_cue_free, format)

static const xx_format_search_desc k_desc = {k_types, sizeof(k_types) / sizeof(k_types[0]), NULL, 0U, xx_cue_search_open, xx_cue_search_close, false};

static xx_format_search_state *xx_cue_create_format_search(xx_format_extractor *self, xx_io_device *device, const xx_list_s *options, xx_pd_struct *pd)
XX_FORMAT_SEARCH_CREATE_BODY(k_desc)

xx_format_extractor xx_cue_extractor = XX_FORMAT_SEARCH_CALLBACKS(xx_cue_create_format_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(cue, k_desc)
/* END GENERATED ABSTRACT EXTRACTOR */
