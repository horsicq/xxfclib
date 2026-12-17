/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */
#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/game/sony_ps4_pkg/xx_sony_ps4_pkg.h"

static const xx_file_type_t k_types[] = {XX_FILE_TYPE_SONY_PS4_PKG, XX_FILE_TYPE_SONY_PS5_PKG};
static const uint8_t k_cnt[] = {0x7fU, 'C', 'N', 'T'};
static const uint8_t k_fih[] = {0x7fU, 'F', 'I', 'H'};
static const xx_format_search_anchor k_anchors[] = {{k_cnt, sizeof(k_cnt), 0U}, {k_fih, sizeof(k_fih), 0U}};

static Abstractformat *xx_sony_ps4_pkg_search_open(xx_io_device *window)
XX_FORMAT_READER_OPEN_BODY(xx_sony_ps4_pkg, reader, xx_sony_ps4_pkg_create, window)

static void xx_sony_ps4_pkg_search_close(Abstractformat *format)
XX_FORMAT_READER_CLOSE_BODY(xx_sony_ps4_pkg, xx_sony_ps4_pkg_free, format)

static const xx_format_search_desc k_desc = {
    k_types, sizeof(k_types) / sizeof(k_types[0]), k_anchors, sizeof(k_anchors) / sizeof(k_anchors[0]),
    xx_sony_ps4_pkg_search_open, xx_sony_ps4_pkg_search_close, true
};

static xx_format_search_state *xx_sony_ps4_pkg_create_format_search(xx_format_extractor *self, xx_io_device *device, const xx_list_s *options, xx_pd_struct *pd)
XX_FORMAT_SEARCH_CREATE_BODY(k_desc)

xx_format_extractor xx_sony_ps4_pkg_extractor = XX_FORMAT_SEARCH_CALLBACKS(xx_sony_ps4_pkg_create_format_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(sony_ps4_pkg, k_desc)
/* END GENERATED ABSTRACT EXTRACTOR */
