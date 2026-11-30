/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

/* xx_luks_extractor.c - search raw data for LUKS.
 *
 * Scans for:
 *   4C 55 4B 53 BA BE 00 01 at +0  ("LUKS....")
 *   4C 55 4B 53 BA BE 00 02 at +0  ("LUKS....")
 * Offset 0 is always tried as well.
 * Each candidate must be accepted by the luks reader, which also measures it,
 * and named by the detector, both on a view that starts at the candidate.
 * See xx_format_extractor_engine.h.
 */

#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/filesystem/luks/xx_luks.h"

static const uint8_t k_anchor0[] = {0x4C, 0x55, 0x4B, 0x53, 0xBA, 0xBE, 0x00, 0x01};
static const uint8_t k_anchor1[] = {0x4C, 0x55, 0x4B, 0x53, 0xBA, 0xBE, 0x00, 0x02};

static const xx_format_search_anchor k_anchors[] = {
    {k_anchor0, sizeof(k_anchor0), 0U},
    {k_anchor1, sizeof(k_anchor1), 0U},
};

static const xx_file_type_t k_types[] = {XX_FILE_TYPE_LUKS};

static Abstractformat *xx_luks_search_open(xx_io_device *window)
XX_FORMAT_READER_OPEN_BODY(xx_luks, reader, xx_luks_create, window)

static void xx_luks_search_close(Abstractformat *format)
XX_FORMAT_READER_CLOSE_BODY(xx_luks, xx_luks_free, format)

static const xx_format_search_desc k_desc = {
    k_types, sizeof(k_types) / sizeof(k_types[0]), k_anchors, sizeof(k_anchors) / sizeof(k_anchors[0]), xx_luks_search_open, xx_luks_search_close, false};

static xx_format_search_state *xx_luks_create_format_search(xx_format_extractor *self, xx_io_device *device, const xx_list_s *options, xx_pd_struct *pd)
XX_FORMAT_SEARCH_CREATE_BODY(k_desc)

xx_format_extractor xx_luks_extractor = XX_FORMAT_SEARCH_CALLBACKS(xx_luks_create_format_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(luks, k_desc)
/* END GENERATED ABSTRACT EXTRACTOR */
