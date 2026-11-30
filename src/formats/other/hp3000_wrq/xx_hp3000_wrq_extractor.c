/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * Layout reference: https://www.microfocus.com/documentation/amc-archive/infoconnect-16-2/pdfdoc/infoconnect-help/infoconnect-help.pdf
 * Bounded independent carrier/container parser. No payload execution.
 */
#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/other/hp3000_wrq/xx_hp3000_wrq.h"
static const xx_file_type_t types[] = {XX_FILE_TYPE_HP3000_WRQ};
static const uint8_t a0[] = {0x52, 0x45, 0x43, 0x53, 0x49, 0x5a, 0x45, 0x3d};
static const xx_format_search_anchor anchors[] = {{a0, sizeof(a0), 0}};
static Abstractformat *open_reader(xx_io_device *d)
XX_FORMAT_READER_OPEN_BODY(xx_hp3000_wrq, r, xx_hp3000_wrq_create, d)
static void close_reader(Abstractformat *f)
XX_FORMAT_READER_CLOSE_BODY(xx_hp3000_wrq, xx_hp3000_wrq_free, f)
static const xx_format_search_desc desc = {types, 1U, anchors, sizeof(anchors) / sizeof(anchors[0]), open_reader, close_reader, false};
static xx_format_search_state *create_search(xx_format_extractor *self, xx_io_device *d, const xx_list_s *o, xx_pd_struct *pd)
XX_FORMAT_SEARCH_CREATE_BODY_PARAMS(desc, self, d, o, pd)
xx_format_extractor xx_hp3000_wrq_extractor = XX_FORMAT_SEARCH_CALLBACKS(create_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(hp3000_wrq, desc)
/* END GENERATED ABSTRACT EXTRACTOR */
