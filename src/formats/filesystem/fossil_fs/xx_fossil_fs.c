/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT */
#include "../../xx_archive_reader_templates.h"
#include "xxfclib/formats/filesystem/fossil_fs/xx_fossil_fs.h"
#include "xxfclib/memory/xx_memory.h"
void xx_fossil_fs_init(xx_fossil_fs *r, xx_io_device *d, int64_t base)
{
    xx_volume_init(r, d, base, XX_FILE_TYPE_FOSSIL_FS, "img");
}
xx_fossil_fs *xx_fossil_fs_create(xx_io_device *d, int64_t base)
XX_ARCHIVE_CREATE_BODY(xx_fossil_fs, r, xx_fossil_fs_init, d, base)
void xx_fossil_fs_destroy(xx_fossil_fs *r)
{
    xx_volume_destroy(r);
}
void xx_fossil_fs_free(xx_fossil_fs *r)
{
    if (r) {
        xx_fossil_fs_destroy(r);
        xx_mem_free(r);
    }
}
