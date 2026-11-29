/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

/* xx_fls_extractor.c - search raw data for FLS.
 *
 * The format has no fixed signature the detector checks in its first
 * 64 bytes, so it cannot be recognised inside other data: the search
 * tries offset 0 only.
 * Each candidate must be accepted by the fls reader, which also measures it,
 * and named by the detector, both on a view that starts at the candidate.
 * See xx_format_extractor_engine.h.
 */

#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/archive/fls/xx_fls.h"

static const xx_file_type_t k_types[] = {XX_FILE_TYPE_FLS};

static Abstractformat *xx_fls_search_open(xx_io_device *window)
{
    xx_fls *reader = xx_fls_create(window, 0);
    return reader ? &reader->format : NULL;
}

static void xx_fls_search_close(Abstractformat *format)
{
    /* The format is the first member, so this is the reader itself. */
    xx_fls_free((xx_fls *)format);
}

static const xx_format_search_desc k_desc = {k_types, sizeof(k_types) / sizeof(k_types[0]), NULL, 0U, xx_fls_search_open, xx_fls_search_close, false};

static xx_format_search_state *xx_fls_create_format_search(xx_format_extractor *self, xx_io_device *device, const xx_list_s *options, xx_pd_struct *pd)
{
    (void)self;
    return xx_format_search_create(&k_desc, device, options, pd);
}

xx_format_extractor xx_fls_extractor = XX_FORMAT_SEARCH_CALLBACKS(xx_fls_create_format_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(fls, k_desc)
/* END GENERATED ABSTRACT EXTRACTOR */
