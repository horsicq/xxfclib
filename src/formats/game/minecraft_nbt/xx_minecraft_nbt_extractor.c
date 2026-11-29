/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * Bounded primary-layout reader. Payloads are never executed.
 */
#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/game/minecraft_nbt/xx_minecraft_nbt.h"
static const xx_file_type_t types[] = {XX_FILE_TYPE_MINECRAFT_NBT};
static Abstractformat *open_reader(xx_io_device *d)
{
    xx_minecraft_nbt *r = xx_minecraft_nbt_create(d, 0);
    return r ? &r->format : NULL;
}
static void close_reader(Abstractformat *f)
{
    xx_minecraft_nbt_free((xx_minecraft_nbt *)f);
}
static const xx_format_search_desc desc = {types, 1U, NULL, 0U, open_reader, close_reader, false};
static xx_format_search_state *create_search(xx_format_extractor *x, xx_io_device *d, const xx_list_s *o, xx_pd_struct *pd)
{
    (void)x;
    return xx_format_search_create(&desc, d, o, pd);
}
xx_format_extractor xx_minecraft_nbt_extractor = XX_FORMAT_SEARCH_CALLBACKS(create_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(minecraft_nbt, desc)
/* END GENERATED ABSTRACT EXTRACTOR */
