/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT */
#include "../../xx_archive_reader_templates.h"
#include "xxfclib/formats/filesystem/hpfs/xx_hpfs.h"
#include "xxfclib/memory/xx_memory.h"
void xx_hpfs_init(xx_hpfs *r, xx_io_device *d, int64_t base)
{
    xx_volume_init(r, d, base, XX_FILE_TYPE_HPFS, "img");
}
xx_hpfs *xx_hpfs_create(xx_io_device *d, int64_t base)
XX_ARCHIVE_CREATE_BODY(xx_hpfs, r, xx_hpfs_init, d, base)
void xx_hpfs_destroy(xx_hpfs *r)
{
    xx_volume_destroy(r);
}
void xx_hpfs_free(xx_hpfs *r)
{
    if (r) {
        xx_hpfs_destroy(r);
        xx_mem_free(r);
    }
}
