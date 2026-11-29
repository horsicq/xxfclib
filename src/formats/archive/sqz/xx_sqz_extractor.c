/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

/* xx_sqz_extractor.c - search raw data for SQZ.
 *
 * Scans for:
 *   48 4C 53 51 5A at +0  ("HLSQZ")
 * Offset 0 is always tried as well.
 * Each candidate must be accepted by the sqz reader, which also measures it,
 * and named by the detector, both on a view that starts at the candidate.
 * See xx_format_extractor_engine.h.
 */

#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/archive/sqz/xx_sqz.h"

static const uint8_t k_anchor0[] = {0x48, 0x4C, 0x53, 0x51, 0x5A};

static const xx_format_search_anchor k_anchors[] = {
    {k_anchor0, sizeof(k_anchor0), 0U},
};

static const xx_file_type_t k_types[] = {XX_FILE_TYPE_SQZ};

static Abstractformat *xx_sqz_search_open(xx_io_device *window)
{
    xx_sqz *reader = xx_sqz_create(window, 0);
    return reader ? &reader->format : NULL;
}

static void xx_sqz_search_close(Abstractformat *format)
{
    /* The format is the first member, so this is the reader itself. */
    xx_sqz_free((xx_sqz *)format);
}

static const xx_format_search_desc k_desc = {
    k_types, sizeof(k_types) / sizeof(k_types[0]), k_anchors, sizeof(k_anchors) / sizeof(k_anchors[0]), xx_sqz_search_open, xx_sqz_search_close, false};

static xx_format_search_state *xx_sqz_create_format_search(xx_format_extractor *self, xx_io_device *device, const xx_list_s *options, xx_pd_struct *pd)
{
    (void)self;
    return xx_format_search_create(&k_desc, device, options, pd);
}

xx_format_extractor xx_sqz_extractor = XX_FORMAT_SEARCH_CALLBACKS(xx_sqz_create_format_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(sqz, k_desc)
/* END GENERATED ABSTRACT EXTRACTOR */
