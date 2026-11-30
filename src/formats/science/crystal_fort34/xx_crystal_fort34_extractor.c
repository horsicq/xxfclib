/* Copyright (c) 2026 hors<horsicq@gmail.com> */

/* SPDX-License-Identifier: MIT
 * Wire specification: https://docs.ase-lib.org/_modules/ase/io/crystal.html */
#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/science/crystal_fort34/xx_crystal_fort34.h"
static const xx_file_type_t types[] = {XX_FILE_TYPE_CRYSTAL_FORT34};
static Abstractformat *open_reader(xx_io_device *d)
XX_FORMAT_READER_OPEN_BODY(xx_crystal_fort34, r, xx_crystal_fort34_create, d)
static void close_reader(Abstractformat *f)
XX_FORMAT_READER_CLOSE_BODY(xx_crystal_fort34, xx_crystal_fort34_free, f)
static const xx_format_search_desc desc = {types, 1U, NULL, 0U, open_reader, close_reader, false};
static xx_format_search_state *create_search(xx_format_extractor *x, xx_io_device *d, const xx_list_s *o, xx_pd_struct *pd)
XX_FORMAT_SEARCH_CREATE_BODY_PARAMS(desc, x, d, o, pd)
xx_format_extractor xx_crystal_fort34_extractor = XX_FORMAT_SEARCH_CALLBACKS(create_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(crystal_fort34, desc)
/* END GENERATED ABSTRACT EXTRACTOR */
