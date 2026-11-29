/* Copyright (c) 2026 hors<horsicq@gmail.com> */

/* SPDX-License-Identifier: MIT. Validated original-component search. */
#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/audio/yamaha_ym/xx_yamaha_ym.h"
static const xx_file_type_t types[] = {XX_FILE_TYPE_YAMAHA_YM};
static Abstractformat *open_reader(xx_io_device *d)
{
    xx_yamaha_ym *r = xx_yamaha_ym_create(d, 0);
    return r ? &r->format : NULL;
}
static void close_reader(Abstractformat *f)
{
    xx_yamaha_ym_free((xx_yamaha_ym *)f);
}
static const uint8_t bytes_0[] = {0x59, 0x4d, 0x35, 0x21};
static const uint8_t bytes_1[] = {0x59, 0x4d, 0x36, 0x21};
static const xx_format_search_anchor anchors[] = {{bytes_0, sizeof(bytes_0), 0}, {bytes_1, sizeof(bytes_1), 0}};
static const xx_format_search_desc desc = {types, 1U, anchors, 2U, open_reader, close_reader, false};
static xx_format_search_state *create_search(xx_format_extractor *x, xx_io_device *d, const xx_list_s *o, xx_pd_struct *pd)
{
    (void)x;
    return xx_format_search_create(&desc, d, o, pd);
}
xx_format_extractor xx_yamaha_ym_extractor = XX_FORMAT_SEARCH_CALLBACKS(create_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(yamaha_ym, desc)
/* END GENERATED ABSTRACT EXTRACTOR */
