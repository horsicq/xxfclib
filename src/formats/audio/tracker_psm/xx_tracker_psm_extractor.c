/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * Independent primary-layout implementation; stored encoded components only.
 */
/* Layout: https://raw.githubusercontent.com/OpenMPT/openmpt/master/soundlib/Load_psm.cpp
 * New Epic MASI PSM FILE/MAINSONG containers with regular4-byte pattern IDs, up to256 patterns/samples/32 channels and one song. Validates chunk tiling, OPLH
 * playlist/settings opcode framing, packed row extents (including well-framed inactive rows, at most256 total), all used sample identities/loops/rates and order
 * references. Exports original chunks; sample bytes remain delta-coded, no decoding/playback. PSM16/Sinaria, unknown opcodes/chunks and extension modes rejected.256MiB
 * cap.
 */
#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/audio/tracker_psm/xx_tracker_psm.h"
static const xx_file_type_t types[] = {XX_FILE_TYPE_TRACKER_PSM};
static Abstractformat *open_reader(xx_io_device *d)
XX_FORMAT_READER_OPEN_BODY(xx_tracker_psm, r, xx_tracker_psm_create, d)
static void close_reader(Abstractformat *f)
XX_FORMAT_READER_CLOSE_BODY(xx_tracker_psm, xx_tracker_psm_free, f)
static const uint8_t bytes_0[] = {0x50, 0x53, 0x4d, 0x20};
static const xx_format_search_anchor anchors[] = {{bytes_0, sizeof(bytes_0), 0}};
static const xx_format_search_desc desc = {types, 1U, anchors, sizeof(anchors) / sizeof(anchors[0]), open_reader, close_reader, false};
static xx_format_search_state *create_search(xx_format_extractor *x, xx_io_device *d, const xx_list_s *o, xx_pd_struct *pd)
XX_FORMAT_SEARCH_CREATE_BODY_PARAMS(desc, x, d, o, pd)
xx_format_extractor xx_tracker_psm_extractor = XX_FORMAT_SEARCH_CALLBACKS(create_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(tracker_psm, desc)
/* END GENERATED ABSTRACT EXTRACTOR */
