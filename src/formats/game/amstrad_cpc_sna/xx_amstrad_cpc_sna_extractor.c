/* Copyright (c) 2026 hors<horsicq@gmail.com> */

/* SPDX-License-Identifier: MIT. Validated original-component search. */
#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/game/amstrad_cpc_sna/xx_amstrad_cpc_sna.h"
static const xx_file_type_t types[] = {XX_FILE_TYPE_AMSTRAD_CPC_SNA};
static Abstractformat *open_reader(xx_io_device *d)
XX_FORMAT_READER_OPEN_BODY(xx_amstrad_cpc_sna, r, xx_amstrad_cpc_sna_create, d)
static void close_reader(Abstractformat *f)
XX_FORMAT_READER_CLOSE_BODY(xx_amstrad_cpc_sna, xx_amstrad_cpc_sna_free, f)
static const uint8_t bytes_0[] = {0x4d, 0x56, 0x20, 0x2d, 0x20, 0x53, 0x4e, 0x41};
static const xx_format_search_anchor anchors[] = {{bytes_0, sizeof(bytes_0), 0}};
static const xx_format_search_desc desc = {types, 1U, anchors, 1U, open_reader, close_reader, false};
static xx_format_search_state *create_search(xx_format_extractor *x, xx_io_device *d, const xx_list_s *o, xx_pd_struct *pd)
XX_FORMAT_SEARCH_CREATE_BODY_PARAMS(desc, x, d, o, pd)
xx_format_extractor xx_amstrad_cpc_sna_extractor = XX_FORMAT_SEARCH_CALLBACKS(create_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(amstrad_cpc_sna, desc)
/* END GENERATED ABSTRACT EXTRACTOR */
