#include "../../xx_archive_reader_templates.h"
/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT */
#include "xxfclib/formats/filesystem/coherent_fs/xx_coherent_fs.h"
#include "xxfclib/memory/xx_memory.h"
void xx_coherent_fs_init(xx_coherent_fs *r, xx_io_device *d, int64_t base)
{
    xx_volume_init(r, d, base, XX_FILE_TYPE_COHERENT_FS, "img");
}
xx_coherent_fs *xx_coherent_fs_create(xx_io_device *d, int64_t base)
XX_ARCHIVE_CREATE_BODY(xx_coherent_fs, r, xx_coherent_fs_init, d, base)
void xx_coherent_fs_destroy(xx_coherent_fs *r)
{
    xx_volume_destroy(r);
}
void xx_coherent_fs_free(xx_coherent_fs *r)
{
    if (r) {
        xx_coherent_fs_destroy(r);
        xx_mem_free(r);
    }
}
