/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

/* xx_iso9660_extractor.c - search raw data for ISO9660.
 *
 * Scans for:
 *   01 43 44 30 30 31 at +32768  (".CD001")
 * (hand-written: the detector establishes this signature outside its
 * 64-byte prefilter window)
 * Offset 0 is always tried as well.
 * Each candidate must be accepted by the iso9660 reader, which also measures it,
 * and named by the detector, both on a view that starts at the candidate.
 * See xx_format_extractor_engine.h.
 */

#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/filesystem/iso9660/xx_iso9660.h"

static const uint8_t k_anchor0[] = {0x01, 0x43, 0x44, 0x30, 0x30, 0x31};

static const xx_format_search_anchor k_anchors[] = {
    {k_anchor0, sizeof(k_anchor0), 32768U},
};

static const xx_file_type_t k_types[] = {XX_FILE_TYPE_ISO9660};

static Abstractformat *xx_iso9660_search_open(xx_io_device *window)
{
    xx_iso9660 *reader = xx_iso9660_create(window, 0);
    return reader ? &reader->format : NULL;
}

static void xx_iso9660_search_close(Abstractformat *format)
{
    /* The format is the first member, so this is the reader itself. */
    xx_iso9660_free((xx_iso9660 *)format);
}

static const xx_format_search_desc k_desc = {
    k_types, sizeof(k_types) / sizeof(k_types[0]), k_anchors, sizeof(k_anchors) / sizeof(k_anchors[0]), xx_iso9660_search_open, xx_iso9660_search_close, false};

static xx_format_search_state *xx_iso9660_create_format_search(xx_format_extractor *self, xx_io_device *device, const xx_list_s *options, xx_pd_struct *pd)
{
    (void)self;
    return xx_format_search_create(&k_desc, device, options, pd);
}

xx_format_extractor xx_iso9660_extractor = XX_FORMAT_SEARCH_CALLBACKS(xx_iso9660_create_format_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(iso9660, k_desc)
/* END GENERATED ABSTRACT EXTRACTOR */
