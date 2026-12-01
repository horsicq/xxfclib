/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT */
#include "../../xx_archive_reader_templates.h"
#include "xxfclib/formats/filesystem/f2fs/xx_f2fs.h"
#include "xxfclib/memory/xx_memory.h"
void xx_f2fs_init(xx_f2fs *r, xx_io_device *d, int64_t base)
{
    xx_volume_init(r, d, base, XX_FILE_TYPE_F2FS, "img");
}
xx_f2fs *xx_f2fs_create(xx_io_device *d, int64_t base)
XX_ARCHIVE_CREATE_BODY(xx_f2fs, r, xx_f2fs_init, d, base)
void xx_f2fs_destroy(xx_f2fs *r)
{
    xx_volume_destroy(r);
}
void xx_f2fs_free(xx_f2fs *r)
{
    if (r) {
        xx_f2fs_destroy(r);
        xx_mem_free(r);
    }
}
