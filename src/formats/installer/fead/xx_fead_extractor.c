/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * Netopsystems Fead: the format search of the fead reader, so that the format is a
 * family of its own (XFU_SUPPORT_FORMAT_NETOPSYSTEMS_FEAD) and not only a row of the
 * complete library.
 */
#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/installer/fead/xx_fead.h"
static const xx_file_type_t types[] = {XX_FILE_TYPE_NETOPSYSTEMS_FEAD};
static Abstractformat *open_reader(xx_io_device *d)
{
    Abstractformat *format = (Abstractformat *)xx_fead_create(d, 0);
    if (format && format->file_type == XX_FILE_TYPE_UNKNOWN) format->file_type = XX_FILE_TYPE_NETOPSYSTEMS_FEAD;
    return format;
}
static void close_reader(Abstractformat *f)
{
    xx_fead_free(f);
}
static const xx_format_search_desc desc = {types, 1U, NULL, 0U, open_reader, close_reader, true};
static xx_format_search_state *create_search(xx_format_extractor *x, xx_io_device *d, const xx_list_s *o, xx_pd_struct *pd)
{
    (void)x;
    return xx_format_search_create(&desc, d, o, pd);
}
xx_format_extractor xx_fead_extractor = XX_FORMAT_SEARCH_CALLBACKS(create_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(fead, desc)
/* END GENERATED ABSTRACT EXTRACTOR */
