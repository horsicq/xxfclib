/* Copyright (c) 2026 hors<horsicq@gmail.com> */

/* SPDX-License-Identifier: MIT. Validated signature search. */
#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/audio/interplay_acm/xx_interplay_acm.h"
#ifndef INTERPLAY_ACM
#define XX_FILE_TYPE_INTERPLAY_ACM ((xx_file_type_t)1508)
#endif
static const xx_file_type_t types[] = {XX_FILE_TYPE_INTERPLAY_ACM};
static Abstractformat *open_reader(xx_io_device *d)
XX_FORMAT_READER_OPEN_BODY(xx_interplay_acm, r, xx_interplay_acm_create, d)
static void close_reader(Abstractformat *f)
XX_FORMAT_READER_CLOSE_BODY(xx_interplay_acm, xx_interplay_acm_free, f)
static const uint8_t bytes_0[] = {0x97, 0x28, 0x03, 0x01};
static const xx_format_search_anchor anchors[] = {{bytes_0, sizeof(bytes_0), 0}};
static const xx_format_search_desc desc = {types, 1U, anchors, sizeof(anchors) / sizeof(anchors[0]), open_reader, close_reader, false};
static xx_format_search_state *create_search(xx_format_extractor *x, xx_io_device *d, const xx_list_s *o, xx_pd_struct *pd)
XX_FORMAT_SEARCH_CREATE_BODY_PARAMS(desc, x, d, o, pd)
xx_format_extractor xx_interplay_acm_extractor = XX_FORMAT_SEARCH_CALLBACKS(create_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(interplay_acm, desc)
/* END GENERATED ABSTRACT EXTRACTOR */
