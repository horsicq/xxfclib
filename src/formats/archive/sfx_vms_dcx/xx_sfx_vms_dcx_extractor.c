/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */
#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/archive/sfx_vms_dcx/xx_sfx_vms_dcx.h"
static const xx_file_type_t types[] = {XX_FILE_TYPE_SFX_VMS_DCX};
static const uint8_t image[] = {0xb0, 0x00, 0x30, 0x00};
static const xx_format_search_anchor anchors[] = {{image, sizeof(image), 0}};
static Abstractformat *open_reader(xx_io_device *d)
XX_FORMAT_READER_OPEN_BODY(xx_sfx_vms_dcx, r, xx_sfx_vms_dcx_create, d)
static void close_reader(Abstractformat *f)
XX_FORMAT_READER_CLOSE_BODY(xx_sfx_vms_dcx, xx_sfx_vms_dcx_free, f)
static const xx_format_search_desc desc = {types, 1U, anchors, 1U, open_reader, close_reader, false};
static xx_format_search_state *create_search(xx_format_extractor *self, xx_io_device *d, const xx_list_s *o, xx_pd_struct *pd)
XX_FORMAT_SEARCH_CREATE_BODY_PARAMS(desc, self, d, o, pd)
xx_format_extractor xx_sfx_vms_dcx_extractor = XX_FORMAT_SEARCH_CALLBACKS(create_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(sfx_vms_dcx, desc)
/* END GENERATED ABSTRACT EXTRACTOR */
