/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * Layout reference: https://github.com/SciresM/hactool/blob/master/hfs0.h
 * Stored partition files with bounded names, ranges and SHA-256 hashes.
 */
#include "../../xx_archive_reader_templates.h"
#include "xxfclib/formats/game/nintendo_hfs0/xx_nintendo_hfs0.h"
#include "xx_nintendo_partition.h"

static bool pm_parse(Abstractformat *f, pm_stream *s, xx_pd_struct *pd)
{
    nx_partition partition = {0};
    uint32_t i;
    bool ok = nx_partition_load(f, &partition, 0, (uint64_t)pm_available(f), true, 65536U, pd);
    for (i = 0; ok && i < partition.count; ++i)
        ok = nx_partition_verify(f, &partition.entries[i], pd) && nx_partition_add(f, s, &partition.entries[i], NULL, false);
    if (ok) s->size = (int64_t)partition.end;
    nx_partition_clear(&partition);
    return ok;
}

void xx_nintendo_hfs0_init(xx_nintendo_hfs0 *r, xx_io_device *d, int64_t b)
XX_PAYLOAD_INIT_BODY(r, d, b, XX_FILE_TYPE_NINTENDO_HFS0, "hfs0")
xx_nintendo_hfs0 *xx_nintendo_hfs0_create(xx_io_device *d, int64_t b)
XX_ARCHIVE_CREATE_BODY(xx_nintendo_hfs0, r, xx_nintendo_hfs0_init, d, b)
void xx_nintendo_hfs0_destroy(xx_nintendo_hfs0 *r)
{
    if (r) xx_format_cleanup_extra_parameters(&r->format);
}
void xx_nintendo_hfs0_free(xx_nintendo_hfs0 *r)
{
    if (r) {
        xx_nintendo_hfs0_destroy(r);
        xx_mem_free(r);
    }
}
bool xx_nintendo_hfs0_check_is_valid(Abstractformat *f, xx_pd_struct *pd)
{
    return pm_valid(f, pd);
}
bool xx_nintendo_hfs0_handle_base_info(Abstractformat *f, xx_pd_struct *pd)
{
    return pm_handle(f, pd);
}
