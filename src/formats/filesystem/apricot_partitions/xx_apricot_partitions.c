/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT */
#include "../../xx_archive_reader_templates.h"
#include "xxfclib/formats/filesystem/apricot_partitions/xx_apricot_partitions.h"
#include "xxfclib/memory/xx_memory.h"
void xx_apricot_partitions_init(xx_apricot_partitions *r, xx_io_device *d, int64_t base)
{
    xx_volume_init(r, d, base, XX_FILE_TYPE_APRICOT_PARTITIONS, "img");
}
xx_apricot_partitions *xx_apricot_partitions_create(xx_io_device *d, int64_t base)
XX_ARCHIVE_CREATE_BODY(xx_apricot_partitions, r, xx_apricot_partitions_init, d, base)
void xx_apricot_partitions_destroy(xx_apricot_partitions *r)
{
    xx_volume_destroy(r);
}
void xx_apricot_partitions_free(xx_apricot_partitions *r)
{
    if (r) {
        xx_apricot_partitions_destroy(r);
        xx_mem_free(r);
    }
}
