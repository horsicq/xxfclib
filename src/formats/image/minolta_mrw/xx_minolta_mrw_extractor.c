/* Copyright (c) 2026 hors<horsicq@gmail.com> */

/* SPDX-License-Identifier: MIT
 * Wire specification: https://raw.githubusercontent.com/LibRaw/LibRaw/master/src/metadata/minolta.cpp */
#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/image/minolta_mrw/xx_minolta_mrw.h"
static const xx_file_type_t types[] = {XX_FILE_TYPE_MINOLTA_MRW};
static Abstractformat *open_reader(xx_io_device *d)
{
    xx_minolta_mrw *r = xx_minolta_mrw_create(d, 0);
    return r ? &r->format : NULL;
}
static void close_reader(Abstractformat *f)
{
    xx_minolta_mrw_free((xx_minolta_mrw *)f);
}
static const uint8_t bytes_0[] = {0, 77, 82, 77};
static const xx_format_search_anchor anchors[] = {{bytes_0, sizeof(bytes_0), 0}};
static const xx_format_search_desc desc = {types, 1U, anchors, sizeof(anchors) / sizeof(anchors[0]), open_reader, close_reader, false};
static xx_format_search_state *create_search(xx_format_extractor *x, xx_io_device *d, const xx_list_s *o, xx_pd_struct *pd)
{
    (void)x;
    return xx_format_search_create(&desc, d, o, pd);
}
xx_format_extractor xx_minolta_mrw_extractor = XX_FORMAT_SEARCH_CALLBACKS(create_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(minolta_mrw, desc)
/* END GENERATED ABSTRACT EXTRACTOR */
