/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * Layout reference: src/formats/executable/starkit/xx_starkit.c
 * Bounded independent carrier/container parser. No payload execution.
 */
#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/archive/sfx_starkit/xx_sfx_starkit.h"
static const xx_file_type_t types[] = {XX_FILE_TYPE_SFX_STARKIT};
static const uint8_t a0[] = {0x4d, 0x5a};
static const uint8_t a1[] = {0x5a, 0x4d};
static const uint8_t a2[] = {0x60, 0x1a};
static const uint8_t a3[] = {0xfe, 0xed, 0xfa, 0xce};
static const uint8_t a4[] = {0xce, 0xfa, 0xed, 0xfe};
static const xx_format_search_anchor anchors[] = {
    {a0, sizeof(a0), 0}, {a1, sizeof(a1), 0}, {a2, sizeof(a2), 0}, {a3, sizeof(a3), 0}, {a4, sizeof(a4), 0}};
static Abstractformat *open_reader(xx_io_device *d)
{
    xx_sfx_starkit *r = xx_sfx_starkit_create(d, 0);
    return r ? &r->format : NULL;
}
static void close_reader(Abstractformat *f)
{
    xx_sfx_starkit_free((xx_sfx_starkit *)f);
}
static const xx_format_search_desc desc = {types, 1U, anchors, sizeof(anchors) / sizeof(anchors[0]), open_reader, close_reader, false};
static xx_format_search_state *create_search(xx_format_extractor *self, xx_io_device *d, const xx_list_s *o, xx_pd_struct *pd)
{
    (void)self;
    return xx_format_search_create(&desc, d, o, pd);
}
xx_format_extractor xx_sfx_starkit_extractor = XX_FORMAT_SEARCH_CALLBACKS(create_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(sfx_starkit, desc)
/* END GENERATED ABSTRACT EXTRACTOR */
