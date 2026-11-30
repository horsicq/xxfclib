/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

/* xx_avro_object_extractor.c - search raw data for avro_object.
 *
 * Candidates use a fixed signature and the full bounded reader validation.
 * Each candidate must be accepted by the avro_object reader, which also measures it,
 * and named by the detector, both on a view that starts at the candidate.
 * See xx_format_extractor_engine.h.
 */

#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/other/avro_object/xx_avro_object.h"

static const xx_file_type_t k_types[] = {XX_FILE_TYPE_AVRO_OBJECT};

static Abstractformat *xx_avro_object_search_open(xx_io_device *window)
XX_FORMAT_READER_OPEN_BODY(xx_avro_object, reader, xx_avro_object_create, window)

static void xx_avro_object_search_close(Abstractformat *format)
XX_FORMAT_READER_CLOSE_BODY(xx_avro_object, xx_avro_object_free, format)

static const uint8_t anchor_0[] = {0x4f, 0x62, 0x6a, 0x01};
static const xx_format_search_anchor anchors[] = {
    {anchor_0, sizeof(anchor_0), 0},
};

static const xx_format_search_desc k_desc = {
    k_types, sizeof(k_types) / sizeof(k_types[0]), anchors, sizeof(anchors) / sizeof(anchors[0]), xx_avro_object_search_open, xx_avro_object_search_close, false};

static xx_format_search_state *xx_avro_object_create_format_search(xx_format_extractor *self, xx_io_device *device, const xx_list_s *options, xx_pd_struct *pd)
XX_FORMAT_SEARCH_CREATE_BODY(k_desc)

xx_format_extractor xx_avro_object_extractor = XX_FORMAT_SEARCH_CALLBACKS(xx_avro_object_create_format_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(avro_object, k_desc)
/* END GENERATED ABSTRACT EXTRACTOR */
