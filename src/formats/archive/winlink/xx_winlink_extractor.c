/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

/* xx_winlink_extractor.c - search raw data for WinLink.
 *
 * The format has no fixed signature the detector checks in its first
 * 64 bytes, so it cannot be recognised inside other data: the search
 * tries offset 0 only.
 * Each candidate must be accepted by the winlink reader, which also measures it,
 * and named by the detector, both on a view that starts at the candidate.
 * See xx_format_extractor_engine.h.
 */

#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/archive/winlink/xx_winlink.h"

static const xx_file_type_t k_types[] = {XX_FILE_TYPE_WINLINK};

static Abstractformat *xx_winlink_search_open(xx_io_device *window)
{
    xx_winlink *reader = xx_winlink_create(window, 0);
    return reader ? &reader->format : NULL;
}

static void xx_winlink_search_close(Abstractformat *format)
{
    /* The format is the first member, so this is the reader itself. */
    xx_winlink_free((xx_winlink *)format);
}

static const xx_format_search_desc k_desc = {k_types, sizeof(k_types) / sizeof(k_types[0]), NULL, 0U, xx_winlink_search_open, xx_winlink_search_close, false};

static xx_format_search_state *xx_winlink_create_format_search(xx_format_extractor *self, xx_io_device *device, const xx_list_s *options, xx_pd_struct *pd)
{
    (void)self;
    return xx_format_search_create(&k_desc, device, options, pd);
}

xx_format_extractor xx_winlink_extractor = XX_FORMAT_SEARCH_CALLBACKS(xx_winlink_create_format_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(winlink, k_desc)
/* END GENERATED ABSTRACT EXTRACTOR */
