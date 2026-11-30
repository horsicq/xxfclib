#include "../../xx_archive_reader_templates.h"
/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT */
#include "xxfclib/formats/filesystem/linux_ext/xx_linux_ext.h"
#include "xxfclib/memory/xx_memory.h"
void xx_linux_ext_init(xx_linux_ext *r, xx_io_device *d, int64_t base)
{
    xx_volume_init(r, d, base, XX_FILE_TYPE_LINUX_EXT, "img");
}
xx_linux_ext *xx_linux_ext_create(xx_io_device *d, int64_t base)
XX_ARCHIVE_CREATE_BODY(xx_linux_ext, r, xx_linux_ext_init, d, base)
void xx_linux_ext_destroy(xx_linux_ext *r)
{
    xx_volume_destroy(r);
}
void xx_linux_ext_free(xx_linux_ext *r)
{
    if (r) {
        xx_linux_ext_destroy(r);
        xx_mem_free(r);
    }
}
