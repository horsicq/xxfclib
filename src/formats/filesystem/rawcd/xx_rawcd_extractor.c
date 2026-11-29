/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

/* Search candidates are validated by both the reader and the detector.
 * Formats without a fixed signature are considered at offset zero only.
 * See ../xx_format_extractor_engine.h.
 */
#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/filesystem/rawcd/xx_rawcd.h"

static const uint8_t k_anchor0[] = {0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00};

static const xx_format_search_anchor k_anchors[] = {
    {k_anchor0, sizeof(k_anchor0), 0U},
};

static const xx_file_type_t k_types[] = {XX_FILE_TYPE_RAWCD};

static Abstractformat *xx_rawcd_search_open(xx_io_device *window)
{
    xx_rawcd *reader = xx_rawcd_create(window, 0);
    return reader ? &reader->format : NULL;
}
static void xx_rawcd_search_close(Abstractformat *format)
{
    xx_rawcd_free((xx_rawcd *)format);
}
static const xx_format_search_desc k_desc = {
    k_types, sizeof(k_types) / sizeof(k_types[0]), k_anchors, sizeof(k_anchors) / sizeof(k_anchors[0]), xx_rawcd_search_open, xx_rawcd_search_close, false};
static xx_format_search_state *xx_rawcd_search_create(xx_format_extractor *self, xx_io_device *device, const xx_list_s *options, xx_pd_struct *pd)
{
    (void)self;
    return xx_format_search_create(&k_desc, device, options, pd);
}
xx_format_extractor xx_rawcd_extractor = XX_FORMAT_SEARCH_CALLBACKS(xx_rawcd_search_create);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(rawcd, k_desc)
/* END GENERATED ABSTRACT EXTRACTOR */
