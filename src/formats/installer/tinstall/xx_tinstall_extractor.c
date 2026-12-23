/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * TInstall (Delphi component) self-extractor: the format search of the tinstall reader (offset zero
 * only; the reader checks the trailer at the end of the file).
 */
#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/installer/tinstall/xx_tinstall.h"
static const xx_file_type_t types[] = {XX_FILE_TYPE_TINSTALL};
static Abstractformat *open_reader(xx_io_device *d)
{
    xx_tinstall *r = xx_tinstall_create(d, 0);
    Abstractformat *format = r ? (Abstractformat *)r : NULL;
    if (format && format->file_type == XX_FILE_TYPE_UNKNOWN) format->file_type = XX_FILE_TYPE_TINSTALL;
    return format;
}
static void close_reader(Abstractformat *f)
XX_FORMAT_READER_CLOSE_BODY(xx_tinstall, xx_tinstall_free, f)
static const xx_format_search_desc desc = {types, 1U, NULL, 0U, open_reader, close_reader, true};
static xx_format_search_state *create_search(xx_format_extractor *x, xx_io_device *d, const xx_list_s *o, xx_pd_struct *pd)
XX_FORMAT_SEARCH_CREATE_BODY_PARAMS(desc, x, d, o, pd)
xx_format_extractor xx_tinstall_extractor = XX_FORMAT_SEARCH_CALLBACKS(create_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(tinstall, desc)
/* END GENERATED ABSTRACT EXTRACTOR */
