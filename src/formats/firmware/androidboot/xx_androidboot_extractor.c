/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

/* xx_androidboot_extractor.c - search raw data for Android boot image.
 *
 * Scans for:
 *   41 4E 44 52 4F 49 44 21 at +0  ("ANDROID!")
 * Offset 0 is always tried as well.
 * Each candidate must be accepted by the androidboot reader, which also measures it,
 * and named by the detector, both on a view that starts at the candidate.
 * See xx_format_extractor_engine.h.
 */

#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/firmware/androidboot/xx_androidboot.h"

static const uint8_t k_anchor0[] = {0x41, 0x4E, 0x44, 0x52, 0x4F, 0x49, 0x44, 0x21};

static const xx_format_search_anchor k_anchors[] = {
    {k_anchor0, sizeof(k_anchor0), 0U},
};

static const xx_file_type_t k_types[] = {XX_FILE_TYPE_ANDROIDBOOT};

static Abstractformat *xx_androidboot_search_open(xx_io_device *window)
{
    xx_androidboot *reader = xx_androidboot_create(window, 0);
    return reader ? &reader->format : NULL;
}

static void xx_androidboot_search_close(Abstractformat *format)
{
    /* The format is the first member, so this is the reader itself. */
    xx_androidboot_free((xx_androidboot *)format);
}

static const xx_format_search_desc k_desc = {
    k_types, sizeof(k_types) / sizeof(k_types[0]), k_anchors, sizeof(k_anchors) / sizeof(k_anchors[0]), xx_androidboot_search_open, xx_androidboot_search_close, false};

static xx_format_search_state *xx_androidboot_create_format_search(xx_format_extractor *self, xx_io_device *device, const xx_list_s *options, xx_pd_struct *pd)
{
    (void)self;
    return xx_format_search_create(&k_desc, device, options, pd);
}

xx_format_extractor xx_androidboot_extractor = XX_FORMAT_SEARCH_CALLBACKS(xx_androidboot_create_format_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(androidboot, k_desc)
/* END GENERATED ABSTRACT EXTRACTOR */
