/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

/* xx_nintendo_nds_extractor.c - search raw data for nintendo_nds.
 *
 * Candidates use a fixed signature and the full bounded reader validation.
 * Each candidate must be accepted by the nintendo_nds reader, which also measures it,
 * and named by the detector, both on a view that starts at the candidate.
 * See xx_format_extractor_engine.h.
 */

#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/game/nintendo_nds/xx_nintendo_nds.h"

static const xx_file_type_t k_types[] = {XX_FILE_TYPE_NINTENDO_NDS};

static Abstractformat *xx_nintendo_nds_search_open(xx_io_device *window)
XX_FORMAT_READER_OPEN_BODY(xx_nintendo_nds, reader, xx_nintendo_nds_create, window)

static void xx_nintendo_nds_search_close(Abstractformat *format)
XX_FORMAT_READER_CLOSE_BODY(xx_nintendo_nds, xx_nintendo_nds_free, format)

static const uint8_t retail_anchor[] = {0x24, 0xff, 0xae, 0x51, 0x69, 0x9a, 0xa2, 0x21, 0x3d, 0x84, 0x82, 0x0a, 0x84, 0xe4, 0x09, 0xad};
static const uint8_t homebrew_anchor[] = {0xc8, 0x60, 0x4f, 0xe2, 0x01, 0x70};
static const xx_format_search_anchor anchors[] = {
    {retail_anchor, sizeof(retail_anchor), 192},
    {homebrew_anchor, sizeof(homebrew_anchor), 192},
};

static const xx_format_search_desc k_desc = {
    k_types, sizeof(k_types) / sizeof(k_types[0]), anchors, sizeof(anchors) / sizeof(anchors[0]), xx_nintendo_nds_search_open, xx_nintendo_nds_search_close, false};

static xx_format_search_state *xx_nintendo_nds_create_format_search(xx_format_extractor *self, xx_io_device *device, const xx_list_s *options, xx_pd_struct *pd)
XX_FORMAT_SEARCH_CREATE_BODY(k_desc)

xx_format_extractor xx_nintendo_nds_extractor = XX_FORMAT_SEARCH_CALLBACKS(xx_nintendo_nds_create_format_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(nintendo_nds, k_desc)
/* END GENERATED ABSTRACT EXTRACTOR */
