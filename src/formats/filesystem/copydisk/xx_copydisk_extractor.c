/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

/* xx_copydisk_extractor.c - search raw data for CopyDisk.
 *
 * Scans for:
 *   43 4F 50 59 44 49 53 4B at +0  ("COPYDISK")
 * Offset 0 is always tried as well.
 * Each candidate must be accepted by the copydisk reader, which also measures it,
 * and named by the detector, both on a view that starts at the candidate.
 * See xx_format_extractor_engine.h.
 */

#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/filesystem/copydisk/xx_copydisk.h"

static const uint8_t k_anchor0[] = {0x43, 0x4F, 0x50, 0x59, 0x44, 0x49, 0x53, 0x4B};

static const xx_format_search_anchor k_anchors[] = {
    {k_anchor0, sizeof(k_anchor0), 0U},
};

static const xx_file_type_t k_types[] = {XX_FILE_TYPE_COPYDISK};

static Abstractformat *xx_copydisk_search_open(xx_io_device *window)
XX_FORMAT_READER_OPEN_BODY(xx_copydisk, reader, xx_copydisk_create, window)

static void xx_copydisk_search_close(Abstractformat *format)
XX_FORMAT_READER_CLOSE_BODY(xx_copydisk, xx_copydisk_free, format)

static const xx_format_search_desc k_desc = {
    k_types, sizeof(k_types) / sizeof(k_types[0]), k_anchors, sizeof(k_anchors) / sizeof(k_anchors[0]), xx_copydisk_search_open, xx_copydisk_search_close, false};

static xx_format_search_state *xx_copydisk_create_format_search(xx_format_extractor *self, xx_io_device *device, const xx_list_s *options, xx_pd_struct *pd)
XX_FORMAT_SEARCH_CREATE_BODY(k_desc)

xx_format_extractor xx_copydisk_extractor = XX_FORMAT_SEARCH_CALLBACKS(xx_copydisk_create_format_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(copydisk, k_desc)
/* END GENERATED ABSTRACT EXTRACTOR */
