/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

/* Search candidates are validated by both the reader and the detector.
 * Formats without a fixed signature are considered at offset zero only.
 * See ../xx_format_extractor_engine.h.
 */
#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/other/base16/xx_base16.h"

static const xx_file_type_t k_types[] = {XX_FILE_TYPE_BASE16};

static Abstractformat *xx_base16_search_open(xx_io_device *window)
{
    xx_base16 *reader = xx_base16_create(window, 0);
    return reader ? &reader->format : NULL;
}
static void xx_base16_search_close(Abstractformat *format)
{
    xx_base16_free((xx_base16 *)format);
}
static const xx_format_search_desc k_desc = {k_types, sizeof(k_types) / sizeof(k_types[0]), NULL, 0U, xx_base16_search_open, xx_base16_search_close, false};
static xx_format_search_state *xx_base16_search_create(xx_format_extractor *self, xx_io_device *device, const xx_list_s *options, xx_pd_struct *pd)
{
    (void)self;
    return xx_format_search_create(&k_desc, device, options, pd);
}
xx_format_extractor xx_base16_extractor = XX_FORMAT_SEARCH_CALLBACKS(xx_base16_search_create);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(base16, k_desc)
/* END GENERATED ABSTRACT EXTRACTOR */
