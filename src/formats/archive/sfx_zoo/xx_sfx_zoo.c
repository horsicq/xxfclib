/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * Layout reference: ../XArchive/archives/xzoo.cpp
 * Bounded independent carrier/container parser. No payload execution.
 */
#include "../../xx_archive_reader_templates.h"
#include "xxfclib/formats/archive/sfx_zoo/xx_sfx_zoo.h"
#include "../../common/xx_archive_carrier_readers.h"

static bool archive_carrier_parse(Abstractformat *f, pm_stream *s, xx_pd_struct *pd)
{
    static const uint8_t sig[] = {0xdc, 0xa7, 0xc4, 0xfd};
    return archive_carrier_carried(f, s, sig, sizeof(sig), -20, 7, archive_carrier_zoo, "payload.zoo", pd);
}

static bool pm_parse(Abstractformat *f, pm_stream *s, xx_pd_struct *pd)
{
    return archive_carrier_parse(f, s, pd) && carrier_members(s, pd);
}
void xx_sfx_zoo_init(xx_sfx_zoo *r, xx_io_device *d, int64_t b)
XX_PAYLOAD_INIT_BODY(r, d, b, XX_FILE_TYPE_SFX_ZOO, "exe")
xx_sfx_zoo *xx_sfx_zoo_create(xx_io_device *d, int64_t b)
XX_ARCHIVE_CREATE_BODY(xx_sfx_zoo, r, xx_sfx_zoo_init, d, b)
void xx_sfx_zoo_destroy(xx_sfx_zoo *r)
{
    if (r) xx_format_cleanup_extra_parameters(&r->format);
}
void xx_sfx_zoo_free(xx_sfx_zoo *r)
XX_ARCHIVE_FREE_BODY(r, xx_sfx_zoo_destroy)
bool xx_sfx_zoo_check_is_valid(Abstractformat *f, xx_pd_struct *pd)
{
    return pm_valid(f, pd);
}
bool xx_sfx_zoo_handle_base_info(Abstractformat *f, xx_pd_struct *pd)
{
    return pm_handle(f, pd);
}
