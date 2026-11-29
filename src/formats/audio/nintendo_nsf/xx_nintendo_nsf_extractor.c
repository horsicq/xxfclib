/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * Independent bounded primary-layout reader. Payloads are never executed.
 */
#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/audio/nintendo_nsf/xx_nintendo_nsf.h"
static const xx_file_type_t types[] = {XX_FILE_TYPE_NINTENDO_NSF};
static Abstractformat *open_reader(xx_io_device *d)
{
    xx_nintendo_nsf *r = xx_nintendo_nsf_create(d, 0);
    return r ? &r->format : NULL;
}
static void close_reader(Abstractformat *f)
{
    xx_nintendo_nsf_free((xx_nintendo_nsf *)f);
}
static const uint8_t bytes_0[] = {0x4e, 0x45, 0x53, 0x4d, 0x1a};
static const xx_format_search_anchor anchors[] = {{bytes_0, sizeof(bytes_0), 0}};
static const xx_format_search_desc desc = {types, 1U, anchors, sizeof(anchors) / sizeof(anchors[0]), open_reader, close_reader, false};
static xx_format_search_state *create_search(xx_format_extractor *x, xx_io_device *d, const xx_list_s *o, xx_pd_struct *pd)
{
    (void)x;
    return xx_format_search_create(&desc, d, o, pd);
}
xx_format_extractor xx_nintendo_nsf_extractor = XX_FORMAT_SEARCH_CALLBACKS(create_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(nintendo_nsf, desc)
/* END GENERATED ABSTRACT EXTRACTOR */
