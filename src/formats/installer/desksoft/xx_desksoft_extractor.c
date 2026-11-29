/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * DESKSOFT: the legacy format search of the desksoft reader, so that the format is
 * a family of its own (XFU_SUPPORT_FORMAT_DESKSOFT). The search descriptor and
 * the abstract binding live in xx_desksoft.c; this file only publishes the
 * legacy xx_format_extractor over the same descriptor.
 */
#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/installer/desksoft/xx_desksoft.h"
extern const xx_format_search_desc xx_desksoft_search_desc;
static xx_format_search_state *create_search(xx_format_extractor *x, xx_io_device *d, const xx_list_s *o, xx_pd_struct *pd)
{
    (void)x;
    return xx_format_search_create(&xx_desksoft_search_desc, d, o, pd);
}
xx_format_extractor xx_desksoft_extractor = XX_FORMAT_SEARCH_CALLBACKS(create_search);
