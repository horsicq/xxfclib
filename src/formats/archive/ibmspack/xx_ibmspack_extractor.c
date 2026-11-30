/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

/* xx_ibmspack_extractor.c - search raw data for IBMSPACK.
 *
 * The format has no fixed signature the detector checks in its first
 * 64 bytes, so it cannot be recognised inside other data: the search
 * tries offset 0 only.
 * Each candidate must be accepted by the ibmspack reader, which also measures it,
 * and named by the detector, both on a view that starts at the candidate.
 * See xx_format_extractor_engine.h.
 */

#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/archive/ibmspack/xx_ibmspack.h"

static const xx_file_type_t k_types[] = {XX_FILE_TYPE_IBMSPACK};

static Abstractformat *xx_ibmspack_search_open(xx_io_device *window)
XX_FORMAT_READER_OPEN_BODY(xx_ibmspack, reader, xx_ibmspack_create, window)

static void xx_ibmspack_search_close(Abstractformat *format)
XX_FORMAT_READER_CLOSE_BODY(xx_ibmspack, xx_ibmspack_free, format)

static const xx_format_search_desc k_desc = {k_types, sizeof(k_types) / sizeof(k_types[0]), NULL, 0U, xx_ibmspack_search_open, xx_ibmspack_search_close, false};

static xx_format_search_state *xx_ibmspack_create_format_search(xx_format_extractor *self, xx_io_device *device, const xx_list_s *options, xx_pd_struct *pd)
XX_FORMAT_SEARCH_CREATE_BODY(k_desc)

xx_format_extractor xx_ibmspack_extractor = XX_FORMAT_SEARCH_CALLBACKS(xx_ibmspack_create_format_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(ibmspack, k_desc)
/* END GENERATED ABSTRACT EXTRACTOR */
