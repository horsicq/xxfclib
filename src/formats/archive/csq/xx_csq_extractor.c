/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * CSQ: the legacy format search of the csq reader, so that the format is
 * a family of its own (XFU_SUPPORT_FORMAT_CSQ). The search descriptor and
 * the abstract binding live in xx_csq.c; this file only publishes the
 * legacy xx_format_extractor over the same descriptor.
 */
#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/archive/csq/xx_csq.h"
extern const xx_format_search_desc xx_csq_search_desc;
static xx_format_search_state *create_search(xx_format_extractor *x, xx_io_device *d, const xx_list_s *o, xx_pd_struct *pd)
{
    (void)x;
    return xx_format_search_create(&xx_csq_search_desc, d, o, pd);
}
xx_format_extractor xx_csq_extractor = XX_FORMAT_SEARCH_CALLBACKS(create_search);
