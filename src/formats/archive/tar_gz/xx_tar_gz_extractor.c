/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

/* xx_tar_gz_extractor.c - search raw data for TAR.GZ.
 *
 * Scans for:
 *   1F 8B 08 at +0  ("...")
 * Offset 0 is always tried as well.
 * Each candidate must be accepted by the tar_gz reader, which also measures it,
 * and named by the detector, both on a view that starts at the candidate.
 * See xx_format_extractor_engine.h.
 */

#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/archive/tar_gz/xx_tar_gz.h"

static const uint8_t k_anchor0[] = {0x1F, 0x8B, 0x08};

static const xx_format_search_anchor k_anchors[] = {
    {k_anchor0, sizeof(k_anchor0), 0U},
};

static const xx_file_type_t k_types[] = {XX_FILE_TYPE_TAR_GZ};

static Abstractformat *xx_tar_gz_search_open(xx_io_device *window)
XX_FORMAT_READER_OPEN_BODY(xx_tar_gz, reader, xx_tar_gz_create, window)

static void xx_tar_gz_search_close(Abstractformat *format)
XX_FORMAT_READER_CLOSE_BODY(xx_tar_gz, xx_tar_gz_free, format)

static const xx_format_search_desc k_desc = {
    k_types, sizeof(k_types) / sizeof(k_types[0]), k_anchors, sizeof(k_anchors) / sizeof(k_anchors[0]), xx_tar_gz_search_open, xx_tar_gz_search_close, false};

static xx_format_search_state *xx_tar_gz_create_format_search(xx_format_extractor *self, xx_io_device *device, const xx_list_s *options, xx_pd_struct *pd)
XX_FORMAT_SEARCH_CREATE_BODY(k_desc)

xx_format_extractor xx_tar_gz_extractor = XX_FORMAT_SEARCH_CALLBACKS(xx_tar_gz_create_format_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(tar_gz, k_desc)
/* END GENERATED ABSTRACT EXTRACTOR */
