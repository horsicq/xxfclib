/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

/* xx_pakleo_extractor.c - search raw data for PAKLEO.
 *
 * Scans for:
 *   4C 45 4F 4C 5A 57 20 2D 20 28 63 29 20 4C 65 6F 6E 61 72 64 75 73 20 4C 65 6F 6E 61 72 64 69 20 31 39 39 33 at +0  ("LEOLZW - (c) Leonardus Leonardi 1993")
 * Offset 0 is always tried as well.
 * Each candidate must be accepted by the pakleo reader, which also measures it,
 * and named by the detector, both on a view that starts at the candidate.
 * See xx_format_extractor_engine.h.
 */

#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/archive/pakleo/xx_pakleo.h"

static const uint8_t k_anchor0[] = {0x4C, 0x45, 0x4F, 0x4C, 0x5A, 0x57, 0x20, 0x2D, 0x20, 0x28, 0x63, 0x29, 0x20, 0x4C, 0x65, 0x6F, 0x6E, 0x61,
                                    0x72, 0x64, 0x75, 0x73, 0x20, 0x4C, 0x65, 0x6F, 0x6E, 0x61, 0x72, 0x64, 0x69, 0x20, 0x31, 0x39, 0x39, 0x33};

static const xx_format_search_anchor k_anchors[] = {
    {k_anchor0, sizeof(k_anchor0), 0U},
};

static const xx_file_type_t k_types[] = {XX_FILE_TYPE_PAKLEO};

static Abstractformat *xx_pakleo_search_open(xx_io_device *window)
XX_FORMAT_READER_OPEN_BODY(xx_pakleo, reader, xx_pakleo_create, window)

static void xx_pakleo_search_close(Abstractformat *format)
XX_FORMAT_READER_CLOSE_BODY(xx_pakleo, xx_pakleo_free, format)

static const xx_format_search_desc k_desc = {
    k_types, sizeof(k_types) / sizeof(k_types[0]), k_anchors, sizeof(k_anchors) / sizeof(k_anchors[0]), xx_pakleo_search_open, xx_pakleo_search_close, false};

static xx_format_search_state *xx_pakleo_create_format_search(xx_format_extractor *self, xx_io_device *device, const xx_list_s *options, xx_pd_struct *pd)
XX_FORMAT_SEARCH_CREATE_BODY(k_desc)

xx_format_extractor xx_pakleo_extractor = XX_FORMAT_SEARCH_CALLBACKS(xx_pakleo_create_format_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(pakleo, k_desc)
/* END GENERATED ABSTRACT EXTRACTOR */
