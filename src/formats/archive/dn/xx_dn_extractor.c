/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */
#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/archive/dn/xx_dn.h"

#ifdef DN
#define DN_EXTRACTOR_TYPE XX_FILE_TYPE_DN
#else
#define DN_EXTRACTOR_TYPE XX_FILE_TYPE_UNKNOWN
#endif

static const uint8_t dn_magic[] = {0x84, 0x8d, 0x01, 0x02};
static const xx_format_search_anchor dn_anchors[] = {{dn_magic, sizeof(dn_magic), 0U}};
static const xx_file_type_t dn_types[] = {DN_EXTRACTOR_TYPE};
static Abstractformat *dn_open(xx_io_device *window)
{
    xx_dn *archive = xx_dn_create(window, 0);
    return archive ? &archive->format : NULL;
}
static void dn_close(Abstractformat *format)
{
    xx_dn_free((xx_dn *)format);
}
static const xx_format_search_desc dn_desc = {dn_types, 1U, dn_anchors, 1U, dn_open, dn_close, false};
static xx_format_search_state *dn_create_search(xx_format_extractor *self, xx_io_device *device, const xx_list_s *options, xx_pd_struct *pd)
{
    (void)self;
    return xx_format_search_create(&dn_desc, device, options, pd);
}
xx_format_extractor xx_dn_extractor = XX_FORMAT_SEARCH_CALLBACKS(dn_create_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(dn, dn_desc)
/* END GENERATED ABSTRACT EXTRACTOR */
