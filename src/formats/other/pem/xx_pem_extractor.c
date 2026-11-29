/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

/* Search candidates are validated by both the reader and the detector.
 * Formats without a fixed signature are considered at offset zero only.
 * See ../xx_format_extractor_engine.h.
 */
#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/other/pem/xx_pem.h"

static const uint8_t k_anchor0[] = {0x2D, 0x2D, 0x2D, 0x2D, 0x2D, 0x42, 0x45, 0x47, 0x49, 0x4E, 0x20};

static const xx_format_search_anchor k_anchors[] = {
    {k_anchor0, sizeof(k_anchor0), 0U},
};

static const xx_file_type_t k_types[] = {XX_FILE_TYPE_PEM};

static Abstractformat *xx_pem_search_open(xx_io_device *window)
{
    xx_pem *reader = xx_pem_create(window, 0);
    return reader ? &reader->format : NULL;
}
static void xx_pem_search_close(Abstractformat *format)
{
    xx_pem_free((xx_pem *)format);
}
static const xx_format_search_desc k_desc = {
    k_types, sizeof(k_types) / sizeof(k_types[0]), k_anchors, sizeof(k_anchors) / sizeof(k_anchors[0]), xx_pem_search_open, xx_pem_search_close, false};
static xx_format_search_state *xx_pem_search_create(xx_format_extractor *self, xx_io_device *device, const xx_list_s *options, xx_pd_struct *pd)
{
    (void)self;
    return xx_format_search_create(&k_desc, device, options, pd);
}
xx_format_extractor xx_pem_extractor = XX_FORMAT_SEARCH_CALLBACKS(xx_pem_search_create);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(pem, k_desc)
/* END GENERATED ABSTRACT EXTRACTOR */
