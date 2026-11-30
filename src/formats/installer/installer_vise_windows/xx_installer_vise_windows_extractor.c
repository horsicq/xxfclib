/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

/* Search raw data for Installer VISE for Windows.
 * The reader validates and measures each candidate, and the detector must
 * name the same format on the candidate view. Offset 0 is always tried.
 * See xx_format_extractor_engine.h.
 */

#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/installer/installer_vise_windows/xx_installer_vise_windows.h"

static const uint8_t k_anchor0[] = {0x4D, 0x5A};
static const xx_format_search_anchor k_anchors[] = {
    {k_anchor0, sizeof(k_anchor0), 0U},
};

static const xx_file_type_t k_types[] = {XX_FILE_TYPE_INSTALLER_VISE_WINDOWS};

static Abstractformat *xx_installer_vise_windows_search_open(xx_io_device *window)
XX_FORMAT_READER_OPEN_BODY(xx_installer_vise_windows, reader, xx_installer_vise_windows_create, window)

static void xx_installer_vise_windows_search_close(Abstractformat *format)
XX_FORMAT_READER_CLOSE_BODY(xx_installer_vise_windows, xx_installer_vise_windows_free, format)

static const xx_format_search_desc k_desc = {k_types,
                                             sizeof(k_types) / sizeof(k_types[0]),
                                             k_anchors,
                                             sizeof(k_anchors) / sizeof(k_anchors[0]),
                                             xx_installer_vise_windows_search_open,
                                             xx_installer_vise_windows_search_close,
                                             false};

static xx_format_search_state *xx_installer_vise_windows_create_format_search(xx_format_extractor *self, xx_io_device *device, const xx_list_s *options, xx_pd_struct *pd)
XX_FORMAT_SEARCH_CREATE_BODY(k_desc)

xx_format_extractor xx_installer_vise_windows_extractor = XX_FORMAT_SEARCH_CALLBACKS(xx_installer_vise_windows_create_format_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(installer_vise_windows, k_desc)
/* END GENERATED ABSTRACT EXTRACTOR */
