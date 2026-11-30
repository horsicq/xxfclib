/* Copyright (c) 2026 hors<horsicq@gmail.com> */

/* SPDX-License-Identifier: MIT. */
#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/audio/abylight_strm/xx_abylight_strm.h"
#ifndef ABYLIGHT_STRM
#define XX_FILE_TYPE_ABYLIGHT_STRM ((xx_file_type_t)1542)
#endif
static const xx_file_type_t types[] = {XX_FILE_TYPE_ABYLIGHT_STRM};
static const uint8_t a0[] = {'S', 'T', 'R', 'M', 0xe8, 0x03, 0x00, 0x00};
static const xx_format_search_anchor anchors[] = {{a0, sizeof(a0), 0}};
static Abstractformat *open_reader(xx_io_device *d)
XX_FORMAT_READER_OPEN_BODY(xx_abylight_strm, r, xx_abylight_strm_create, d)
static void close_reader(Abstractformat *f)
XX_FORMAT_READER_CLOSE_BODY(xx_abylight_strm, xx_abylight_strm_free, f)
static const xx_format_search_desc desc = {types, 1U, anchors, 1U, open_reader, close_reader, false};
static xx_format_search_state *create_search(xx_format_extractor *self, xx_io_device *d, const xx_list_s *o, xx_pd_struct *pd)
XX_FORMAT_SEARCH_CREATE_BODY_PARAMS(desc, self, d, o, pd)
xx_format_extractor xx_abylight_strm_extractor = XX_FORMAT_SEARCH_CALLBACKS(create_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(abylight_strm, desc)
/* END GENERATED ABSTRACT EXTRACTOR */
