/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * Layout reference: https://github.com/JKAnderson/SoulsFormats/blob/master/SoulsFormats/Binder/BND3/BND3.cs
 * Independent bounded parser; borrowed source device; safe numbered outputs.
 */
#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/game/fromsoftware_binder/xx_fromsoftware_binder.h"
static const xx_file_type_t types[] = {XX_FILE_TYPE_FROMSOFTWARE_BINDER};
static const uint8_t a0[] = {0x42, 0x4e, 0x44, 0x33};
static const uint8_t a1[] = {0x42, 0x4e, 0x44, 0x34};
static const xx_format_search_anchor anchors[] = {{a0, sizeof(a0), 0}, {a1, sizeof(a1), 0}};
static Abstractformat *open_reader(xx_io_device *d)
XX_FORMAT_READER_OPEN_BODY(xx_fromsoftware_binder, r, xx_fromsoftware_binder_create, d)
static void close_reader(Abstractformat *f)
XX_FORMAT_READER_CLOSE_BODY(xx_fromsoftware_binder, xx_fromsoftware_binder_free, f)
static const xx_format_search_desc desc = {types, 1U, anchors, sizeof(anchors) / sizeof(anchors[0]), open_reader, close_reader, false};
static xx_format_search_state *create_search(xx_format_extractor *self, xx_io_device *d, const xx_list_s *o, xx_pd_struct *pd)
XX_FORMAT_SEARCH_CREATE_BODY_PARAMS(desc, self, d, o, pd)
xx_format_extractor xx_fromsoftware_binder_extractor = XX_FORMAT_SEARCH_CALLBACKS(create_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(fromsoftware_binder, desc)
/* END GENERATED ABSTRACT EXTRACTOR */
