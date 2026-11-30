/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * Layout reference: ../XArchive/Algos/xdearkmodule_lha_p.cpp
 * Bounded independent carrier/container parser. No payload execution.
 */
#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/archive/pmarc_sfx/xx_pmarc_sfx.h"
static const xx_file_type_t types[] = {XX_FILE_TYPE_PMARC_SFX};
static const uint8_t a0[] = {0x18, 0x0a};
static const uint8_t a1[] = {0x18, 0x79};
static const uint8_t a2[] = {0xeb, 0x18};
static const uint8_t a3[] = {0x18, 0x52};
static const xx_format_search_anchor anchors[] = {{a0, sizeof(a0), 0}, {a1, sizeof(a1), 0}, {a2, sizeof(a2), 0}, {a3, sizeof(a3), 0}};
static Abstractformat *open_reader(xx_io_device *d)
XX_FORMAT_READER_OPEN_BODY(xx_pmarc_sfx, r, xx_pmarc_sfx_create, d)
static void close_reader(Abstractformat *f)
XX_FORMAT_READER_CLOSE_BODY(xx_pmarc_sfx, xx_pmarc_sfx_free, f)
static const xx_format_search_desc desc = {types, 1U, anchors, sizeof(anchors) / sizeof(anchors[0]), open_reader, close_reader, false};
static xx_format_search_state *create_search(xx_format_extractor *self, xx_io_device *d, const xx_list_s *o, xx_pd_struct *pd)
XX_FORMAT_SEARCH_CREATE_BODY_PARAMS(desc, self, d, o, pd)
xx_format_extractor xx_pmarc_sfx_extractor = XX_FORMAT_SEARCH_CALLBACKS(create_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(pmarc_sfx, desc)
/* END GENERATED ABSTRACT EXTRACTOR */
