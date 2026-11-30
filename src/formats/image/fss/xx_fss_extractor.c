/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * FSS image container: the format search of the fss reader, so that the format is a
 * family of its own (XFU_SUPPORT_FORMAT_FSS) and not only a row of the
 * complete library.
 */
#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/image/fss/xx_fss.h"
static const xx_file_type_t types[] = {XX_FILE_TYPE_FSS};
static const uint8_t a0[] = {'S', 'S', 'B', 'O', 'B', 1};
static const xx_format_search_anchor anchors[] = {{a0, sizeof(a0), 0U}};
static Abstractformat *open_reader(xx_io_device *d)
{
    xx_fss *r = xx_fss_create(d, 0);
    Abstractformat *format = r ? (Abstractformat *)r : NULL;
    if (format && format->file_type == XX_FILE_TYPE_UNKNOWN) format->file_type = XX_FILE_TYPE_FSS;
    return format;
}
static void close_reader(Abstractformat *f)
XX_FORMAT_READER_CLOSE_BODY(xx_fss, xx_fss_free, f)
static const xx_format_search_desc desc = {types, 1U, anchors, sizeof(anchors) / sizeof(anchors[0]), open_reader, close_reader, false};
static xx_format_search_state *create_search(xx_format_extractor *x, xx_io_device *d, const xx_list_s *o, xx_pd_struct *pd)
XX_FORMAT_SEARCH_CREATE_BODY_PARAMS(desc, x, d, o, pd)
xx_format_extractor xx_fss_extractor = XX_FORMAT_SEARCH_CALLBACKS(create_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(fss, desc)
/* END GENERATED ABSTRACT EXTRACTOR */
