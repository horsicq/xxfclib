/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */
#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/game/nintendo_xci/xx_nintendo_xci.h"

static const xx_file_type_t k_types[] = {XX_FILE_TYPE_NINTENDO_XCI};
static Abstractformat *xx_nintendo_xci_search_open(xx_io_device *window)
XX_FORMAT_READER_OPEN_BODY(xx_nintendo_xci, reader, xx_nintendo_xci_create, window)
static void xx_nintendo_xci_search_close(Abstractformat *format)
XX_FORMAT_READER_CLOSE_BODY(xx_nintendo_xci, xx_nintendo_xci_free, format)

static const uint8_t anchor_bytes[] = {0x48, 0x45, 0x41, 0x44};
static const xx_format_search_anchor anchors[] = {{anchor_bytes, sizeof(anchor_bytes), 0x100U},
                                                   {anchor_bytes, sizeof(anchor_bytes), 0x1100U}};
static const xx_format_search_desc k_desc = {k_types, 1U, anchors, 2U, xx_nintendo_xci_search_open, xx_nintendo_xci_search_close, false};

static xx_format_search_state *xx_nintendo_xci_create_format_search(xx_format_extractor *self, xx_io_device *device, const xx_list_s *options, xx_pd_struct *pd)
XX_FORMAT_SEARCH_CREATE_BODY(k_desc)
xx_format_extractor xx_nintendo_xci_extractor = XX_FORMAT_SEARCH_CALLBACKS(xx_nintendo_xci_create_format_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(nintendo_xci, k_desc)
/* END GENERATED ABSTRACT EXTRACTOR */
