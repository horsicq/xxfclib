/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

/* xx_mpeg_transport_stream_extractor.c - search raw data for mpeg_transport_stream.
 *
 * Candidates use a fixed signature and the full bounded reader validation.
 * Each candidate must be accepted by the mpeg_transport_stream reader, which also measures it,
 * and named by the detector, both on a view that starts at the candidate.
 * See xx_format_extractor_engine.h.
 */

#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/video/mpeg_transport_stream/xx_mpeg_transport_stream.h"

static const xx_file_type_t k_types[] = {XX_FILE_TYPE_MPEG_TRANSPORT_STREAM};

static Abstractformat *xx_mpeg_transport_stream_search_open(xx_io_device *window)
XX_FORMAT_READER_OPEN_BODY(xx_mpeg_transport_stream, reader, xx_mpeg_transport_stream_create, window)

static void xx_mpeg_transport_stream_search_close(Abstractformat *format)
XX_FORMAT_READER_CLOSE_BODY(xx_mpeg_transport_stream, xx_mpeg_transport_stream_free, format)

static const uint8_t anchor_0[] = {0x47};
static const xx_format_search_anchor anchors[] = {{anchor_0, sizeof(anchor_0), 0}};

static const xx_format_search_desc k_desc = {
    k_types, sizeof(k_types) / sizeof(k_types[0]), anchors, 1U, xx_mpeg_transport_stream_search_open, xx_mpeg_transport_stream_search_close, false};

static xx_format_search_state *xx_mpeg_transport_stream_create_format_search(xx_format_extractor *self, xx_io_device *device, const xx_list_s *options, xx_pd_struct *pd)
XX_FORMAT_SEARCH_CREATE_BODY(k_desc)

xx_format_extractor xx_mpeg_transport_stream_extractor = XX_FORMAT_SEARCH_CALLBACKS(xx_mpeg_transport_stream_create_format_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(mpeg_transport_stream, k_desc)
/* END GENERATED ABSTRACT EXTRACTOR */
