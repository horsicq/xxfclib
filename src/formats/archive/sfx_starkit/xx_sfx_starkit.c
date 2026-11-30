/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * A native executable carrying a Metakit mk4vfs filesystem. Share the
 * Starkit member parser and decoder so extraction exposes the real files.
 */
#include "xxfclib/formats/archive/sfx_starkit/xx_sfx_starkit.h"
#include "xxfclib/formats/executable/starkit/xx_starkit.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/rt/xx_rt.h"
#include <stdio.h>

static bool sfx_starkit_carrier(Abstractformat *f)
{
    uint8_t h[4];
    int64_t saved;
    bool ok;
    if (!f || !f->device || f->base_address < 0) return false;
    saved = xx_io_tell(f->device);
    if (saved < 0 || xx_io_seek64(f->device, f->base_address, SEEK_SET)) return false;
    ok = xx_io_read(f->device, h, sizeof(h)) == sizeof(h) &&
         (!xx_rt_memcmp(h, "MZ", 2) || !xx_rt_memcmp(h, "\xfe\xed\xfa\xce", 4) || !xx_rt_memcmp(h, "\xce\xfa\xed\xfe", 4));
    return xx_io_seek64(f->device, saved, SEEK_SET) == 0 && ok;
}

static uint64_t sfx_starkit_records(Abstractformat *f, xx_pd_struct *pd)
{
    if (!f || (!f->base_info_handled && !xx_sfx_starkit_handle_base_info(f, pd))) return 0;
    return f->is_valid ? f->number_of_archive_records : 0;
}
static void sfx_starkit_destroy(Abstractformat *f)
{
    if (f) xx_sfx_starkit_destroy((xx_sfx_starkit *)f);
}
void xx_sfx_starkit_init(xx_sfx_starkit *r, xx_io_device *d, int64_t b)
{
    xx_starkit temporary;
    if (!r) return;
    xx_starkit_init(&temporary, d, b);
    r->format = temporary.format;
    r->format.file_type = XX_FILE_TYPE_SFX_STARKIT;
    xx_format_set_extension(&r->format, "exe");
    r->format.check_is_valid = xx_sfx_starkit_check_is_valid;
    r->format.handle_base_info = xx_sfx_starkit_handle_base_info;
    r->format.get_number_of_archive_records = sfx_starkit_records;
    r->format.destroy = sfx_starkit_destroy;
}
xx_sfx_starkit *xx_sfx_starkit_create(xx_io_device *d, int64_t b)
{
    xx_sfx_starkit *r = (xx_sfx_starkit *)xx_mem_alloc(sizeof(*r));
    if (r) xx_sfx_starkit_init(r, d, b);
    return r;
}
void xx_sfx_starkit_destroy(xx_sfx_starkit *r)
{
    if (r) {
        if (r->format.close) r->format.close(&r->format);
        xx_format_cleanup_extra_parameters(&r->format);
    }
}
void xx_sfx_starkit_free(xx_sfx_starkit *r)
{
    if (r) {
        xx_sfx_starkit_destroy(r);
        xx_mem_free(r);
    }
}
bool xx_sfx_starkit_check_is_valid(Abstractformat *f, xx_pd_struct *pd)
{
    return sfx_starkit_carrier(f) && xx_starkit_check_is_valid(f, pd);
}
bool xx_sfx_starkit_handle_base_info(Abstractformat *f, xx_pd_struct *pd)
{
    xx_starkit temporary;
    bool result;
    if (!f) return false;
    f->base_info_handled = true;
    f->is_valid = false;
    f->format_size = 0;
    f->number_of_archive_records = 0;
    if (!sfx_starkit_carrier(f)) return false;
    /* The public SFX object contains only Abstractformat. The temporary
     * supplies the Starkit reader's count field without an ABI change. */
    xx_mem_zero(&temporary, sizeof(temporary));
    temporary.format = *f;
    result = xx_starkit_handle_base_info(&temporary.format, pd);
    f->is_valid = temporary.format.is_valid;
    f->format_size = temporary.format.format_size;
    f->number_of_archive_records = temporary.format.number_of_archive_records;
    return result;
}
