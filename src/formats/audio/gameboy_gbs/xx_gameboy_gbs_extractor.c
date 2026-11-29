/* Copyright (c) 2026 hors<horsicq@gmail.com> */

/* SPDX-License-Identifier: MIT. Bounded primary-format component search. */
#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/audio/gameboy_gbs/xx_gameboy_gbs.h"
static const xx_file_type_t types[] = {XX_FILE_TYPE_GAMEBOY_GBS};
static Abstractformat *open_reader(xx_io_device *d)
{
    xx_gameboy_gbs *r = xx_gameboy_gbs_create(d, 0);
    return r ? &r->format : NULL;
}
static void close_reader(Abstractformat *f)
{
    xx_gameboy_gbs_free((xx_gameboy_gbs *)f);
}
static const uint8_t bytes_0[] = {0x47, 0x42, 0x53, 0x01};
static const xx_format_search_anchor anchors[] = {{bytes_0, sizeof(bytes_0), 0}};
static const xx_format_search_desc desc = {types, 1U, anchors, 1U, open_reader, close_reader, false};
static xx_format_search_state *create_search(xx_format_extractor *x, xx_io_device *d, const xx_list_s *o, xx_pd_struct *pd)
{
    (void)x;
    return xx_format_search_create(&desc, d, o, pd);
}
xx_format_extractor xx_gameboy_gbs_extractor = XX_FORMAT_SEARCH_CALLBACKS(create_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(gameboy_gbs, desc)
/* END GENERATED ABSTRACT EXTRACTOR */
