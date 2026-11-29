/* Copyright (c) 2026 hors<horsicq@gmail.com> */

/* SPDX-License-Identifier: MIT
 * Wire specification: https://archive.gfjc.fiu.edu/workshops/resources/literature/ABIF_File_Format.pdf */
#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/science/sequencing_abif/xx_sequencing_abif.h"
static const xx_file_type_t types[] = {XX_FILE_TYPE_SEQUENCING_ABIF};
static Abstractformat *open_reader(xx_io_device *d)
{
    xx_sequencing_abif *r = xx_sequencing_abif_create(d, 0);
    return r ? &r->format : NULL;
}
static void close_reader(Abstractformat *f)
{
    xx_sequencing_abif_free((xx_sequencing_abif *)f);
}
static const uint8_t bytes_0[] = {65, 66, 73, 70};
static const xx_format_search_anchor anchors[] = {{bytes_0, sizeof(bytes_0), 0}};
static const xx_format_search_desc desc = {types, 1U, anchors, sizeof(anchors) / sizeof(anchors[0]), open_reader, close_reader, false};
static xx_format_search_state *create_search(xx_format_extractor *x, xx_io_device *d, const xx_list_s *o, xx_pd_struct *pd)
{
    (void)x;
    return xx_format_search_create(&desc, d, o, pd);
}
xx_format_extractor xx_sequencing_abif_extractor = XX_FORMAT_SEARCH_CALLBACKS(create_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(sequencing_abif, desc)
/* END GENERATED ABSTRACT EXTRACTOR */
