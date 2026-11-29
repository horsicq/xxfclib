/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * Splashtop unpackC setup wrapper payloads: the format search of
 * the splashtop_unpackc reader. Bounded independent carrier parser.
 */
#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/installer/splashtop_unpackc/xx_splashtop_unpackc.h"
static const xx_file_type_t types[] = {XX_FILE_TYPE_SPLASHTOP_UNPACKC};
static const uint8_t a0[] = {0x4d, 0x5a};
static const uint8_t a1[] = {0x5a, 0x4d};
static const xx_format_search_anchor anchors[] = {{a0, sizeof(a0), 0}, {a1, sizeof(a1), 0}};
static Abstractformat *open_reader(xx_io_device *d)
{
    xx_splashtop_unpackc *r = xx_splashtop_unpackc_create(d, 0);
    return r ? &r->format : NULL;
}
static void close_reader(Abstractformat *f)
{
    xx_splashtop_unpackc_free((xx_splashtop_unpackc *)f);
}
static const xx_format_search_desc desc = {types, 1U, anchors, sizeof(anchors) / sizeof(anchors[0]), open_reader, close_reader, false};
static xx_format_search_state *create_search(xx_format_extractor *self, xx_io_device *d, const xx_list_s *o, xx_pd_struct *pd)
{
    (void)self;
    return xx_format_search_create(&desc, d, o, pd);
}
xx_format_extractor xx_splashtop_unpackc_extractor = XX_FORMAT_SEARCH_CALLBACKS(create_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(splashtop_unpackc, desc)
/* END GENERATED ABSTRACT EXTRACTOR */
