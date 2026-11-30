/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

/* xx_basis_texture_extractor.c - search raw data for basis_texture.
 *
 * Candidates use a fixed signature and the full bounded reader validation.
 * Each candidate must be accepted by the basis_texture reader, which also measures it,
 * and named by the detector, both on a view that starts at the candidate.
 * See xx_format_extractor_engine.h.
 */

#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/image/basis_texture/xx_basis_texture.h"

static const xx_file_type_t k_types[] = {XX_FILE_TYPE_BASIS_TEXTURE};

static Abstractformat *xx_basis_texture_search_open(xx_io_device *window)
XX_FORMAT_READER_OPEN_BODY(xx_basis_texture, reader, xx_basis_texture_create, window)

static void xx_basis_texture_search_close(Abstractformat *format)
XX_FORMAT_READER_CLOSE_BODY(xx_basis_texture, xx_basis_texture_free, format)

static const uint8_t anchor_0[] = {0x73, 0x42};
static const xx_format_search_anchor anchors[] = {{anchor_0, sizeof(anchor_0), 0}};

static const xx_format_search_desc k_desc = {k_types, sizeof(k_types) / sizeof(k_types[0]), anchors, 1U, xx_basis_texture_search_open, xx_basis_texture_search_close,
                                             false};

static xx_format_search_state *xx_basis_texture_create_format_search(xx_format_extractor *self, xx_io_device *device, const xx_list_s *options, xx_pd_struct *pd)
XX_FORMAT_SEARCH_CREATE_BODY(k_desc)

xx_format_extractor xx_basis_texture_extractor = XX_FORMAT_SEARCH_CALLBACKS(xx_basis_texture_create_format_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(basis_texture, k_desc)
/* END GENERATED ABSTRACT EXTRACTOR */
