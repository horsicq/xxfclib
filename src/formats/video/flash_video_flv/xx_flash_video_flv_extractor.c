/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

/* xx_flash_video_flv_extractor.c - search raw data for flash_video_flv.
 *
 * Candidates use a fixed signature and the full bounded reader validation.
 * Each candidate must be accepted by the flash_video_flv reader, which also measures it,
 * and named by the detector, both on a view that starts at the candidate.
 * See xx_format_extractor_engine.h.
 */

#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/video/flash_video_flv/xx_flash_video_flv.h"

static const xx_file_type_t k_types[] = {XX_FILE_TYPE_FLASH_VIDEO_FLV};

static Abstractformat *xx_flash_video_flv_search_open(xx_io_device *window)
XX_FORMAT_READER_OPEN_BODY(xx_flash_video_flv, reader, xx_flash_video_flv_create, window)

static void xx_flash_video_flv_search_close(Abstractformat *format)
XX_FORMAT_READER_CLOSE_BODY(xx_flash_video_flv, xx_flash_video_flv_free, format)

static const uint8_t anchor_bytes[] = {0x46, 0x4c, 0x56};
static const xx_format_search_anchor anchors[] = {{anchor_bytes, sizeof(anchor_bytes), 0}};

static const xx_format_search_desc k_desc = {k_types, sizeof(k_types) / sizeof(k_types[0]), anchors, 1U, xx_flash_video_flv_search_open, xx_flash_video_flv_search_close,
                                             false};

static xx_format_search_state *xx_flash_video_flv_create_format_search(xx_format_extractor *self, xx_io_device *device, const xx_list_s *options, xx_pd_struct *pd)
XX_FORMAT_SEARCH_CREATE_BODY(k_desc)

xx_format_extractor xx_flash_video_flv_extractor = XX_FORMAT_SEARCH_CALLBACKS(xx_flash_video_flv_create_format_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(flash_video_flv, k_desc)
/* END GENERATED ABSTRACT EXTRACTOR */
