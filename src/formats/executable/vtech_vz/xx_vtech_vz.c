#include "../../xx_archive_reader_templates.h"
/* Copyright (c) 2026 hors<horsicq@gmail.com> */

/* SPDX-License-Identifier: MIT. Independently implemented primary framing.
 * Reference: https://github.com/mamedev/mame/blob/master/src/mame/vtech/vtech1.cpp
 * No payload execution, machine restoration or synthesized audio.
 */
#include "xxfclib/formats/executable/vtech_vz/xx_vtech_vz.h"
#include "../../common/xx_retro_tape_components.h"
#include "xxfclib/data/xx_data.h"
static bool read_components(Abstractformat *f, pm_stream *s, retro_tape_blob *b)
{
    const uint8_t *p = b->p;
    char name[32];
    uint32_t start, z;
    if (b->n <= 24 || xx_rt_memcmp(p, "VZF", 3) || (p[3] != '0' && p[3] != '1') || p[20] || (p[21] != 0xf0 && p[21] != 0xf1) || !retro_tape_name(p + 4, 17, name, false))
        return false;
    start = xx_data_get_u16(p + 22, 2, 0, false);
    z = b->n - 24;
    if (z > 65536U - start) return false;
    if (!retro_tape_emit(f, s, b, "snapshot-descriptor.bin", 0, 24) || !retro_tape_emit(f, s, b, "original-program.bin", 24, z)) {
        return false;
    }
    s->size = b->n;
    return true;
}
static bool pm_parse(Abstractformat *f, pm_stream *s, xx_pd_struct *pd)
{
    retro_tape_blob b;
    bool ok;
    if (!retro_tape_load(f, &b, pd)) return false;
    ok = read_components(f, s, &b);
    xx_mem_free(b.p);
    return ok;
}
void xx_vtech_vz_init(xx_vtech_vz *r, xx_io_device *d, int64_t b)
XX_PAYLOAD_INIT_BODY(r, d, b, XX_FILE_TYPE_VTECH_VZ, "vtech_vz")
xx_vtech_vz *xx_vtech_vz_create(xx_io_device *d, int64_t b)
XX_ARCHIVE_CREATE_BODY(xx_vtech_vz, r, xx_vtech_vz_init, d, b)
void xx_vtech_vz_destroy(xx_vtech_vz *r)
{
    if (r) xx_format_cleanup_extra_parameters(&r->format);
}
void xx_vtech_vz_free(xx_vtech_vz *r)
{
    if (r) {
        xx_vtech_vz_destroy(r);
        xx_mem_free(r);
    }
}
bool xx_vtech_vz_check_is_valid(Abstractformat *f, xx_pd_struct *pd)
{
    return pm_valid(f, pd);
}
bool xx_vtech_vz_handle_base_info(Abstractformat *f, xx_pd_struct *pd)
{
    return pm_handle(f, pd);
}
