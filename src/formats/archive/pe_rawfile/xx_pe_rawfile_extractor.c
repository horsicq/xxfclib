/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * PE RAWFILE resource container: the format search of the pe_rawfile reader, so that the format is a
 * family of its own (XFU_SUPPORT_FORMAT_PE_RAWFILE) and not only a reader-only
 * row of the complete library.
 * The search descriptor moved here from xx_pe_rawfile.c.
 */
#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/archive/pe_rawfile/xx_pe_rawfile.h"
static const uint8_t mz[] = {'M', 'Z'};
static const xx_format_search_anchor anchors[] = {{mz, sizeof(mz), 0U}};
static const xx_file_type_t types[] = {XX_FILE_TYPE_PE_RAWFILE};
static Abstractformat *open_reader(xx_io_device *d)
XX_FORMAT_READER_OPEN_BODY(xx_pe_rawfile, r, xx_pe_rawfile_create, d)
static void close_reader(Abstractformat *f)
XX_FORMAT_READER_CLOSE_BODY(xx_pe_rawfile, xx_pe_rawfile_free, f)
static const xx_format_search_desc desc = {types, 1U, anchors, 1U, open_reader, close_reader, true};
static xx_format_search_state *create_search(xx_format_extractor *x, xx_io_device *d, const xx_list_s *o, xx_pd_struct *pd)
XX_FORMAT_SEARCH_CREATE_BODY_PARAMS(desc, x, d, o, pd)
xx_format_extractor xx_pe_rawfile_extractor = XX_FORMAT_SEARCH_CALLBACKS(create_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(pe_rawfile, desc)
/* END GENERATED ABSTRACT EXTRACTOR */
