/* Copyright (c) 2026 hors<horsicq@gmail.com> */

/* SPDX-License-Identifier: MIT
 * Wire specification: https://ase-lib.org/_modules/ase/io/xyz.html */
#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/science/molecule_xyz/xx_molecule_xyz.h"
static const xx_file_type_t types[] = {XX_FILE_TYPE_MOLECULE_XYZ};
static Abstractformat *open_reader(xx_io_device *d)
{
    xx_molecule_xyz *r = xx_molecule_xyz_create(d, 0);
    return r ? &r->format : NULL;
}
static void close_reader(Abstractformat *f)
{
    xx_molecule_xyz_free((xx_molecule_xyz *)f);
}
static const xx_format_search_desc desc = {types, 1U, NULL, 0U, open_reader, close_reader, false};
static xx_format_search_state *create_search(xx_format_extractor *x, xx_io_device *d, const xx_list_s *o, xx_pd_struct *pd)
{
    (void)x;
    return xx_format_search_create(&desc, d, o, pd);
}
xx_format_extractor xx_molecule_xyz_extractor = XX_FORMAT_SEARCH_CALLBACKS(create_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(molecule_xyz, desc)
/* END GENERATED ABSTRACT EXTRACTOR */
