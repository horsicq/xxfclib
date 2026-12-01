/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * Layout reference: https://raw.githubusercontent.com/id-Software/Quake-III-Arena/master/code/qcommon/qfiles.h
 * Independent bounded parser; borrowed source device; numbered safe outputs.
 */
#include "../../xx_archive_reader_templates.h"
#include "xxfclib/formats/game/idtech_qvm/xx_idtech_qvm.h"
#include "../bethesda_bsa/xx_game_table.h"
#include "xxfclib/data/xx_data.h"
static bool pm_parse(Abstractformat *f, pm_stream *s, xx_pd_struct *pd)
{
    uint8_t h[32];
    uint32_t co, cn, at, dn, ln;
    uint64_t end;
    int64_t total = pm_available(f);
    if (!gm_read(f, total, 0, h, 32) || xx_data_get_u32(h, 4, 0, false) != 0x12721444 || !xx_data_get_u32(h + 4, 4, 0, false) ||
        xx_data_get_u32(h + 4, 4, 0, false) > 16777216 || gm_stopped(pd))
        return false;
    co = xx_data_get_u32(h + 8, 4, 0, false);
    cn = xx_data_get_u32(h + 12, 4, 0, false);
    at = xx_data_get_u32(h + 16, 4, 0, false);
    dn = xx_data_get_u32(h + 20, 4, 0, false);
    ln = xx_data_get_u32(h + 24, 4, 0, false);
    end = (uint64_t)at + dn + ln;
    if (co < 32 || !cn || xx_data_get_u32(h + 4, 4, 0, false) > cn || (dn & 3) || at < (uint64_t)co + cn || !gm_range(total, at, (uint64_t)dn + ln)) return false;
    s->size = (int64_t)end;
    if (!gm_add(f, s, "code.bin", co, cn, 32, (int64_t)end)) return false;
    if (dn && !gm_add(f, s, "data.bin", at, dn, 32, (int64_t)end)) return false;
    if (ln && !gm_add(f, s, "literals.bin", (uint64_t)at + dn, ln, 32, (int64_t)end)) return false;
    return true;
}
void xx_idtech_qvm_init(xx_idtech_qvm *r, xx_io_device *d, int64_t b)
XX_PAYLOAD_INIT_BODY(r, d, b, XX_FILE_TYPE_IDTECH_QVM, "bin")
xx_idtech_qvm *xx_idtech_qvm_create(xx_io_device *d, int64_t b)
XX_ARCHIVE_CREATE_BODY(xx_idtech_qvm, r, xx_idtech_qvm_init, d, b)
void xx_idtech_qvm_destroy(xx_idtech_qvm *r)
{
    if (r) xx_format_cleanup_extra_parameters(&r->format);
}
void xx_idtech_qvm_free(xx_idtech_qvm *r)
{
    if (r) {
        xx_idtech_qvm_destroy(r);
        xx_mem_free(r);
    }
}
bool xx_idtech_qvm_check_is_valid(Abstractformat *f, xx_pd_struct *pd)
{
    return pm_valid(f, pd);
}
bool xx_idtech_qvm_handle_base_info(Abstractformat *f, xx_pd_struct *pd)
{
    return pm_handle(f, pd);
}
