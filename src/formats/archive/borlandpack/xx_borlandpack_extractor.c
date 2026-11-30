/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

/* xx_borlandpack_extractor.c - search raw data for BORLANDPACK.
 *
 * Scans for:
 *   54 68 69 73 20 69 73 20 61 20 70 61 63 6B 65 64 20 66 69 6C 65 2E 1A at +0  ("This is a packed file..")
 * Offset 0 is always tried as well.
 * Each candidate must be accepted by the borlandpack reader, which also measures it,
 * and named by the detector, both on a view that starts at the candidate.
 * See xx_format_extractor_engine.h.
 */

#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/archive/borlandpack/xx_borlandpack.h"

static const uint8_t k_anchor0[] = {0x54, 0x68, 0x69, 0x73, 0x20, 0x69, 0x73, 0x20, 0x61, 0x20, 0x70, 0x61,
                                    0x63, 0x6B, 0x65, 0x64, 0x20, 0x66, 0x69, 0x6C, 0x65, 0x2E, 0x1A};

static const xx_format_search_anchor k_anchors[] = {
    {k_anchor0, sizeof(k_anchor0), 0U},
};

static const xx_file_type_t k_types[] = {XX_FILE_TYPE_BORLANDPACK};

static Abstractformat *xx_borlandpack_search_open(xx_io_device *window)
XX_FORMAT_READER_OPEN_BODY(xx_borlandpack, reader, xx_borlandpack_create, window)

static void xx_borlandpack_search_close(Abstractformat *format)
XX_FORMAT_READER_CLOSE_BODY(xx_borlandpack, xx_borlandpack_free, format)

static const xx_format_search_desc k_desc = {
    k_types, sizeof(k_types) / sizeof(k_types[0]), k_anchors, sizeof(k_anchors) / sizeof(k_anchors[0]), xx_borlandpack_search_open, xx_borlandpack_search_close, false};

static xx_format_search_state *xx_borlandpack_create_format_search(xx_format_extractor *self, xx_io_device *device, const xx_list_s *options, xx_pd_struct *pd)
XX_FORMAT_SEARCH_CREATE_BODY(k_desc)

xx_format_extractor xx_borlandpack_extractor = XX_FORMAT_SEARCH_CALLBACKS(xx_borlandpack_create_format_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(borlandpack, k_desc)
/* END GENERATED ABSTRACT EXTRACTOR */
