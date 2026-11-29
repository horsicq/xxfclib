/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * ZIP_PSC: the legacy format search of the zip_psc reader, so that the format is
 * a family of its own (XFU_SUPPORT_FORMAT_ZIP_PSC). The search descriptor and
 * the abstract binding live in xx_zip_psc.c; this file only publishes the
 * legacy xx_format_extractor over the same descriptor.
 */
#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/archive/zip_psc/xx_zip_psc.h"
extern const xx_format_search_desc xx_zip_psc_search_desc;
static xx_format_search_state *create_search(xx_format_extractor *x, xx_io_device *d, const xx_list_s *o, xx_pd_struct *pd)
{
    (void)x;
    return xx_format_search_create(&xx_zip_psc_search_desc, d, o, pd);
}
xx_format_extractor xx_zip_psc_extractor = XX_FORMAT_SEARCH_CALLBACKS(create_search);
