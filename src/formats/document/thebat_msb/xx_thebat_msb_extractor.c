/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * The Bat! message base: the format search of the thebat_msb reader, so that the format is a
 * family of its own (XFU_SUPPORT_FORMAT_THEBAT_MSB) and not only a row of the
 * complete library.
 */
#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/document/thebat_msb/xx_thebat_msb.h"
static const xx_file_type_t types[] = {XX_FILE_TYPE_THEBAT_MSB};
static const uint8_t a0[] = {0x40, 0, 0, 0, 0x40, 0, 0, 0, 0xff, 0xff, 0xff, 0xff};
static const xx_format_search_anchor anchors[] = {{a0, sizeof(a0), 0U}};
static Abstractformat *open_reader(xx_io_device *d)
{
    xx_thebat_msb *r = xx_thebat_msb_create(d, 0);
    Abstractformat *format = r ? (Abstractformat *)r : NULL;
    if (format && format->file_type == XX_FILE_TYPE_UNKNOWN) format->file_type = XX_FILE_TYPE_THEBAT_MSB;
    return format;
}
static void close_reader(Abstractformat *f)
XX_FORMAT_READER_CLOSE_BODY(xx_thebat_msb, xx_thebat_msb_free, f)
static const xx_format_search_desc desc = {types, 1U, anchors, sizeof(anchors) / sizeof(anchors[0]), open_reader, close_reader, false};
static xx_format_search_state *create_search(xx_format_extractor *x, xx_io_device *d, const xx_list_s *o, xx_pd_struct *pd)
XX_FORMAT_SEARCH_CREATE_BODY_PARAMS(desc, x, d, o, pd)
xx_format_extractor xx_thebat_msb_extractor = XX_FORMAT_SEARCH_CALLBACKS(create_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(thebat_msb, desc)
/* END GENERATED ABSTRACT EXTRACTOR */
