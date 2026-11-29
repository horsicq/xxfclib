/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

/* xx_lofi_extractor.c - search raw data for LOFI.
 *
 * Scans for:
 *   6C 7A 6D 61 00 at +0  ("lzma.")
 * Offset 0 is always tried as well.
 * Each candidate must be accepted by the lofi reader, which also measures it,
 * and named by the detector, both on a view that starts at the candidate.
 * See xx_format_extractor_engine.h.
 */

#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/filesystem/lofi/xx_lofi.h"

static const uint8_t k_anchor0[] = {0x6C, 0x7A, 0x6D, 0x61, 0x00};

static const xx_format_search_anchor k_anchors[] = {
    {k_anchor0, sizeof(k_anchor0), 0U},
};

static const xx_file_type_t k_types[] = {XX_FILE_TYPE_LOFI};

static Abstractformat *xx_lofi_search_open(xx_io_device *window)
{
    xx_lofi *reader = xx_lofi_create(window, 0);
    return reader ? &reader->format : NULL;
}

static void xx_lofi_search_close(Abstractformat *format)
{
    /* The format is the first member, so this is the reader itself. */
    xx_lofi_free((xx_lofi *)format);
}

static const xx_format_search_desc k_desc = {
    k_types, sizeof(k_types) / sizeof(k_types[0]), k_anchors, sizeof(k_anchors) / sizeof(k_anchors[0]), xx_lofi_search_open, xx_lofi_search_close, false};

static xx_format_search_state *xx_lofi_create_format_search(xx_format_extractor *self, xx_io_device *device, const xx_list_s *options, xx_pd_struct *pd)
{
    (void)self;
    return xx_format_search_create(&k_desc, device, options, pd);
}

xx_format_extractor xx_lofi_extractor = XX_FORMAT_SEARCH_CALLBACKS(xx_lofi_create_format_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(lofi, k_desc)
/* END GENERATED ABSTRACT EXTRACTOR */
