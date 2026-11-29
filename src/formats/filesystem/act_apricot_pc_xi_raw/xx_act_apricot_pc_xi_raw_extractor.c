/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

/* Search candidates are validated by both the reader and the detector.
 * Formats without a fixed signature are considered at offset zero only.
 * See ../xx_format_extractor_engine.h.
 */
#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/filesystem/act_apricot_pc_xi_raw/xx_act_apricot_pc_xi_raw.h"

static const xx_file_type_t k_types[] = {XX_FILE_TYPE_ACT_APRICOT_PC_XI_RAW};

static Abstractformat *xx_act_apricot_pc_xi_raw_search_open(xx_io_device *window)
{
    xx_act_apricot_pc_xi_raw *reader = xx_act_apricot_pc_xi_raw_create(window, 0);
    return reader ? &reader->format : NULL;
}
static void xx_act_apricot_pc_xi_raw_search_close(Abstractformat *format)
{
    xx_act_apricot_pc_xi_raw_free((xx_act_apricot_pc_xi_raw *)format);
}
static const xx_format_search_desc k_desc = {
    k_types, sizeof(k_types) / sizeof(k_types[0]), NULL, 0U, xx_act_apricot_pc_xi_raw_search_open, xx_act_apricot_pc_xi_raw_search_close, false};
static xx_format_search_state *xx_act_apricot_pc_xi_raw_search_create(xx_format_extractor *self, xx_io_device *device, const xx_list_s *options, xx_pd_struct *pd)
{
    (void)self;
    return xx_format_search_create(&k_desc, device, options, pd);
}
xx_format_extractor xx_act_apricot_pc_xi_raw_extractor = XX_FORMAT_SEARCH_CALLBACKS(xx_act_apricot_pc_xi_raw_search_create);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(act_apricot_pc_xi_raw, k_desc)
/* END GENERATED ABSTRACT EXTRACTOR */
