/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT */
#include "../../xx_archive_reader_templates.h"
#include "xxfclib/formats/filesystem/sysv_fs/xx_sysv_fs.h"
#include "xxfclib/memory/xx_memory.h"
void xx_sysv_fs_init(xx_sysv_fs *r, xx_io_device *d, int64_t base)
{
    xx_volume_init(r, d, base, XX_FILE_TYPE_SYSV_FS, "img");
}
xx_sysv_fs *xx_sysv_fs_create(xx_io_device *d, int64_t base)
XX_ARCHIVE_CREATE_BODY(xx_sysv_fs, r, xx_sysv_fs_init, d, base)
void xx_sysv_fs_destroy(xx_sysv_fs *r)
{
    xx_volume_destroy(r);
}
void xx_sysv_fs_free(xx_sysv_fs *r)
{
    if (r) {
        xx_sysv_fs_destroy(r);
        xx_mem_free(r);
    }
}
