/* Copyright (c) 2026 hors<horsicq@gmail.com> */

/* SPDX-License-Identifier: MIT. Validated original-component search. */
#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/executable/vtech_vz/xx_vtech_vz.h"
static const xx_file_type_t types[] = {XX_FILE_TYPE_VTECH_VZ};
static Abstractformat *open_reader(xx_io_device *d)
{
    xx_vtech_vz *r = xx_vtech_vz_create(d, 0);
    return r ? &r->format : NULL;
}
static void close_reader(Abstractformat *f)
{
    xx_vtech_vz_free((xx_vtech_vz *)f);
}
static const uint8_t bytes_0[] = {0x56, 0x5a, 0x46, 0x30};
static const uint8_t bytes_1[] = {0x56, 0x5a, 0x46, 0x31};
static const xx_format_search_anchor anchors[] = {{bytes_0, sizeof(bytes_0), 0}, {bytes_1, sizeof(bytes_1), 0}};
static const xx_format_search_desc desc = {types, 1U, anchors, 2U, open_reader, close_reader, false};
static xx_format_search_state *create_search(xx_format_extractor *x, xx_io_device *d, const xx_list_s *o, xx_pd_struct *pd)
{
    (void)x;
    return xx_format_search_create(&desc, d, o, pd);
}
xx_format_extractor xx_vtech_vz_extractor = XX_FORMAT_SEARCH_CALLBACKS(create_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(vtech_vz, desc)
/* END GENERATED ABSTRACT EXTRACTOR */
