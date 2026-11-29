/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * STOR_RESOURCE: the legacy format search of the stor_resource reader, so that the format is
 * a family of its own (XFU_SUPPORT_FORMAT_STOR_RESOURCE). The search descriptor and
 * the abstract binding live in xx_stor_resource.c; this file only publishes the
 * legacy xx_format_extractor over the same descriptor.
 */
#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/archive/stor_resource/xx_stor_resource.h"
extern const xx_format_search_desc xx_stor_resource_search_desc;
static xx_format_search_state *create_search(xx_format_extractor *x, xx_io_device *d, const xx_list_s *o, xx_pd_struct *pd)
{
    (void)x;
    return xx_format_search_create(&xx_stor_resource_search_desc, d, o, pd);
}
xx_format_extractor xx_stor_resource_extractor = XX_FORMAT_SEARCH_CALLBACKS(create_search);
