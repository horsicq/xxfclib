/* Copyright (c) 2026 hors<horsicq@gmail.com> */

/* SPDX-License-Identifier: MIT
 * Wire specification: https://tecplot.azureedge.net/products/360/2024r1m1/360-data-format.html */
#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/science/tecplot_plt/xx_tecplot_plt.h"
static const xx_file_type_t types[] = {XX_FILE_TYPE_TECPLOT_PLT};
static Abstractformat *open_reader(xx_io_device *d)
XX_FORMAT_READER_OPEN_BODY(xx_tecplot_plt, r, xx_tecplot_plt_create, d)
static void close_reader(Abstractformat *f)
XX_FORMAT_READER_CLOSE_BODY(xx_tecplot_plt, xx_tecplot_plt_free, f)
static const uint8_t bytes_0[] = {35, 33, 84, 68, 86, 49, 49, 50};
static const xx_format_search_anchor anchors[] = {{bytes_0, sizeof(bytes_0), 0}};
static const xx_format_search_desc desc = {types, 1U, anchors, sizeof(anchors) / sizeof(anchors[0]), open_reader, close_reader, false};
static xx_format_search_state *create_search(xx_format_extractor *x, xx_io_device *d, const xx_list_s *o, xx_pd_struct *pd)
XX_FORMAT_SEARCH_CREATE_BODY_PARAMS(desc, x, d, o, pd)
xx_format_extractor xx_tecplot_plt_extractor = XX_FORMAT_SEARCH_CALLBACKS(create_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(tecplot_plt, desc)
/* END GENERATED ABSTRACT EXTRACTOR */
