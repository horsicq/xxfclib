/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * Spectrum 512 (Atari ST) image: validates the file with the checks the image codec uses
 * (xx_spectrum512_format.h) and carves it as one member.  Pixel decoding is the image
 * codec's job (xx_spectrum512_codec.c).
 */
#include "../../xx_archive_reader_templates.h"
#include "xxfclib/formats/image/atari_spectrum512/xx_atari_spectrum512.h"
#include "../../xx_payload_members.h"
#include "xx_spectrum512_format.h"

#define RD_CAP 65536U

static bool pm_parse(Abstractformat *f, pm_stream *s, xx_pd_struct *pd)
{
    int64_t total = pm_available(f), size = 0;
    size_t n;
    uint8_t *buf;
    bool ok;
    if (total <= 0 || (pd && xx_pd_is_stopped(pd))) return false;
    n = (uint64_t)total > RD_CAP ? (size_t)RD_CAP : (size_t)total;
    buf = (uint8_t *)xx_mem_alloc(n);
    if (!buf) return false;
    ok = pm_read(f, 0, buf, n) && spu_reader_check(buf, n, total, &size) && size > 0 && size <= total;
    xx_mem_free(buf);
    if (!ok || !pm_add(f, s, "picture.bin", 0, size)) return false;
    s->size = size;
    return true;
}

void xx_atari_spectrum512_init(xx_atari_spectrum512 *r, xx_io_device *d, int64_t b)
XX_PAYLOAD_INIT_BODY(r, d, b, XX_FILE_TYPE_ATARI_SPECTRUM512, "spu")
xx_atari_spectrum512 *xx_atari_spectrum512_create(xx_io_device *d, int64_t b)
XX_ARCHIVE_CREATE_BODY(xx_atari_spectrum512, r, xx_atari_spectrum512_init, d, b)
void xx_atari_spectrum512_destroy(xx_atari_spectrum512 *r)
{
    if (r) xx_format_cleanup_extra_parameters(&r->format);
}
void xx_atari_spectrum512_free(xx_atari_spectrum512 *r)
{
    if (r) {
        xx_atari_spectrum512_destroy(r);
        xx_mem_free(r);
    }
}
bool xx_atari_spectrum512_check_is_valid(Abstractformat *f, xx_pd_struct *pd)
{
    return pm_valid(f, pd);
}
bool xx_atari_spectrum512_handle_base_info(Abstractformat *f, xx_pd_struct *pd)
{
    return pm_handle(f, pd);
}
