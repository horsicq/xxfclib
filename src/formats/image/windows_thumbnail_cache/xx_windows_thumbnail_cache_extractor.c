/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * Windows Thumbnail Cache: the format search of the windows_thumbnail_cache reader, so that the format is a
 * family of its own (XFU_SUPPORT_FORMAT_WINDOWS_THUMBNAIL_CACHE) and not only a row of the
 * complete library.
 */
#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/image/windows_thumbnail_cache/xx_windows_thumbnail_cache.h"
static const xx_file_type_t types[] = {XX_FILE_TYPE_WINDOWS_THUMBNAIL_CACHE};
static Abstractformat *open_reader(xx_io_device *d)
{
    Abstractformat *format = (Abstractformat *)xx_windows_thumbnail_cache_create(d, 0);
    if (format && format->file_type == XX_FILE_TYPE_UNKNOWN) format->file_type = XX_FILE_TYPE_WINDOWS_THUMBNAIL_CACHE;
    return format;
}
static void close_reader(Abstractformat *f)
XX_FORMAT_READER_CLOSE_BODY(xx_windows_thumbnail_cache, xx_windows_thumbnail_cache_free, f)
static const xx_format_search_desc desc = {types, 1U, NULL, 0U, open_reader, close_reader, true};
static xx_format_search_state *create_search(xx_format_extractor *x, xx_io_device *d, const xx_list_s *o, xx_pd_struct *pd)
XX_FORMAT_SEARCH_CREATE_BODY_PARAMS(desc, x, d, o, pd)
xx_format_extractor xx_windows_thumbnail_cache_extractor = XX_FORMAT_SEARCH_CALLBACKS(create_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(windows_thumbnail_cache, desc)
/* END GENERATED ABSTRACT EXTRACTOR */
