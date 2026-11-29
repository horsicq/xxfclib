/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * Independently implemented from: https://raw.githubusercontent.com/GNOME/gimp/master/app/core/gimppalette-load.c
 * Stored encoded components only; no rendering or external-resource access.
 */
#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/image/adobe_ase/xx_adobe_ase.h"
static const xx_file_type_t types[] = {XX_FILE_TYPE_ADOBE_ASE};
static Abstractformat *open_reader(xx_io_device *d)
{
    xx_adobe_ase *r = xx_adobe_ase_create(d, 0);
    return r ? &r->format : NULL;
}
static void close_reader(Abstractformat *f)
{
    xx_adobe_ase_free((xx_adobe_ase *)f);
}
static const uint8_t bytes_0[] = {0x41, 0x53, 0x45, 0x46, 0x00, 0x01, 0x00, 0x00};
static const xx_format_search_anchor anchors[] = {{bytes_0, sizeof(bytes_0), 0}};
static const xx_format_search_desc desc = {types, 1U, anchors, sizeof(anchors) / sizeof(anchors[0]), open_reader, close_reader, false};
static xx_format_search_state *create_search(xx_format_extractor *x, xx_io_device *d, const xx_list_s *o, xx_pd_struct *pd)
{
    (void)x;
    return xx_format_search_create(&desc, d, o, pd);
}
xx_format_extractor xx_adobe_ase_extractor = XX_FORMAT_SEARCH_CALLBACKS(create_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(adobe_ase, desc)
/* END GENERATED ABSTRACT EXTRACTOR */
