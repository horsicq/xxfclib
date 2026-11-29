/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

/* xx_nrg_extractor.c - raw-data search for Nero NRG disc image.
 *
 * This format has no fixed start signature. Search probes offset zero only;
 * the reader validates its structure and the detector must confirm the type.
 * See xx_format_extractor_engine.h for the shared bounded search engine.
 */

#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/filesystem/nrg/xx_nrg.h"

static const xx_file_type_t k_types[] = {XX_FILE_TYPE_NRG};

static Abstractformat *xx_nrg_search_open(xx_io_device *window)
{
    xx_nrg *reader = xx_nrg_create(window, 0);
    return reader ? &reader->format : NULL;
}

static void xx_nrg_search_close(Abstractformat *format)
{
    xx_nrg_free((xx_nrg *)format);
}

static const xx_format_search_desc k_desc = {k_types, sizeof(k_types) / sizeof(k_types[0]), NULL, 0U, xx_nrg_search_open, xx_nrg_search_close, false};

static xx_format_search_state *xx_nrg_create_format_search(xx_format_extractor *self, xx_io_device *device, const xx_list_s *options, xx_pd_struct *pd)
{
    (void)self;
    return xx_format_search_create(&k_desc, device, options, pd);
}

xx_format_extractor xx_nrg_extractor = XX_FORMAT_SEARCH_CALLBACKS(xx_nrg_create_format_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(nrg, k_desc)
/* END GENERATED ABSTRACT EXTRACTOR */
