/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * CORK compressed installer member: the format search of the cork reader (offset zero only; the
 * reader runs the whole stream through its trial decode, so the magic alone
 * never identifies).
 */
#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/archive/cork/xx_cork.h"
static const xx_file_type_t types[] = {XX_FILE_TYPE_CORK};
static Abstractformat *open_reader(xx_io_device *d)
XX_FORMAT_READER_OPEN_BODY(xx_cork, reader, xx_cork_create, d)
static void close_reader(Abstractformat *format)
XX_FORMAT_READER_CLOSE_BODY(xx_cork, xx_cork_free, format)
static const xx_format_search_desc desc = {types, 1U, NULL, 0U, open_reader, close_reader, true};
static xx_format_search_state *create_search(xx_format_extractor *x, xx_io_device *d, const xx_list_s *o, xx_pd_struct *pd)
XX_FORMAT_SEARCH_CREATE_BODY_PARAMS(desc, x, d, o, pd)
xx_format_extractor xx_cork_extractor = XX_FORMAT_SEARCH_CALLBACKS(create_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(cork, desc)
/* END GENERATED ABSTRACT EXTRACTOR */
