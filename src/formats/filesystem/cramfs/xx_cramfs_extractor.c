/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

/* xx_cramfs_extractor.c - search raw data for CRAMFS.
 *
 * Scans for:
 *   45 3D CD 28 at +0  ("E=.(")
 *   28 CD 3D 45 at +0  ("(.=E")
 * Offset 0 is always tried as well.
 * Each candidate must be accepted by the cramfs reader, which also measures it,
 * and named by the detector, both on a view that starts at the candidate.
 * See xx_format_extractor_engine.h.
 */

#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/filesystem/cramfs/xx_cramfs.h"

static const uint8_t k_anchor0[] = {0x45, 0x3D, 0xCD, 0x28};
static const uint8_t k_anchor1[] = {0x28, 0xCD, 0x3D, 0x45};

static const xx_format_search_anchor k_anchors[] = {
    {k_anchor0, sizeof(k_anchor0), 0U},
    {k_anchor1, sizeof(k_anchor1), 0U},
};

static const xx_file_type_t k_types[] = {XX_FILE_TYPE_CRAMFS};

static Abstractformat *xx_cramfs_search_open(xx_io_device *window)
XX_FORMAT_READER_OPEN_BODY(xx_cramfs, reader, xx_cramfs_create, window)

static void xx_cramfs_search_close(Abstractformat *format)
XX_FORMAT_READER_CLOSE_BODY(xx_cramfs, xx_cramfs_free, format)

static const xx_format_search_desc k_desc = {
    k_types, sizeof(k_types) / sizeof(k_types[0]), k_anchors, sizeof(k_anchors) / sizeof(k_anchors[0]), xx_cramfs_search_open, xx_cramfs_search_close, false};

static xx_format_search_state *xx_cramfs_create_format_search(xx_format_extractor *self, xx_io_device *device, const xx_list_s *options, xx_pd_struct *pd)
XX_FORMAT_SEARCH_CREATE_BODY(k_desc)

xx_format_extractor xx_cramfs_extractor = XX_FORMAT_SEARCH_CALLBACKS(xx_cramfs_create_format_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(cramfs, k_desc)
/* END GENERATED ABSTRACT EXTRACTOR */
