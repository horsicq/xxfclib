/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

/* xx_sfx_ebook_compiler_executables_extractor.c - search raw data for eBook Creator / SBook Builder.
 *
 * Scans for:
 *   4D 5A at +0
 * Each candidate must be accepted by the sfx_ebook_compiler_executables reader, which also measures it,
 * and named by the detector, both on a view that starts at the candidate.
 * See xx_format_extractor_engine.h.
 */

#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/document/sfx_ebook_compiler_executables/xx_sfx_ebook_compiler_executables.h"

static const uint8_t k_anchor0[] = {0x4D, 0x5A};

static const xx_format_search_anchor k_anchors[] = {
    {k_anchor0, sizeof(k_anchor0), 0U},
};

static const xx_file_type_t k_types[] = {XX_FILE_TYPE_SFX_EBOOK_COMPILER_EXECUTABLES};

static Abstractformat *xx_sfx_ebook_compiler_executables_search_open(xx_io_device *window)
XX_FORMAT_READER_OPEN_BODY(xx_sfx_ebook_compiler_executables, reader, xx_sfx_ebook_compiler_executables_create, window)

static void xx_sfx_ebook_compiler_executables_search_close(Abstractformat *format)
XX_FORMAT_READER_CLOSE_BODY(xx_sfx_ebook_compiler_executables, xx_sfx_ebook_compiler_executables_free, format)

static const xx_format_search_desc k_desc = {k_types,
                                             sizeof(k_types) / sizeof(k_types[0]),
                                             k_anchors,
                                             sizeof(k_anchors) / sizeof(k_anchors[0]),
                                             xx_sfx_ebook_compiler_executables_search_open,
                                             xx_sfx_ebook_compiler_executables_search_close,
                                             false};

static xx_format_search_state *xx_sfx_ebook_compiler_executables_create_format_search(xx_format_extractor *self, xx_io_device *device, const xx_list_s *options,
                                                                                      xx_pd_struct *pd)
XX_FORMAT_SEARCH_CREATE_BODY(k_desc)

xx_format_extractor xx_sfx_ebook_compiler_executables_extractor = XX_FORMAT_SEARCH_CALLBACKS(xx_sfx_ebook_compiler_executables_create_format_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(sfx_ebook_compiler_executables, k_desc)
/* END GENERATED ABSTRACT EXTRACTOR */
