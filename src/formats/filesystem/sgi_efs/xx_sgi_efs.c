/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT */
#include "../../xx_archive_reader_templates.h"
#include "xxfclib/formats/filesystem/sgi_efs/xx_sgi_efs.h"
#include "xxfclib/memory/xx_memory.h"
void xx_sgi_efs_init(xx_sgi_efs *r, xx_io_device *d, int64_t base)
{
    xx_volume_init(r, d, base, XX_FILE_TYPE_SGI_EFS, "img");
}
xx_sgi_efs *xx_sgi_efs_create(xx_io_device *d, int64_t base)
XX_ARCHIVE_CREATE_BODY(xx_sgi_efs, r, xx_sgi_efs_init, d, base)
void xx_sgi_efs_destroy(xx_sgi_efs *r)
{
    xx_volume_destroy(r);
}
void xx_sgi_efs_free(xx_sgi_efs *r)
{
    if (r) {
        xx_sgi_efs_destroy(r);
        xx_mem_free(r);
    }
}
