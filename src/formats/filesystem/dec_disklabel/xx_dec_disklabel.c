/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT */
#include "../../xx_archive_reader_templates.h"
#include "xxfclib/formats/filesystem/dec_disklabel/xx_dec_disklabel.h"
#include "xxfclib/memory/xx_memory.h"
void xx_dec_disklabel_init(xx_dec_disklabel *r, xx_io_device *d, int64_t base)
{
    xx_volume_init(r, d, base, XX_FILE_TYPE_DEC_DISKLABEL, "img");
}
xx_dec_disklabel *xx_dec_disklabel_create(xx_io_device *d, int64_t base)
XX_ARCHIVE_CREATE_BODY(xx_dec_disklabel, r, xx_dec_disklabel_init, d, base)
void xx_dec_disklabel_destroy(xx_dec_disklabel *r)
{
    xx_volume_destroy(r);
}
void xx_dec_disklabel_free(xx_dec_disklabel *r)
{
    if (r) {
        xx_dec_disklabel_destroy(r);
        xx_mem_free(r);
    }
}
