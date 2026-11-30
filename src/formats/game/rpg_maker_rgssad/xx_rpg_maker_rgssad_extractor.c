/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * Rpg Maker Rgssad: the format search of the rpg_maker_rgssad reader, so that the format is a
 * family of its own (XFU_SUPPORT_FORMAT_RPG_MAKER_RGSSAD) and not only a row of the
 * complete library.
 */
#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/game/rpg_maker_rgssad/xx_rpg_maker_rgssad.h"
static const xx_file_type_t types[] = {XX_FILE_TYPE_RPG_MAKER_RGSSAD};
static Abstractformat *open_reader(xx_io_device *d)
{
    Abstractformat *format = (Abstractformat *)xx_rpg_maker_rgssad_create(d, 0);
    if (format && format->file_type == XX_FILE_TYPE_UNKNOWN) format->file_type = XX_FILE_TYPE_RPG_MAKER_RGSSAD;
    return format;
}
static void close_reader(Abstractformat *f)
XX_FORMAT_READER_CLOSE_BODY(xx_rpg_maker_rgssad, xx_rpg_maker_rgssad_free, f)
static const xx_format_search_desc desc = {types, 1U, NULL, 0U, open_reader, close_reader, true};
static xx_format_search_state *create_search(xx_format_extractor *x, xx_io_device *d, const xx_list_s *o, xx_pd_struct *pd)
XX_FORMAT_SEARCH_CREATE_BODY_PARAMS(desc, x, d, o, pd)
xx_format_extractor xx_rpg_maker_rgssad_extractor = XX_FORMAT_SEARCH_CALLBACKS(create_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(rpg_maker_rgssad, desc)
/* END GENERATED ABSTRACT EXTRACTOR */
