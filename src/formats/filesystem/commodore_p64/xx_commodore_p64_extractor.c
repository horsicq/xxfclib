/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * Independent bounded primary-layout reader. Payloads are never executed.
 */
#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/filesystem/commodore_p64/xx_commodore_p64.h"
static const xx_file_type_t types[] = {XX_FILE_TYPE_COMMODORE_P64};
static Abstractformat *open_reader(xx_io_device *d)
{
    xx_commodore_p64 *r = xx_commodore_p64_create(d, 0);
    return r ? &r->format : NULL;
}
static void close_reader(Abstractformat *f)
{
    xx_commodore_p64_free((xx_commodore_p64 *)f);
}
static const uint8_t bytes_0[] = {0x50, 0x36, 0x34, 0x2d, 0x31, 0x35, 0x34, 0x31};
static const xx_format_search_anchor anchors[] = {{bytes_0, sizeof(bytes_0), 0}};
static const xx_format_search_desc desc = {types, 1U, anchors, sizeof(anchors) / sizeof(anchors[0]), open_reader, close_reader, false};
static xx_format_search_state *create_search(xx_format_extractor *x, xx_io_device *d, const xx_list_s *o, xx_pd_struct *pd)
{
    (void)x;
    return xx_format_search_create(&desc, d, o, pd);
}
xx_format_extractor xx_commodore_p64_extractor = XX_FORMAT_SEARCH_CALLBACKS(create_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(commodore_p64, desc)
/* END GENERATED ABSTRACT EXTRACTOR */
