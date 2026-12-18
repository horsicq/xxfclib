/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * Tiny Stuff (Atari ST) image: format extractor registration.
 */
#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/image/atari_tiny/xx_atari_tiny.h"
static const xx_file_type_t types[] = {XX_FILE_TYPE_ATARI_TINY};
static Abstractformat *open_reader(xx_io_device *d)
XX_FORMAT_READER_OPEN_BODY(xx_atari_tiny, r, xx_atari_tiny_create, d)
static void close_reader(Abstractformat *f)
XX_FORMAT_READER_CLOSE_BODY(xx_atari_tiny, xx_atari_tiny_free, f)
/* No magic: only a format that starts at offset 0 is reported. */
static const xx_format_search_desc desc = {types, 1U, NULL, 0U, open_reader, close_reader, true};
static xx_format_search_state *create_search(xx_format_extractor *x, xx_io_device *d, const xx_list_s *o, xx_pd_struct *pd)
XX_FORMAT_SEARCH_CREATE_BODY_PARAMS(desc, x, d, o, pd)
xx_format_extractor xx_atari_tiny_extractor = XX_FORMAT_SEARCH_CALLBACKS(create_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(atari_tiny, desc)
/* END GENERATED ABSTRACT EXTRACTOR */
