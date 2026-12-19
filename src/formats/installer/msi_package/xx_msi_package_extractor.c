/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * Windows Installer package: the format search of the msi_package reader.
 * A package is a compound file, so the content detector names it CFBF; the
 * reader itself decides (it validates only a database whose File table is
 * bound to its cabinets) and its type is trusted after that validation.
 */
#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/installer/msi_package/xx_msi_package.h"
static const xx_file_type_t types[] = {XX_FILE_TYPE_MSI_PACKAGE};
static const uint8_t a0[] = {0xd0, 0xcf, 0x11, 0xe0, 0xa1, 0xb1, 0x1a, 0xe1};
static const xx_format_search_anchor signature[] = {{a0, sizeof(a0), 0}};
static Abstractformat *open_reader(xx_io_device *d)
XX_FORMAT_READER_OPEN_BODY(xx_msi_package, r, xx_msi_package_create, d)
static void close_reader(Abstractformat *f)
XX_FORMAT_READER_CLOSE_BODY(xx_msi_package, xx_msi_package_free, f)
static const xx_format_search_desc desc = {types, 1U, signature, sizeof(signature) / sizeof(signature[0]), open_reader, close_reader, true};
static xx_format_search_state *create_search(xx_format_extractor *self, xx_io_device *d, const xx_list_s *o, xx_pd_struct *pd)
XX_FORMAT_SEARCH_CREATE_BODY_PARAMS(desc, self, d, o, pd)
xx_format_extractor xx_msi_package_extractor = XX_FORMAT_SEARCH_CALLBACKS(create_search);

/* BEGIN GENERATED ABSTRACT EXTRACTOR */
#include "../../xx_format_abstract_extractor_adapter.h"
XX_FORMAT_DEFINE_ABSTRACT_EXTRACTOR(msi_package, desc)
/* END GENERATED ABSTRACT EXTRACTOR */
