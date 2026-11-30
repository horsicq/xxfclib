/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

/* xx_sfx_analogx_emucore_ffs_extractor.c - search raw data for sfx_analogx_emucore_ffs.
 *
 * Scans for:
 *   4D 5A at +0  ("MZ" executable carrier)
 *   46 46 53 21 at +0  ("FFS!" standalone or carved image)
 * Offset 0 is always tried as well.
 * Each candidate must be accepted by the sfx_analogx_emucore_ffs reader, which also measures it,
 * and named by the detector, both on a view that starts at the candidate.
 * See xx_format_extractor_engine.h.
 */

#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/installer/sfx_analogx_emucore_ffs/xx_sfx_analogx_emucore_ffs.h"

static const uint8_t k_anchor0[] = {0x4D, 0x5A};
static const uint8_t k_anchor1[] = {'F', 'F', 'S', '!'};

static const xx_format_search_anchor k_anchors[] = {
    {k_anchor0, sizeof(k_anchor0), 0U},
    {k_anchor1, sizeof(k_anchor1), 0U},
};

static const xx_file_type_t k_types[] = {XX_FILE_TYPE_SFX_ANALOGX_EMUCORE_FFS};

static Abstractformat *xx_sfx_analogx_emucore_ffs_search_open(xx_io_device *window)
XX_FORMAT_READER_OPEN_BODY(xx_sfx_analogx_emucore_ffs, reader, xx_sfx_analogx_emucore_ffs_create, window)

static void xx_sfx_analogx_emucore_ffs_search_close(Abstractformat *format)
XX_FORMAT_READER_CLOSE_BODY(xx_sfx_analogx_emucore_ffs, xx_sfx_analogx_emucore_ffs_free, format)

static const xx_format_search_desc k_desc = {k_types,
                                             sizeof(k_types) / sizeof(k_types[0]),
                                             k_anchors,
                                             sizeof(k_anchors) / sizeof(k_anchors[0]),
                                             xx_sfx_analogx_emucore_ffs_search_open,
                                             xx_sfx_analogx_emucore_ffs_search_close,
                                             false};

static xx_format_search_state *xx_sfx_analogx_emucore_ffs_create_format_search(xx_format_extractor *self, xx_io_device *device, const xx_list_s *options,
                                                                               xx_pd_struct *pd)
XX_FORMAT_SEARCH_CREATE_BODY(k_desc)

xx_format_extractor xx_sfx_analogx_emucore_ffs_extractor = XX_FORMAT_SEARCH_CALLBACKS(xx_sfx_analogx_emucore_ffs_create_format_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(sfx_analogx_emucore_ffs, k_desc)
/* END GENERATED ABSTRACT EXTRACTOR */
