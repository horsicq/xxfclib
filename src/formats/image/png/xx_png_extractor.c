/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

/* xx_png_extractor.c - raw-data search for Microsoft PNG.
 *
 * Candidates are nominated by a fixed signature; the reader validates the
 * structure and the detector must confirm the type before a find is returned.
 * See xx_format_extractor_engine.h for the shared bounded search engine.
 */

#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/image/png/xx_png.h"

static const uint8_t k_anchor0[] = {0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A, 0x00, 0x00, 0x00, 0x0D, 0x49, 0x48, 0x44, 0x52};

static const xx_format_search_anchor k_anchors[] = {
    {k_anchor0, sizeof(k_anchor0), 0U},
};

static const xx_file_type_t k_types[] = {XX_FILE_TYPE_PNG};

static Abstractformat *xx_png_search_open(xx_io_device *window)
XX_FORMAT_READER_OPEN_BODY(xx_png, reader, xx_png_create, window)

static void xx_png_search_close(Abstractformat *format)
XX_FORMAT_READER_CLOSE_BODY(xx_png, xx_png_free, format)

static const xx_format_search_desc k_desc = {
    k_types, sizeof(k_types) / sizeof(k_types[0]), k_anchors, sizeof(k_anchors) / sizeof(k_anchors[0]), xx_png_search_open, xx_png_search_close, false};

static xx_format_search_state *xx_png_create_format_search(xx_format_extractor *self, xx_io_device *device, const xx_list_s *options, xx_pd_struct *pd)
XX_FORMAT_SEARCH_CREATE_BODY(k_desc)

xx_format_extractor xx_png_extractor = XX_FORMAT_SEARCH_CALLBACKS(xx_png_create_format_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(png, k_desc)
/* END GENERATED ABSTRACT EXTRACTOR */
