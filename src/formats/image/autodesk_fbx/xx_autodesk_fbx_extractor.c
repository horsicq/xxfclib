/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

/* xx_autodesk_fbx_extractor.c - search raw data for autodesk_fbx.
 *
 * Candidates use a fixed signature and the full bounded reader validation.
 * Each candidate must be accepted by the autodesk_fbx reader, which also measures it,
 * and named by the detector, both on a view that starts at the candidate.
 * See xx_format_extractor_engine.h.
 */

#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/image/autodesk_fbx/xx_autodesk_fbx.h"

static const xx_file_type_t k_types[] = {XX_FILE_TYPE_AUTODESK_FBX};

static Abstractformat *xx_autodesk_fbx_search_open(xx_io_device *window)
XX_FORMAT_READER_OPEN_BODY(xx_autodesk_fbx, reader, xx_autodesk_fbx_create, window)

static void xx_autodesk_fbx_search_close(Abstractformat *format)
XX_FORMAT_READER_CLOSE_BODY(xx_autodesk_fbx, xx_autodesk_fbx_free, format)

static const uint8_t anchor_bytes[] = {0x4b, 0x61, 0x79, 0x64, 0x61, 0x72, 0x61, 0x20, 0x46, 0x42, 0x58, 0x20,
                                       0x42, 0x69, 0x6e, 0x61, 0x72, 0x79, 0x20, 0x20, 0x00, 0x1a, 0x00};
static const xx_format_search_anchor anchors[] = {{anchor_bytes, sizeof(anchor_bytes), 0}};

static const xx_format_search_desc k_desc = {k_types, sizeof(k_types) / sizeof(k_types[0]), anchors, 1U, xx_autodesk_fbx_search_open, xx_autodesk_fbx_search_close,
                                             false};

static xx_format_search_state *xx_autodesk_fbx_create_format_search(xx_format_extractor *self, xx_io_device *device, const xx_list_s *options, xx_pd_struct *pd)
XX_FORMAT_SEARCH_CREATE_BODY(k_desc)

xx_format_extractor xx_autodesk_fbx_extractor = XX_FORMAT_SEARCH_CALLBACKS(xx_autodesk_fbx_create_format_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(autodesk_fbx, k_desc)
/* END GENERATED ABSTRACT EXTRACTOR */
