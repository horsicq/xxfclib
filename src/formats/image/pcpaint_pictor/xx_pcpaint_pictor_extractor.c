/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * PC Paint / Pictor image: format extractor registration.
 */
#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/image/pcpaint_pictor/xx_pcpaint_pictor.h"
static const xx_file_type_t types[] = {XX_FILE_TYPE_PCPAINT_PICTOR};
static Abstractformat *open_reader(xx_io_device *d)
XX_FORMAT_READER_OPEN_BODY(xx_pcpaint_pictor, r, xx_pcpaint_pictor_create, d)
static void close_reader(Abstractformat *f)
XX_FORMAT_READER_CLOSE_BODY(xx_pcpaint_pictor, xx_pcpaint_pictor_free, f)
/* No magic: only a format that starts at offset 0 is reported. */
static const xx_format_search_desc desc = {types, 1U, NULL, 0U, open_reader, close_reader, true};
static xx_format_search_state *create_search(xx_format_extractor *x, xx_io_device *d, const xx_list_s *o, xx_pd_struct *pd)
XX_FORMAT_SEARCH_CREATE_BODY_PARAMS(desc, x, d, o, pd)
xx_format_extractor xx_pcpaint_pictor_extractor = XX_FORMAT_SEARCH_CALLBACKS(create_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(pcpaint_pictor, desc)
/* END GENERATED ABSTRACT EXTRACTOR */
