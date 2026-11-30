#include "../../xx_archive_reader_templates.h"
/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * Layout reference: ../XArchive/sfx/xsfx.cpp
 * Bounded independent carrier/container parser. No payload execution.
 */
#include "xxfclib/formats/archive/sfx_tar/xx_sfx_tar.h"
#include "../../common/xx_executable_carrier.h"

static bool executable_carrier_tar_at(Abstractformat *f, pm_stream *s, int64_t at, xx_pd_struct *pd)
{
    int64_t end = pm_available(f);
    return carrier_tar(f, at, end, pd) && executable_carrier_component(f, s, at, end - at, "payload.tar");
}
static bool sfx_carrier_parse(Abstractformat *f, pm_stream *s, xx_pd_struct *pd)
{
    static const uint8_t sig[] = {'u', 's', 't', 'a', 'r'};
    return executable_carrier_scan(f, s, sig, 5, -257, false, false, executable_carrier_tar_at, pd);
}

static bool pm_parse(Abstractformat *f, pm_stream *s, xx_pd_struct *pd)
{
    return sfx_carrier_parse(f, s, pd) && carrier_members(s, pd);
}
void xx_sfx_tar_init(xx_sfx_tar *r, xx_io_device *d, int64_t b)
XX_PAYLOAD_INIT_BODY(r, d, b, XX_FILE_TYPE_SFX_TAR, "exe")
xx_sfx_tar *xx_sfx_tar_create(xx_io_device *d, int64_t b)
XX_ARCHIVE_CREATE_BODY(xx_sfx_tar, r, xx_sfx_tar_init, d, b)
void xx_sfx_tar_destroy(xx_sfx_tar *r)
{
    if (r) xx_format_cleanup_extra_parameters(&r->format);
}
void xx_sfx_tar_free(xx_sfx_tar *r)
XX_ARCHIVE_FREE_BODY(r, xx_sfx_tar_destroy)
bool xx_sfx_tar_check_is_valid(Abstractformat *f, xx_pd_struct *pd)
{
    return pm_valid(f, pd);
}
bool xx_sfx_tar_handle_base_info(Abstractformat *f, xx_pd_struct *pd)
{
    return pm_handle(f, pd);
}
