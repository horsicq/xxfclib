#include "../../xx_archive_reader_templates.h"
/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * Layout reference: ../XArchive/sfx/xsfx.cpp
 * Bounded independent carrier/container parser. No payload execution.
 */
#include "xxfclib/formats/archive/sfx_kwaj/xx_sfx_kwaj.h"
#include "../../common/xx_sfx_carrier.h"

#include "xxfclib/formats/archive/kwaj/xx_kwaj.h"
static Abstractformat *nested_open(xx_io_device *d, int64_t at)
{
    xx_kwaj *r = xx_kwaj_create(d, at);
    return r ? &r->format : NULL;
}
static void nested_close(Abstractformat *f)
{
    xx_kwaj_free((xx_kwaj *)f);
}
static bool sfx_carrier_parse(Abstractformat *f, pm_stream *s, xx_pd_struct *pd)
{
    static const uint8_t sig[] = {0x4b, 0x57, 0x41, 0x4a, 0x88, 0xf0, 0x27, 0xd1};
    int64_t low;
    if (!sfx_carrier_carrier(f, false, &low, pd)) {
        return false;
    }
    low = 64;
    return sfx_carrier_embedded(f, s, low, sig, sizeof(sig), 0, nested_open, nested_close, "payload.kwaj", pd);
}

static bool pm_parse(Abstractformat *f, pm_stream *s, xx_pd_struct *pd)
{
    return sfx_carrier_parse(f, s, pd) && carrier_members(s, pd);
}
void xx_sfx_kwaj_init(xx_sfx_kwaj *r, xx_io_device *d, int64_t b)
XX_PAYLOAD_INIT_BODY(r, d, b, XX_FILE_TYPE_SFX_KWAJ, "exe")
xx_sfx_kwaj *xx_sfx_kwaj_create(xx_io_device *d, int64_t b)
XX_ARCHIVE_CREATE_BODY(xx_sfx_kwaj, r, xx_sfx_kwaj_init, d, b)
void xx_sfx_kwaj_destroy(xx_sfx_kwaj *r)
{
    if (r) xx_format_cleanup_extra_parameters(&r->format);
}
void xx_sfx_kwaj_free(xx_sfx_kwaj *r)
XX_ARCHIVE_FREE_BODY(r, xx_sfx_kwaj_destroy)
bool xx_sfx_kwaj_check_is_valid(Abstractformat *f, xx_pd_struct *pd)
{
    return pm_valid(f, pd);
}
bool xx_sfx_kwaj_handle_base_info(Abstractformat *f, xx_pd_struct *pd)
{
    return pm_handle(f, pd);
}
