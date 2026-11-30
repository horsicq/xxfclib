/* Copyright (c) 2026 hors<horsicq@gmail.com> */

/* SPDX-License-Identifier: MIT. Bounded primary-format component search. */
#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/game/nintendo_fds/xx_nintendo_fds.h"
static const xx_file_type_t types[] = {XX_FILE_TYPE_NINTENDO_FDS};
static Abstractformat *open_reader(xx_io_device *d)
XX_FORMAT_READER_OPEN_BODY(xx_nintendo_fds, r, xx_nintendo_fds_create, d)
static void close_reader(Abstractformat *f)
XX_FORMAT_READER_CLOSE_BODY(xx_nintendo_fds, xx_nintendo_fds_free, f)
static const uint8_t bytes_0[] = {0x46, 0x44, 0x53, 0x1a};
static const xx_format_search_anchor anchors[] = {{bytes_0, sizeof(bytes_0), 0}};
static const xx_format_search_desc desc = {types, 1U, anchors, 1U, open_reader, close_reader, false};
static xx_format_search_state *create_search(xx_format_extractor *x, xx_io_device *d, const xx_list_s *o, xx_pd_struct *pd)
XX_FORMAT_SEARCH_CREATE_BODY_PARAMS(desc, x, d, o, pd)
xx_format_extractor xx_nintendo_fds_extractor = XX_FORMAT_SEARCH_CALLBACKS(create_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(nintendo_fds, desc)
/* END GENERATED ABSTRACT EXTRACTOR */
