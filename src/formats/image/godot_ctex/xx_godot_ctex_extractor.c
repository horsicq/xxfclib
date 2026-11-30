/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

/* xx_godot_ctex_extractor.c - search raw data for godot_ctex.
 *
 * Candidates use a fixed signature and the full bounded reader validation.
 * Each candidate must be accepted by the godot_ctex reader, which also measures it,
 * and named by the detector, both on a view that starts at the candidate.
 * See xx_format_extractor_engine.h.
 */

#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/image/godot_ctex/xx_godot_ctex.h"

static const xx_file_type_t k_types[] = {XX_FILE_TYPE_GODOT_CTEX};

static Abstractformat *xx_godot_ctex_search_open(xx_io_device *window)
XX_FORMAT_READER_OPEN_BODY(xx_godot_ctex, reader, xx_godot_ctex_create, window)

static void xx_godot_ctex_search_close(Abstractformat *format)
XX_FORMAT_READER_CLOSE_BODY(xx_godot_ctex, xx_godot_ctex_free, format)

static const uint8_t anchor_bytes[] = {0x47, 0x53, 0x54, 0x32};
static const xx_format_search_anchor anchors[] = {{anchor_bytes, sizeof(anchor_bytes), 0}};

static const xx_format_search_desc k_desc = {k_types, sizeof(k_types) / sizeof(k_types[0]), anchors, 1U, xx_godot_ctex_search_open, xx_godot_ctex_search_close, false};

static xx_format_search_state *xx_godot_ctex_create_format_search(xx_format_extractor *self, xx_io_device *device, const xx_list_s *options, xx_pd_struct *pd)
XX_FORMAT_SEARCH_CREATE_BODY(k_desc)

xx_format_extractor xx_godot_ctex_extractor = XX_FORMAT_SEARCH_CALLBACKS(xx_godot_ctex_create_format_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(godot_ctex, k_desc)
/* END GENERATED ABSTRACT EXTRACTOR */
