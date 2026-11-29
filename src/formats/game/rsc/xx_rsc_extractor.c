/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

/* xx_rsc_extractor.c - search raw data for RSC.
 *
 * The format has no fixed signature the detector checks in its first
 * 64 bytes, so it cannot be recognised inside other data: the search
 * tries offset 0 only.
 * Each candidate must be accepted by the rsc reader, which also measures it,
 * and named by the detector, both on a view that starts at the candidate.
 * See xx_format_extractor_engine.h.
 */

#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/game/rsc/xx_rsc.h"

static const xx_file_type_t k_types[] = {XX_FILE_TYPE_RSC};

static Abstractformat *xx_rsc_search_open(xx_io_device *window)
{
    xx_rsc *reader = xx_rsc_create(window, 0);
    return reader ? &reader->format : NULL;
}

static void xx_rsc_search_close(Abstractformat *format)
{
    /* The format is the first member, so this is the reader itself. */
    xx_rsc_free((xx_rsc *)format);
}

static const xx_format_search_desc k_desc = {k_types, sizeof(k_types) / sizeof(k_types[0]), NULL, 0U, xx_rsc_search_open, xx_rsc_search_close, false};

static xx_format_search_state *xx_rsc_create_format_search(xx_format_extractor *self, xx_io_device *device, const xx_list_s *options, xx_pd_struct *pd)
{
    (void)self;
    return xx_format_search_create(&k_desc, device, options, pd);
}

xx_format_extractor xx_rsc_extractor = XX_FORMAT_SEARCH_CALLBACKS(xx_rsc_create_format_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(rsc, k_desc)
/* END GENERATED ABSTRACT EXTRACTOR */
