/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * Apple Img3 tagged firmware container. DATA is an opaque stored payload;
 * key material and signature tags are metadata, not additional members. */
#include "xxfclib/formats/firmware/img3/xx_img3.h"
#include "../../xx_payload_members.h"
#include "xxfclib/data/xx_data.h"

static bool pm_parse(Abstractformat *f, pm_stream *s, xx_pd_struct *pd)
{
    uint8_t h[20], tag[12];
    uint32_t total, body, offset = 20U, count = 0U;
    int64_t payload = -1;
    uint32_t payload_size = 0U;
    if (!pm_read(f, 0, h, sizeof(h)) || xx_data_get_u32(h, sizeof(h), 0, false) != 0x496d6733U) return false;
    total = xx_data_get_u32(h, sizeof(h), 4, false);
    body = xx_data_get_u32(h, sizeof(h), 8, false);
    if (total < 20U || body != total - 20U || total > (uint64_t)pm_available(f)) return false;
    while (offset < total) {
        uint32_t length, size, kind;
        if ((pd && xx_pd_is_stopped(pd)) || ++count > 1024U || total - offset < sizeof(tag) || !pm_read(f, offset, tag, sizeof(tag))) return false;
        kind = xx_data_get_u32(tag, sizeof(tag), 0, false);
        length = xx_data_get_u32(tag, sizeof(tag), 4, false);
        size = xx_data_get_u32(tag, sizeof(tag), 8, false);
        if (length < sizeof(tag) || length > total - offset || size > length - sizeof(tag)) return false;
        if (kind == 0x44415441U) {
            if (payload >= 0) return false;
            payload = (int64_t)offset + sizeof(tag);
            payload_size = size;
        }
        offset += length;
    }
    if (payload < 0 || !pm_add(f, s, "DATA.bin", payload, payload_size)) return false;
    xx_rt_memcpy(s->items[0].name, "DATA.bin", sizeof("DATA.bin"));
    s->size = total;
    return true;
}

void xx_img3_init(xx_img3 *r, xx_io_device *d, int64_t base)
{
    if (!r) return;
    xx_mem_zero(r, sizeof(*r));
    pm_init(&r->format, d, base, XX_IMG3_FILE_TYPE, "img3");
}
xx_img3 *xx_img3_create(xx_io_device *d, int64_t base)
{
    xx_img3 *r = (xx_img3 *)xx_mem_alloc(sizeof(*r));
    if (r) xx_img3_init(r, d, base);
    return r;
}
void xx_img3_free(xx_img3 *r)
{
    if (r) {
        xx_format_cleanup_extra_parameters(&r->format);
        xx_mem_free(r);
    }
}
bool xx_img3_check_is_valid(Abstractformat *f, xx_pd_struct *pd) { return pm_valid(f, pd); }
bool xx_img3_handle_base_info(Abstractformat *f, xx_pd_struct *pd) { return pm_handle(f, pd); }

/* Cheap probe for the fast-detection table. */
xx_file_type_t xx_img3_detect(xx_io_device *d, int64_t base)
{
    return xx_img3_fast_detect(d, base, false) ? XX_FILE_TYPE_IMG3 : XX_FILE_TYPE_UNKNOWN;
}
