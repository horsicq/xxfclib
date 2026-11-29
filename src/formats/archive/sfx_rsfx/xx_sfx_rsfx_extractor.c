/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */
#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/archive/sfx_rsfx/xx_sfx_rsfx.h"
static const xx_file_type_t types[] = {XX_FILE_TYPE_SFX_RSFX};
static const uint8_t mz[] = {'M', 'Z'};
static const xx_format_search_anchor anchors[] = {{mz, sizeof(mz), 0}};
static Abstractformat *open_reader(xx_io_device *d)
{
    xx_sfx_rsfx *r = xx_sfx_rsfx_create(d, 0);
    return r ? &r->format : NULL;
}
static void close_reader(Abstractformat *f)
{
    xx_sfx_rsfx_free((xx_sfx_rsfx *)f);
}
static const xx_format_search_desc desc = {types, 1U, anchors, 1U, open_reader, close_reader, false};
static xx_format_search_state *create_search(xx_format_extractor *self, xx_io_device *d, const xx_list_s *o, xx_pd_struct *pd)
{
    (void)self;
    return xx_format_search_create(&desc, d, o, pd);
}
xx_format_extractor xx_sfx_rsfx_extractor = XX_FORMAT_SEARCH_CALLBACKS(create_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(sfx_rsfx, desc)
/* END GENERATED ABSTRACT EXTRACTOR */
