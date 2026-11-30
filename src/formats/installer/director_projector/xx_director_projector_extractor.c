/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * Same stored-member search engine as Lyme. All detection entry points
 * validate: the generic single-type file_type helper is unconditional.
 */
#include "../../xx_format_extractor_engine.h"
#include "xxfclib/formats/installer/director_projector/xx_director_projector.h"
static Abstractformat *open_reader(xx_io_device *d)
{
    return xx_director_projector_create(d, 0);
}
static const xx_file_type_t types[] = {XX_FILE_TYPE_DIRECTOR_PROJECTOR};
static const xx_format_search_desc desc = {types, 1, NULL, 0, open_reader, xx_director_projector_free, true};
static xx_format_search_state *create_search(xx_format_extractor *x, xx_io_device *d, const xx_list_s *o, xx_pd_struct *pd)
{
    (void)x;
    return xx_format_search_create(&desc, d, o, pd);
}
xx_format_extractor xx_director_projector_extractor = XX_FORMAT_SEARCH_CALLBACKS(create_search);

xx_file_type_t xx_director_projector_file_type(xx_io_device *d, int64_t base, bool mapped)
{
    return mapped ? XX_FILE_TYPE_UNKNOWN : xx_director_projector_detect(d, base);
}
bool xx_director_projector_fast_detect(xx_io_device *d, int64_t base, bool mapped)
{
    return xx_director_projector_file_type(d, base, mapped) == XX_FILE_TYPE_DIRECTOR_PROJECTOR;
}
int64_t xx_director_projector_size(xx_io_device *d, int64_t base, bool mapped)
{
    return mapped ? -1 : xx_format_search_size(&desc, d, base, false);
}
static char *get_version(xx_io_device *d, int64_t base, bool mapped)
{
    return mapped ? NULL : xx_format_search_get_version(&desc, d, base, false);
}
static xx_format_search_state *abstract_search(Abstractextractor *x, xx_io_device *d, const xx_list_s *o, xx_pd_struct *pd)
{
    (void)x;
    return xx_format_search_create(&desc, d, o, pd);
}
static size_t anchors(const xx_format_anchor **p)
{
    if (p) *p = NULL;
    return 0;
}
static bool probe(xx_io_device *d, int64_t base, bool mapped, xx_pd_struct *pd, xx_file_type_t *type, int64_t *size)
{
    return !mapped && xx_format_search_probe_at(&desc, d, base, false, pd, type, size);
}
static int signature(xx_io_device *d, int64_t base, bool mapped)
{
    return xx_director_projector_fast_detect(d, base, mapped) ? xx_format_search_signature(&desc, d, base, false) : 0;
}
static Abstractextractor extractor = {
    .file_type = xx_director_projector_file_type,
    .fast_detect = xx_director_projector_fast_detect,
    .size = xx_director_projector_size,
    .get_version = get_version,
    .create_format_search = abstract_search,
    .get_current_format_info = xx_abstract_search_current,
    .format_search_find_next = xx_abstract_search_next,
    .free_format_search = xx_abstract_search_free,
    .create_reader = open_reader,
    .free_reader = xx_director_projector_free,
    .signature = signature,
    .anchors = anchors,
    .probe = probe,
};
static Abstractdetector detector = {.fast_detect = xx_director_projector_fast_detect, .file_type = xx_director_projector_file_type};
Abstractextractor *xx_director_projector_get_abstract_extractor(void)
{
    return &extractor;
}
Abstractdetector *xx_director_projector_get_abstract_detector(void)
{
    return &detector;
}
