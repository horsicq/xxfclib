/* Copyright (c) 2026 hors <horsicq@gmail.com>
 * SPDX-License-Identifier: MIT */
#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/installer/alchemy_mindworks/xx_alchemy_mindworks.h"
static const xx_file_type_t types[] = {XX_ALCHEMY_MINDWORKS_FILE_TYPE};
static Abstractformat *open_reader(xx_io_device *d)
{
    return (Abstractformat *)xx_alchemy_mindworks_create(d, 0);
}
static void close_reader(Abstractformat *f)
XX_FORMAT_READER_CLOSE_BODY(xx_alchemy_mindworks, xx_alchemy_mindworks_free, f)
static const xx_format_search_desc desc = {types, 1U, NULL, 0U, open_reader, close_reader, true};
static xx_format_search_state *create_search(xx_format_extractor *x, xx_io_device *d, const xx_list_s *o, xx_pd_struct *pd)
XX_FORMAT_SEARCH_CREATE_BODY_PARAMS(desc, x, d, o, pd)
xx_format_extractor xx_alchemy_mindworks_extractor = XX_FORMAT_SEARCH_CALLBACKS(create_search);
/* Keep structural measurement separate from bounded PE/resource detection. */
static bool am_fast_probe(const xx_format_search_desc *desc_, xx_io_device *d, int64_t base, bool mapped)
{
    (void)desc_;
    (void)mapped;
    return xx_alchemy_mindworks_has_candidate_device(d, base);
}
static int am_signature_probe(const xx_format_search_desc *desc_, xx_io_device *d, int64_t base, bool mapped)
{
    return am_fast_probe(desc_, d, base, mapped) ? 1 : 0;
}
#define xx_format_search_fast_detect am_fast_probe
#define xx_format_search_signature am_signature_probe
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(alchemy_mindworks, desc)
#undef xx_format_search_signature
#undef xx_format_search_fast_detect
