/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

/* Search candidates are validated by both the reader and the detector.
 * Formats without a fixed signature are considered at offset zero only.
 * See ../xx_format_extractor_engine.h.
 */
#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/filesystem/mame_floppy_image_mfi/xx_mame_floppy_image_mfi.h"

static const uint8_t k_anchor0[] = {0x4D, 0x41, 0x4D, 0x45, 0x46, 0x4C, 0x4F, 0x50, 0x50, 0x59, 0x49, 0x4D, 0x41, 0x47, 0x45};
static const uint8_t k_anchor1[] = {0x4D, 0x45, 0x53, 0x53, 0x46, 0x4C, 0x4F, 0x50, 0x50, 0x59, 0x49, 0x4D, 0x41, 0x47, 0x45};

static const xx_format_search_anchor k_anchors[] = {
    {k_anchor0, sizeof(k_anchor0), 0U},
    {k_anchor1, sizeof(k_anchor1), 0U},
};

static const xx_file_type_t k_types[] = {XX_FILE_TYPE_MAME_FLOPPY_IMAGE_MFI};

static Abstractformat *xx_mame_floppy_image_mfi_search_open(xx_io_device *window)
XX_FORMAT_READER_OPEN_BODY(xx_mame_floppy_image_mfi, reader, xx_mame_floppy_image_mfi_create, window)
static void xx_mame_floppy_image_mfi_search_close(Abstractformat *format)
XX_FORMAT_READER_CLOSE_BODY(xx_mame_floppy_image_mfi, xx_mame_floppy_image_mfi_free, format)
static const xx_format_search_desc k_desc = {k_types,
                                             sizeof(k_types) / sizeof(k_types[0]),
                                             k_anchors,
                                             sizeof(k_anchors) / sizeof(k_anchors[0]),
                                             xx_mame_floppy_image_mfi_search_open,
                                             xx_mame_floppy_image_mfi_search_close,
                                             false};
static xx_format_search_state *xx_mame_floppy_image_mfi_search_create(xx_format_extractor *self, xx_io_device *device, const xx_list_s *options, xx_pd_struct *pd)
XX_FORMAT_SEARCH_CREATE_BODY(k_desc)
xx_format_extractor xx_mame_floppy_image_mfi_extractor = XX_FORMAT_SEARCH_CALLBACKS(xx_mame_floppy_image_mfi_search_create);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(mame_floppy_image_mfi, k_desc)
/* END GENERATED ABSTRACT EXTRACTOR */
