/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

/* xx_t98_next_nfd_extractor.c - search raw data for T98_NEXT_NFD.
 *
 * Candidates are the fixed bytes 5439384644444D494147452E52 at +0.
 * Each candidate must be accepted by the t98_next_nfd reader, which also measures it,
 * and named by the detector, both on a view that starts at the candidate.
 * See xx_format_extractor_engine.h.
 */

#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/filesystem/t98_next_nfd/xx_t98_next_nfd.h"

static const uint8_t k_anchor0[] = {0x54, 0x39, 0x38, 0x46, 0x44, 0x44, 0x4D, 0x49, 0x41, 0x47, 0x45, 0x2E, 0x52};

static const xx_format_search_anchor k_anchors[] = {
    {k_anchor0, sizeof(k_anchor0), 0U},
};

static const xx_file_type_t k_types[] = {XX_FILE_TYPE_T98_NEXT_NFD};

static Abstractformat *xx_t98_next_nfd_search_open(xx_io_device *window)
XX_FORMAT_READER_OPEN_BODY(xx_t98_next_nfd, reader, xx_t98_next_nfd_create, window)

static void xx_t98_next_nfd_search_close(Abstractformat *format)
XX_FORMAT_READER_CLOSE_BODY(xx_t98_next_nfd, xx_t98_next_nfd_free, format)

static const xx_format_search_desc k_desc = {
    k_types, sizeof(k_types) / sizeof(k_types[0]), k_anchors, sizeof(k_anchors) / sizeof(k_anchors[0]), xx_t98_next_nfd_search_open, xx_t98_next_nfd_search_close, false};

static xx_format_search_state *xx_t98_next_nfd_create_format_search(xx_format_extractor *self, xx_io_device *device, const xx_list_s *options, xx_pd_struct *pd)
XX_FORMAT_SEARCH_CREATE_BODY(k_desc)

xx_format_extractor xx_t98_next_nfd_extractor = XX_FORMAT_SEARCH_CALLBACKS(xx_t98_next_nfd_create_format_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(t98_next_nfd, k_desc)
/* END GENERATED ABSTRACT EXTRACTOR */
