/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

/* xx_macho_extractor.c - search raw data for MACH-O32.
 *
 * Scans for:
 *   CE FA ED FE at +0  ("....")
 *   CF FA ED FE at +0  ("....")
 *   FE ED FA CE at +0  ("....")
 *   FE ED FA CF at +0  ("....")
 * Offset 0 is always tried as well.
 * Each candidate must be accepted by the macho reader, which also measures it,
 * and named by the detector, both on a view that starts at the candidate.
 * See xx_format_extractor_engine.h.
 */

#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/executable/macho/xx_macho.h"

static const uint8_t k_anchor0[] = {0xCE, 0xFA, 0xED, 0xFE};
static const uint8_t k_anchor1[] = {0xCF, 0xFA, 0xED, 0xFE};
static const uint8_t k_anchor2[] = {0xFE, 0xED, 0xFA, 0xCE};
static const uint8_t k_anchor3[] = {0xFE, 0xED, 0xFA, 0xCF};

static const xx_format_search_anchor k_anchors[] = {
    {k_anchor0, sizeof(k_anchor0), 0U},
    {k_anchor1, sizeof(k_anchor1), 0U},
    {k_anchor2, sizeof(k_anchor2), 0U},
    {k_anchor3, sizeof(k_anchor3), 0U},
};

static const xx_file_type_t k_types[] = {XX_FILE_TYPE_MACHO32, XX_FILE_TYPE_MACHO64};

static Abstractformat *xx_macho_search_open(xx_io_device *window)
XX_FORMAT_READER_OPEN_BODY(xx_macho, reader, xx_macho_create, window)

static void xx_macho_search_close(Abstractformat *format)
XX_FORMAT_READER_CLOSE_BODY(xx_macho, xx_macho_free, format)

static const xx_format_search_desc k_desc = {
    k_types, sizeof(k_types) / sizeof(k_types[0]), k_anchors, sizeof(k_anchors) / sizeof(k_anchors[0]), xx_macho_search_open, xx_macho_search_close, false};

static xx_format_search_state *xx_macho_create_format_search(xx_format_extractor *self, xx_io_device *device, const xx_list_s *options, xx_pd_struct *pd)
XX_FORMAT_SEARCH_CREATE_BODY(k_desc)

xx_format_extractor xx_macho_extractor = XX_FORMAT_SEARCH_CALLBACKS(xx_macho_create_format_search);


/* Hand-written abstract adapter: xx_macho.c keeps its own file_type and
 * fast_detect (legacy acceptance of every valid header layout), so only the
 * remaining entry points are defined here (the generated block would define
 * those two a second time). */
int64_t xx_macho_size(xx_io_device *device, int64_t base_address, bool is_mapped)
{
    return xx_format_search_size(&k_desc, device, base_address, is_mapped);
}
static char *xx_macho_abstract_get_version(xx_io_device *device, int64_t base_address, bool is_mapped)
{
    return xx_format_search_get_version(&k_desc, device, base_address, is_mapped);
}
static xx_format_search_state *xx_macho_abstract_create_format_search(Abstractextractor *self, xx_io_device *device, const xx_list_s *options, xx_pd_struct *pd)
{
    (void)self;
    return xx_format_search_create(&k_desc, device, options, pd);
}
static Abstractformat *xx_macho_abstract_create_reader(xx_io_device *device)
{
    return k_desc.open ? k_desc.open(device) : NULL;
}
static void xx_macho_abstract_free_reader(Abstractformat *format)
{
    if (k_desc.close) k_desc.close(format);
}
static size_t xx_macho_abstract_anchors(const xx_format_anchor **anchors)
{
    if (anchors) *anchors = k_desc.anchors;
    return k_desc.anchors ? k_desc.anchor_count : 0;
}
static bool xx_macho_abstract_probe(xx_io_device *device, int64_t base_address, bool is_mapped, xx_pd_struct *pd, xx_file_type_t *type, int64_t *size)
{
    return xx_format_search_probe_at(&k_desc, device, base_address, is_mapped, pd, type, size);
}
static int xx_macho_abstract_signature(xx_io_device *device, int64_t base_address, bool is_mapped)
{
    return xx_format_search_signature(&k_desc, device, base_address, is_mapped);
}
static Abstractextractor xx_macho_abstract_extractor = {
    .file_type = xx_macho_file_type,
    .fast_detect = xx_macho_fast_detect,
    .size = xx_macho_size,
    .get_version = xx_macho_abstract_get_version,
    .create_format_search = xx_macho_abstract_create_format_search,
    .get_current_format_info = xx_abstract_search_current,
    .format_search_find_next = xx_abstract_search_next,
    .free_format_search = xx_abstract_search_free,
    .create_reader = xx_macho_abstract_create_reader,
    .free_reader = xx_macho_abstract_free_reader,
    .signature = xx_macho_abstract_signature,
    .anchors = xx_macho_abstract_anchors,
    .probe = xx_macho_abstract_probe,
};
Abstractextractor *xx_macho_get_abstract_extractor(void)
{
    return &xx_macho_abstract_extractor;
}
static Abstractdetector xx_macho_abstract_detector = {.fast_detect = xx_macho_fast_detect, .file_type = xx_macho_file_type};
Abstractdetector *xx_macho_get_abstract_detector(void)
{
    return &xx_macho_abstract_detector;
}
