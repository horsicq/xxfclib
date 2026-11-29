/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */
#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/installer/sfx_softpaq4/xx_sfx_softpaq4.h"

static const xx_file_type_t types[] = {XX_FILE_TYPE_SFX_SOFTPAQ4};
static const uint8_t mz[] = {'M', 'Z'};
static const xx_format_search_anchor anchors[] = {{mz, sizeof(mz), 0}};

static Abstractformat *open_reader(xx_io_device *device)
{
    xx_sfx_softpaq4 *reader = xx_sfx_softpaq4_create(device, 0);
    return reader ? &reader->format : NULL;
}

static void close_reader(Abstractformat *format)
{
    xx_sfx_softpaq4_free((xx_sfx_softpaq4 *)format);
}

static const xx_format_search_desc desc = {types, 1U, anchors, 1U, open_reader, close_reader, false};

static xx_format_search_state *create_search(xx_format_extractor *self, xx_io_device *device, const xx_list_s *options, xx_pd_struct *pd)
{
    (void)self;
    return xx_format_search_create(&desc, device, options, pd);
}

xx_format_extractor xx_sfx_softpaq4_extractor = XX_FORMAT_SEARCH_CALLBACKS(create_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(sfx_softpaq4, desc)
/* END GENERATED ABSTRACT EXTRACTOR */
