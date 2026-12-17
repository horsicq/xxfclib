/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

/* xx_unity_serialized_extractor.c - search raw data for unity_serialized.
 *
 * Candidates use a fixed signature and the full bounded reader validation.
 * Each candidate must be accepted by the unity_serialized reader, which also measures it,
 * and named by the detector, both on a view that starts at the candidate.
 * See xx_format_extractor_engine.h.
 */

#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/game/unity_serialized/xx_unity_serialized.h"

static const xx_file_type_t k_types[] = {XX_FILE_TYPE_UNITY_SERIALIZED};

static Abstractformat *xx_unity_serialized_search_open(xx_io_device *window)
XX_FORMAT_READER_OPEN_BODY(xx_unity_serialized, reader, xx_unity_serialized_create, window)

static void xx_unity_serialized_search_close(Abstractformat *format)
XX_FORMAT_READER_CLOSE_BODY(xx_unity_serialized, xx_unity_serialized_free, format)

static const uint8_t anchor_bytes[] = {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x16, 0x00, 0x00, 0x00, 0x00};
static const uint8_t classic_versions[][4] = {
    {0, 0, 0, 17}, {0, 0, 0, 18}, {0, 0, 0, 19}, {0, 0, 0, 20}, {0, 0, 0, 21},
};
static const xx_format_search_anchor anchors[] = {
    {anchor_bytes, sizeof(anchor_bytes), 0U},
    {classic_versions[0], sizeof(classic_versions[0]), 8U},
    {classic_versions[1], sizeof(classic_versions[1]), 8U},
    {classic_versions[2], sizeof(classic_versions[2]), 8U},
    {classic_versions[3], sizeof(classic_versions[3]), 8U},
    {classic_versions[4], sizeof(classic_versions[4]), 8U},
};

static const xx_format_search_desc k_desc = {
    k_types, sizeof(k_types) / sizeof(k_types[0]), anchors, sizeof(anchors) / sizeof(anchors[0]), xx_unity_serialized_search_open, xx_unity_serialized_search_close, false};

static xx_format_search_state *xx_unity_serialized_create_format_search(xx_format_extractor *self, xx_io_device *device, const xx_list_s *options, xx_pd_struct *pd)
XX_FORMAT_SEARCH_CREATE_BODY(k_desc)

xx_format_extractor xx_unity_serialized_extractor = XX_FORMAT_SEARCH_CALLBACKS(xx_unity_serialized_create_format_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(unity_serialized, k_desc)
/* END GENERATED ABSTRACT EXTRACTOR */
