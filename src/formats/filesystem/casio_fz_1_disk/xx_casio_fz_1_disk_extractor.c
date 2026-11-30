/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

/* Search candidates are validated by both the reader and the detector.
 * Formats without a fixed signature are considered at offset zero only.
 * See ../xx_format_extractor_engine.h.
 */
#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/filesystem/casio_fz_1_disk/xx_casio_fz_1_disk.h"

static const xx_file_type_t k_types[] = {XX_FILE_TYPE_CASIO_FZ_1_DISK};

static Abstractformat *xx_casio_fz_1_disk_search_open(xx_io_device *window)
XX_FORMAT_READER_OPEN_BODY(xx_casio_fz_1_disk, reader, xx_casio_fz_1_disk_create, window)
static void xx_casio_fz_1_disk_search_close(Abstractformat *format)
XX_FORMAT_READER_CLOSE_BODY(xx_casio_fz_1_disk, xx_casio_fz_1_disk_free, format)
static const xx_format_search_desc k_desc = {k_types, sizeof(k_types) / sizeof(k_types[0]), NULL, 0U, xx_casio_fz_1_disk_search_open, xx_casio_fz_1_disk_search_close,
                                             false};
static xx_format_search_state *xx_casio_fz_1_disk_search_create(xx_format_extractor *self, xx_io_device *device, const xx_list_s *options, xx_pd_struct *pd)
XX_FORMAT_SEARCH_CREATE_BODY(k_desc)
xx_format_extractor xx_casio_fz_1_disk_extractor = XX_FORMAT_SEARCH_CALLBACKS(xx_casio_fz_1_disk_search_create);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(casio_fz_1_disk, k_desc)
/* END GENERATED ABSTRACT EXTRACTOR */
