/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

/* xx_wintermutedcp_extractor.c - search raw data for WintermuteDCP.
 *
 * Scans for:
 *   DE AD C0 DE at +0  ("....")
 * Offset 0 is always tried as well.
 * Each candidate must be accepted by the wintermutedcp reader, which also measures it,
 * and named by the detector, both on a view that starts at the candidate.
 * See xx_format_extractor_engine.h.
 */

#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/game/wintermutedcp/xx_wintermutedcp.h"

static const uint8_t k_anchor0[] = {0xDE, 0xAD, 0xC0, 0xDE};

static const xx_format_search_anchor k_anchors[] = {
    {k_anchor0, sizeof(k_anchor0), 0U},
};

static const xx_file_type_t k_types[] = {XX_FILE_TYPE_WINTERMUTEDCP};

static Abstractformat *xx_wintermutedcp_search_open(xx_io_device *window)
XX_FORMAT_READER_OPEN_BODY(xx_wintermutedcp, reader, xx_wintermutedcp_create, window)

static void xx_wintermutedcp_search_close(Abstractformat *format)
XX_FORMAT_READER_CLOSE_BODY(xx_wintermutedcp, xx_wintermutedcp_free, format)

static const xx_format_search_desc k_desc = {
    k_types, sizeof(k_types) / sizeof(k_types[0]), k_anchors, sizeof(k_anchors) / sizeof(k_anchors[0]), xx_wintermutedcp_search_open, xx_wintermutedcp_search_close,
    false};

static xx_format_search_state *xx_wintermutedcp_create_format_search(xx_format_extractor *self, xx_io_device *device, const xx_list_s *options, xx_pd_struct *pd)
XX_FORMAT_SEARCH_CREATE_BODY(k_desc)

xx_format_extractor xx_wintermutedcp_extractor = XX_FORMAT_SEARCH_CALLBACKS(xx_wintermutedcp_create_format_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(wintermutedcp, k_desc)
/* END GENERATED ABSTRACT EXTRACTOR */
