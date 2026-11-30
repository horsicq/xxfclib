#include "../../xx_archive_reader_templates.h"
/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT */
#include "xxfclib/formats/filesystem/hp_lif/xx_hp_lif.h"
#include "xxfclib/memory/xx_memory.h"
void xx_hp_lif_init(xx_hp_lif *r, xx_io_device *d, int64_t base)
{
    xx_volume_init(r, d, base, XX_FILE_TYPE_HP_LIF, "img");
}
xx_hp_lif *xx_hp_lif_create(xx_io_device *d, int64_t base)
XX_ARCHIVE_CREATE_BODY(xx_hp_lif, r, xx_hp_lif_init, d, base)
void xx_hp_lif_destroy(xx_hp_lif *r)
{
    xx_volume_destroy(r);
}
void xx_hp_lif_free(xx_hp_lif *r)
{
    if (r) {
        xx_hp_lif_destroy(r);
        xx_mem_free(r);
    }
}
