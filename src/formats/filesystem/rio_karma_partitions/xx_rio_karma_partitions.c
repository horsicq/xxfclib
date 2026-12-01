/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT */
#include "../../xx_archive_reader_templates.h"
#include "xxfclib/formats/filesystem/rio_karma_partitions/xx_rio_karma_partitions.h"
#include "xxfclib/memory/xx_memory.h"
void xx_rio_karma_partitions_init(xx_rio_karma_partitions *r, xx_io_device *d, int64_t base)
{
    xx_volume_init(r, d, base, XX_FILE_TYPE_RIO_KARMA_PARTITIONS, "img");
}
xx_rio_karma_partitions *xx_rio_karma_partitions_create(xx_io_device *d, int64_t base)
XX_ARCHIVE_CREATE_BODY(xx_rio_karma_partitions, r, xx_rio_karma_partitions_init, d, base)
void xx_rio_karma_partitions_destroy(xx_rio_karma_partitions *r)
{
    xx_volume_destroy(r);
}
void xx_rio_karma_partitions_free(xx_rio_karma_partitions *r)
{
    if (r) {
        xx_rio_karma_partitions_destroy(r);
        xx_mem_free(r);
    }
}
