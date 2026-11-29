/* Copyright (c) 2026 hors<horsicq@gmail.com> */

/* SPDX-License-Identifier: MIT
 * Wire specification: https://www.openfoam.com/documentation/user-guide/4-mesh-generation-and-conversion/4.1-mesh-description */
#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/science/openfoam_points/xx_openfoam_points.h"
static const xx_file_type_t types[] = {XX_FILE_TYPE_OPENFOAM_POINTS};
static Abstractformat *open_reader(xx_io_device *d)
{
    xx_openfoam_points *r = xx_openfoam_points_create(d, 0);
    return r ? &r->format : NULL;
}
static void close_reader(Abstractformat *f)
{
    xx_openfoam_points_free((xx_openfoam_points *)f);
}
static const xx_format_search_desc desc = {types, 1U, NULL, 0U, open_reader, close_reader, false};
static xx_format_search_state *create_search(xx_format_extractor *x, xx_io_device *d, const xx_list_s *o, xx_pd_struct *pd)
{
    (void)x;
    return xx_format_search_create(&desc, d, o, pd);
}
xx_format_extractor xx_openfoam_points_extractor = XX_FORMAT_SEARCH_CALLBACKS(create_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(openfoam_points, desc)
/* END GENERATED ABSTRACT EXTRACTOR */
