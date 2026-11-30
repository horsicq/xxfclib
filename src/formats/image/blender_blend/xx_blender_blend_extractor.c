/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

/* xx_blender_blend_extractor.c - search raw data for blender_blend.
 *
 * Candidates use a fixed signature and the full bounded reader validation.
 * Each candidate must be accepted by the blender_blend reader, which also measures it,
 * and named by the detector, both on a view that starts at the candidate.
 * See xx_format_extractor_engine.h.
 */

#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/image/blender_blend/xx_blender_blend.h"

static const xx_file_type_t k_types[] = {XX_FILE_TYPE_BLENDER_BLEND};

static Abstractformat *xx_blender_blend_search_open(xx_io_device *window)
XX_FORMAT_READER_OPEN_BODY(xx_blender_blend, reader, xx_blender_blend_create, window)

static void xx_blender_blend_search_close(Abstractformat *format)
XX_FORMAT_READER_CLOSE_BODY(xx_blender_blend, xx_blender_blend_free, format)

static const uint8_t anchor_bytes[] = {0x42, 0x4c, 0x45, 0x4e, 0x44, 0x45, 0x52};
static const xx_format_search_anchor anchors[] = {{anchor_bytes, sizeof(anchor_bytes), 0}};

static const xx_format_search_desc k_desc = {k_types, sizeof(k_types) / sizeof(k_types[0]), anchors, 1U, xx_blender_blend_search_open, xx_blender_blend_search_close,
                                             false};

static xx_format_search_state *xx_blender_blend_create_format_search(xx_format_extractor *self, xx_io_device *device, const xx_list_s *options, xx_pd_struct *pd)
XX_FORMAT_SEARCH_CREATE_BODY(k_desc)

xx_format_extractor xx_blender_blend_extractor = XX_FORMAT_SEARCH_CALLBACKS(xx_blender_blend_create_format_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(blender_blend, k_desc)
/* END GENERATED ABSTRACT EXTRACTOR */
