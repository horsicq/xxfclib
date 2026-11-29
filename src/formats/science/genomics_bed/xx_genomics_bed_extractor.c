/* Copyright (c) 2026 hors<horsicq@gmail.com> */

/* SPDX-License-Identifier: MIT
 * Wire specification: https://samtools.github.io/hts-specs/BEDv1.pdf */
#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/science/genomics_bed/xx_genomics_bed.h"
static const xx_file_type_t types[] = {XX_FILE_TYPE_GENOMICS_BED};
static Abstractformat *open_reader(xx_io_device *d)
{
    xx_genomics_bed *r = xx_genomics_bed_create(d, 0);
    return r ? &r->format : NULL;
}
static void close_reader(Abstractformat *f)
{
    xx_genomics_bed_free((xx_genomics_bed *)f);
}
static const xx_format_search_desc desc = {types, 1U, NULL, 0U, open_reader, close_reader, false};
static xx_format_search_state *create_search(xx_format_extractor *x, xx_io_device *d, const xx_list_s *o, xx_pd_struct *pd)
{
    (void)x;
    return xx_format_search_create(&desc, d, o, pd);
}
xx_format_extractor xx_genomics_bed_extractor = XX_FORMAT_SEARCH_CALLBACKS(create_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(genomics_bed, desc)
/* END GENERATED ABSTRACT EXTRACTOR */
