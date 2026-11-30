/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

/* xx_ext_extractor.c - search raw data for ext2/3/4.
 *
 * Scans for:
 *   53 EF at +1080  ("S.")
 * (hand-written: the detector establishes this signature outside its
 * 64-byte prefilter window)
 * Offset 0 is always tried as well.
 * Each candidate must be accepted by the ext reader, which also measures it,
 * and named by the detector, both on a view that starts at the candidate.
 * See xx_format_extractor_engine.h.
 */

#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/filesystem/ext/xx_ext.h"

static const uint8_t k_anchor0[] = {0x53, 0xEF};

static const xx_format_search_anchor k_anchors[] = {
    {k_anchor0, sizeof(k_anchor0), 1080U},
};

static const xx_file_type_t k_types[] = {XX_FILE_TYPE_EXT};

static Abstractformat *xx_ext_search_open(xx_io_device *window)
XX_FORMAT_READER_OPEN_BODY(xx_ext, reader, xx_ext_create, window)

static void xx_ext_search_close(Abstractformat *format)
XX_FORMAT_READER_CLOSE_BODY(xx_ext, xx_ext_free, format)

static const xx_format_search_desc k_desc = {
    k_types, sizeof(k_types) / sizeof(k_types[0]), k_anchors, sizeof(k_anchors) / sizeof(k_anchors[0]), xx_ext_search_open, xx_ext_search_close, false};

static xx_format_search_state *xx_ext_create_format_search(xx_format_extractor *self, xx_io_device *device, const xx_list_s *options, xx_pd_struct *pd)
XX_FORMAT_SEARCH_CREATE_BODY(k_desc)

xx_format_extractor xx_ext_extractor = XX_FORMAT_SEARCH_CALLBACKS(xx_ext_create_format_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(ext, k_desc)
/* END GENERATED ABSTRACT EXTRACTOR */
