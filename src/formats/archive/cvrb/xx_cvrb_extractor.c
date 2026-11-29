/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * CVRB compressed installer member: the format search of the cvrb reader (offset zero only; the
 * reader verifies the checksums of the whole file, so a magic alone never
 * identifies).
 */
#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/archive/cvrb/xx_cvrb.h"
static const xx_file_type_t types[] = {XX_FILE_TYPE_CVRB};
static Abstractformat *open_reader(xx_io_device *d)
{
    xx_cvrb *reader = xx_cvrb_create(d, 0);
    return reader ? &reader->format : NULL;
}
static void close_reader(Abstractformat *format)
{
    xx_cvrb_free((xx_cvrb *)format);
}
static const xx_format_search_desc desc = {types, 1U, NULL, 0U, open_reader, close_reader, true};
static xx_format_search_state *create_search(xx_format_extractor *x, xx_io_device *d, const xx_list_s *o, xx_pd_struct *pd)
{
    (void)x;
    return xx_format_search_create(&desc, d, o, pd);
}
xx_format_extractor xx_cvrb_extractor = XX_FORMAT_SEARCH_CALLBACKS(create_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(cvrb, desc)
/* END GENERATED ABSTRACT EXTRACTOR */
