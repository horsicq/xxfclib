/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT */
#include "../../xx_archive_reader_templates.h"
#include "xxfclib/formats/filesystem/reiserfs/xx_reiserfs.h"
#include "xxfclib/memory/xx_memory.h"
void xx_reiserfs_init(xx_reiserfs *r, xx_io_device *d, int64_t base)
{
    xx_volume_init(r, d, base, XX_FILE_TYPE_REISERFS, "img");
}
xx_reiserfs *xx_reiserfs_create(xx_io_device *d, int64_t base)
XX_ARCHIVE_CREATE_BODY(xx_reiserfs, r, xx_reiserfs_init, d, base)
void xx_reiserfs_destroy(xx_reiserfs *r)
{
    xx_volume_destroy(r);
}
void xx_reiserfs_free(xx_reiserfs *r)
{
    if (r) {
        xx_reiserfs_destroy(r);
        xx_mem_free(r);
    }
}
