/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * SCUMMVM_DXA: the format search of the scummvm_dxa reader, so that the format is a
 * family of its own (XFU_SUPPORT_FORMAT_SCUMMVM_DXA) and not only a reader-only
 * row of the complete library.
 */
#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/video/scummvm_dxa/xx_scummvm_dxa.h"
static const xx_file_type_t types[] = {XX_FILE_TYPE_SCUMMVM_DXA};
static Abstractformat *open_reader(xx_io_device *d)
{
    xx_scummvm_dxa *r = xx_scummvm_dxa_create(d, 0);
    Abstractformat *format = r ? (Abstractformat *)r : NULL;
    if (format && format->file_type == XX_FILE_TYPE_UNKNOWN) format->file_type = XX_FILE_TYPE_SCUMMVM_DXA;
    return format;
}
static void close_reader(Abstractformat *f)
XX_FORMAT_READER_CLOSE_BODY(xx_scummvm_dxa, xx_scummvm_dxa_free, f)
static const xx_format_search_desc desc = {types, 1U, NULL, 0U, open_reader, close_reader, true};
static xx_format_search_state *create_search(xx_format_extractor *x, xx_io_device *d, const xx_list_s *o, xx_pd_struct *pd)
XX_FORMAT_SEARCH_CREATE_BODY_PARAMS(desc, x, d, o, pd)
xx_format_extractor xx_scummvm_dxa_extractor = XX_FORMAT_SEARCH_CALLBACKS(create_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(scummvm_dxa, desc)
/* END GENERATED ABSTRACT EXTRACTOR */
