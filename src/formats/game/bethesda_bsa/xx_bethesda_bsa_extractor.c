/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * Layout reference: https://raw.githubusercontent.com/OpenMW/openmw/master/components/bsa/compressedbsafile.cpp
 * Independent bounded parser; borrowed source device; numbered safe outputs.
 */
#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/game/bethesda_bsa/xx_bethesda_bsa.h"
static const xx_file_type_t types[] = {XX_FILE_TYPE_BETHESDA_BSA};
static const uint8_t a0[] = {0x42, 0x53, 0x41, 0x00};
static const xx_format_search_anchor anchors[] = {{a0, sizeof(a0), 0}};
static Abstractformat *open_reader(xx_io_device *d)
{
    xx_bethesda_bsa *r = xx_bethesda_bsa_create(d, 0);
    return r ? &r->format : NULL;
}
static void close_reader(Abstractformat *f)
{
    xx_bethesda_bsa_free((xx_bethesda_bsa *)f);
}
static const xx_format_search_desc desc = {types, 1U, anchors, sizeof(anchors) / sizeof(anchors[0]), open_reader, close_reader, false};
static xx_format_search_state *create_search(xx_format_extractor *self, xx_io_device *d, const xx_list_s *o, xx_pd_struct *pd)
{
    (void)self;
    return xx_format_search_create(&desc, d, o, pd);
}
xx_format_extractor xx_bethesda_bsa_extractor = XX_FORMAT_SEARCH_CALLBACKS(create_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(bethesda_bsa, desc)
/* END GENERATED ABSTRACT EXTRACTOR */
