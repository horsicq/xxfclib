/* Copyright (c) 2026 hors<horsicq@gmail.com> */

/* SPDX-License-Identifier: MIT
 * Independently implemented from https://github.com/biopython/biopython/blob/master/Bio/Align/bigbed.py */
#include "../../xx_archive_reader_templates.h"
#include "xxfclib/formats/science/ucsc_bigbed/xx_ucsc_bigbed.h"
#include "../../common/xx_phylogenetic_text.h"
#define BBI_BIGBED 1
#include "../../common/xx_ucsc_bbi.h"

void xx_ucsc_bigbed_init(xx_ucsc_bigbed *r, xx_io_device *d, int64_t b)
XX_PAYLOAD_INIT_BODY(r, d, b, XX_FILE_TYPE_UCSC_BIGBED, "ucsc_bigbed")
xx_ucsc_bigbed *xx_ucsc_bigbed_create(xx_io_device *d, int64_t b)
XX_ARCHIVE_CREATE_BODY(xx_ucsc_bigbed, r, xx_ucsc_bigbed_init, d, b)
void xx_ucsc_bigbed_destroy(xx_ucsc_bigbed *r)
{
    if (r) xx_format_cleanup_extra_parameters(&r->format);
}
void xx_ucsc_bigbed_free(xx_ucsc_bigbed *r)
{
    if (r) {
        xx_ucsc_bigbed_destroy(r);
        xx_mem_free(r);
    }
}
bool xx_ucsc_bigbed_check_is_valid(Abstractformat *f, xx_pd_struct *pd)
{
    return pm_valid(f, pd);
}
bool xx_ucsc_bigbed_handle_base_info(Abstractformat *f, xx_pd_struct *pd)
{
    return pm_handle(f, pd);
}
