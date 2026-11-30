/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

/* xx_jgpak_extractor.c - search raw data for JGPAK.
 *
 * Scans for:
 *   4A 47 50 41 4B 00 01 at +0  ("JGPAK..")
 * Offset 0 is always tried as well.
 * Each candidate must be accepted by the jgpak reader, which also measures it,
 * and named by the detector, both on a view that starts at the candidate.
 * See xx_format_extractor_engine.h.
 */

#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/archive/jgpak/xx_jgpak.h"

static const uint8_t k_anchor0[] = {0x4A, 0x47, 0x50, 0x41, 0x4B, 0x00, 0x01};

static const xx_format_search_anchor k_anchors[] = {
    {k_anchor0, sizeof(k_anchor0), 0U},
};

static const xx_file_type_t k_types[] = {XX_FILE_TYPE_JGPAK};

static Abstractformat *xx_jgpak_search_open(xx_io_device *window)
XX_FORMAT_READER_OPEN_BODY(xx_jgpak, reader, xx_jgpak_create, window)

static void xx_jgpak_search_close(Abstractformat *format)
XX_FORMAT_READER_CLOSE_BODY(xx_jgpak, xx_jgpak_free, format)

static const xx_format_search_desc k_desc = {
    k_types, sizeof(k_types) / sizeof(k_types[0]), k_anchors, sizeof(k_anchors) / sizeof(k_anchors[0]), xx_jgpak_search_open, xx_jgpak_search_close, false};

static xx_format_search_state *xx_jgpak_create_format_search(xx_format_extractor *self, xx_io_device *device, const xx_list_s *options, xx_pd_struct *pd)
XX_FORMAT_SEARCH_CREATE_BODY(k_desc)

xx_format_extractor xx_jgpak_extractor = XX_FORMAT_SEARCH_CALLBACKS(xx_jgpak_create_format_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(jgpak, k_desc)
/* END GENERATED ABSTRACT EXTRACTOR */
