#include "../../xx_archive_reader_templates.h"
/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT */
#include "xxfclib/formats/filesystem/ods2_fs/xx_ods2_fs.h"
#include "xxfclib/memory/xx_memory.h"
void xx_ods2_fs_init(xx_ods2_fs *r, xx_io_device *d, int64_t base)
{
    xx_volume_init(r, d, base, XX_FILE_TYPE_ODS2_FS, "img");
}
xx_ods2_fs *xx_ods2_fs_create(xx_io_device *d, int64_t base)
XX_ARCHIVE_CREATE_BODY(xx_ods2_fs, r, xx_ods2_fs_init, d, base)
void xx_ods2_fs_destroy(xx_ods2_fs *r)
{
    xx_volume_destroy(r);
}
void xx_ods2_fs_free(xx_ods2_fs *r)
{
    if (r) {
        xx_ods2_fs_destroy(r);
        xx_mem_free(r);
    }
}
