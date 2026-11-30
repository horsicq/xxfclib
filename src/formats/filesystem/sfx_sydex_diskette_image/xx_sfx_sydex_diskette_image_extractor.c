/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

/* xx_sfx_sydex_diskette_image_extractor.c - search raw data for Sydex self-extracting diskette images.
 *
 * Every supported container starts with an MZ executable header.
 * Offset 0 is always tried as well. The reader validates the executable
 * structure and its archive payload; the detector must identify the same
 * format on the candidate view. See xx_format_extractor_engine.h.
 */

#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/filesystem/sfx_sydex_diskette_image/xx_sfx_sydex_diskette_image.h"

static const uint8_t k_anchor0[] = {0x4D, 0x5A};

static const xx_format_search_anchor k_anchors[] = {
    {k_anchor0, sizeof(k_anchor0), 0U},
};

static const xx_file_type_t k_types[] = {XX_FILE_TYPE_SFX_SYDEX_DISKETTE_IMAGE};

static Abstractformat *xx_sfx_sydex_diskette_image_search_open(xx_io_device *window)
XX_FORMAT_READER_OPEN_BODY(xx_sfx_sydex_diskette_image, reader, xx_sfx_sydex_diskette_image_create, window)

static void xx_sfx_sydex_diskette_image_search_close(Abstractformat *format)
XX_FORMAT_READER_CLOSE_BODY(xx_sfx_sydex_diskette_image, xx_sfx_sydex_diskette_image_free, format)

static const xx_format_search_desc k_desc = {k_types,
                                             sizeof(k_types) / sizeof(k_types[0]),
                                             k_anchors,
                                             sizeof(k_anchors) / sizeof(k_anchors[0]),
                                             xx_sfx_sydex_diskette_image_search_open,
                                             xx_sfx_sydex_diskette_image_search_close,
                                             false};

static xx_format_search_state *xx_sfx_sydex_diskette_image_create_format_search(xx_format_extractor *self, xx_io_device *device, const xx_list_s *options,
                                                                                xx_pd_struct *pd)
XX_FORMAT_SEARCH_CREATE_BODY(k_desc)

xx_format_extractor xx_sfx_sydex_diskette_image_extractor = XX_FORMAT_SEARCH_CALLBACKS(xx_sfx_sydex_diskette_image_create_format_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(sfx_sydex_diskette_image, k_desc)
/* END GENERATED ABSTRACT EXTRACTOR */
