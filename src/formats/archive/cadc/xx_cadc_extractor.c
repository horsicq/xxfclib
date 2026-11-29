/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * CADC .CAR archive: the format search of the cadc reader (offset zero only; the
 * reader validates every record and the CRC-32 of each member).
 */
#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/archive/cadc/xx_cadc.h"
static const xx_file_type_t types[] = {XX_FILE_TYPE_CADC};
static Abstractformat *open_reader(xx_io_device *d)
{
    return xx_cadc_create(d, 0);
}
static const xx_format_search_desc desc = {types, 1U, NULL, 0U, open_reader, xx_cadc_free, true};
static xx_format_search_state *create_search(xx_format_extractor *x, xx_io_device *d, const xx_list_s *o, xx_pd_struct *pd)
{
    (void)x;
    return xx_format_search_create(&desc, d, o, pd);
}
xx_format_extractor xx_cadc_extractor = XX_FORMAT_SEARCH_CALLBACKS(create_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(cadc, desc)
/* END GENERATED ABSTRACT EXTRACTOR */
