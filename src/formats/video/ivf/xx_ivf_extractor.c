/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */
#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/video/ivf/xx_ivf.h"

static const xx_file_type_t types[] = {XX_FILE_TYPE_IVF};
static const uint8_t signature[] = {'D', 'K', 'I', 'F', 0, 0, 32, 0};
static const xx_format_search_anchor anchors[] = {{signature, sizeof(signature), 0}};

static Abstractformat *open_reader(xx_io_device *device)
XX_FORMAT_READER_OPEN_BODY(xx_ivf, reader, xx_ivf_create, device)

static void close_reader(Abstractformat *format)
XX_FORMAT_READER_CLOSE_BODY(xx_ivf, xx_ivf_free, format)

static const xx_format_search_desc desc = {types, 1U, anchors, 1U, open_reader, close_reader, false};

static xx_format_search_state *create_search(xx_format_extractor *self, xx_io_device *device, const xx_list_s *options, xx_pd_struct *pd)
{
    (void)self;
    return xx_format_search_create(&desc, device, options, pd);
}

xx_format_extractor xx_ivf_extractor = XX_FORMAT_SEARCH_CALLBACKS(create_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(ivf, desc)
/* END GENERATED ABSTRACT EXTRACTOR */
