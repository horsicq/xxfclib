/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * Signature search followed by complete bounded container validation.
 */
#include "xxfclib/formats/executable/dotnet_metadata/xx_dotnet_metadata.h"
#include "../../xx_format_extractor_engine.h"
static const xx_file_type_t types[] = {XX_FILE_TYPE_DOTNET_METADATA};
static Abstractformat *open_reader(xx_io_device *d)
XX_FORMAT_READER_OPEN_BODY(xx_dotnet_metadata, r, xx_dotnet_metadata_create, d)
static void close_reader(Abstractformat *f)
XX_FORMAT_READER_CLOSE_BODY(xx_dotnet_metadata, xx_dotnet_metadata_free, f)
static const uint8_t signature_0[] = {66, 83, 74, 66};

static const xx_format_search_anchor anchors[] = {{signature_0, sizeof(signature_0), 0}};
static const xx_format_search_desc desc = {types, 1, anchors, sizeof(anchors) / sizeof(anchors[0]), open_reader, close_reader, false};
static xx_format_search_state *create(xx_format_extractor *e, xx_io_device *d, const xx_list_s *o, xx_pd_struct *p)
{
    (void)e;
    return xx_format_search_create(&desc, d, o, p);
}
xx_format_extractor xx_dotnet_metadata_extractor = XX_FORMAT_SEARCH_CALLBACKS(create);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(dotnet_metadata, desc)
/* END GENERATED ABSTRACT EXTRACTOR */
