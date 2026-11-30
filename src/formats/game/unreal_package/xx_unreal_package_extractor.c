/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

/* xx_unreal_package_extractor.c - search raw data for unreal_package.
 *
 * Candidates use a fixed signature and the full bounded reader validation.
 * Each candidate must be accepted by the unreal_package reader, which also measures it,
 * and named by the detector, both on a view that starts at the candidate.
 * See xx_format_extractor_engine.h.
 */

#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/game/unreal_package/xx_unreal_package.h"

static const xx_file_type_t k_types[] = {XX_FILE_TYPE_UNREAL_PACKAGE};

static Abstractformat *xx_unreal_package_search_open(xx_io_device *window)
XX_FORMAT_READER_OPEN_BODY(xx_unreal_package, reader, xx_unreal_package_create, window)

static void xx_unreal_package_search_close(Abstractformat *format)
XX_FORMAT_READER_CLOSE_BODY(xx_unreal_package, xx_unreal_package_free, format)

static const uint8_t anchor_bytes[] = {0xc1, 0x83, 0x2a, 0x9e};
static const xx_format_search_anchor anchors[] = {{anchor_bytes, sizeof(anchor_bytes), 0}};

static const xx_format_search_desc k_desc = {k_types, sizeof(k_types) / sizeof(k_types[0]), anchors, 1U, xx_unreal_package_search_open, xx_unreal_package_search_close,
                                             false};

static xx_format_search_state *xx_unreal_package_create_format_search(xx_format_extractor *self, xx_io_device *device, const xx_list_s *options, xx_pd_struct *pd)
XX_FORMAT_SEARCH_CREATE_BODY(k_desc)

xx_format_extractor xx_unreal_package_extractor = XX_FORMAT_SEARCH_CALLBACKS(xx_unreal_package_create_format_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(unreal_package, k_desc)
/* END GENERATED ABSTRACT EXTRACTOR */
